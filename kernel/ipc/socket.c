/* AF_INET sockets, loopback only (no NIC exists on this machine):
 * - SOCK_STREAM: a connected pair is two cross-connected pipes (the
 *   socketpair design), plus a listener queue between connect() and
 *   accept(). connect() returns as soon as the connection is queued
 *   (the handshake completes at accept time -- a loopback shortcut,
 *   documented).
 * - SOCK_DGRAM: a per-socket queue of whole datagrams (kmalloc'd,
 *   payload <= SOCK_MAXDG; larger sendto fails EMSGSIZE). sendto to a
 *   port with no bound socket fails ECONNREFUSED instead of dropping,
 *   so ping-pong clients fail loudly when their server dies.
 * Address 127.0.0.1 only (INADDR_ANY accepted and mapped to it);
 * ports are per-protocol small registries; port 0 picks an ephemeral.
 * Every struct sock belongs to exactly one struct file (the pipes
 * carry the lifetime for streams), so release happens in fileclose.
 */
#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "proc.h"
#include "thread.h"
#include "file.h"
#include "socket.h"
#include "signal.h"
#include "errno.h"
#include "poll.h"
#include "memlayout.h"
#include "debug.h"
#include "list.h"

/* htons/ntohs (riscv64 is little-endian, the wire is not) */
#define htons(x) ((uint16_t)((((uint16_t)(x)) << 8) | (((uint16_t)(x)) >> 8)))
#define ntohs(x) htons(x)

int sock_sendto(struct file *f, int user_src, uint64 buf, int len, struct ksockaddr_in *to);

enum { SK_NONE, SK_TCP_LISTEN, SK_TCP_CONN, SK_UDP };

#define SOCK_MAXDG  4064 /* one kmalloc: page minus the dgram header */
#define SOCK_QLEN   16   /* listener backlog / UDP queue depth */

struct dgram {
  struct list_head list;
  uint32_t from_addr; /* network order */
  uint16_t from_port; /* host order */
  int len;
  char data[SOCK_MAXDG];
};

struct sock {
  struct spinlock lock;
  int kind;
  uint32_t laddr;     /* bound addr, network order */
  uint16_t lport;     /* bound port, host order (0 = unbound) */
  int rd_shut, wr_shut;
  /* stream data path (SK_TCP_CONN) */
  struct pipe *rp;    /* we read what the peer wrote */
  struct pipe *wp;    /* what we write goes to the peer */
  uint16_t peer_port; /* for getpeername / accept's peer report */
  /* SK_TCP_LISTEN: connectors queued for accept */
  struct sock *pend[SOCK_QLEN];
  int pend_head, pend_cnt;
  int closed;
  /* SK_UDP */
  struct list_head dgrams;
  int dgram_cnt;
  uint32_t raddr;    /* connected peer, network order */
  uint16_t rport;    /* connected peer, host order */
  int connected;
};

/* ---- per-protocol port registries --------------------------------- */

#define NPORTSLOTS 64

struct port_slot {
  uint16_t port;
  struct sock *sk;
};

static struct spinlock tcp_ports_lock, udp_ports_lock;
static struct port_slot tcp_ports[NPORTSLOTS], udp_ports[NPORTSLOTS];
static uint16_t next_ephemeral = 30000;

static int sock_inited;

static void
sock_init_once(void)
{
  if(sock_inited)
    return;
  initlock(&tcp_ports_lock, "tcp_ports");
  initlock(&udp_ports_lock, "udp_ports");
  sock_inited = 1;
}

static struct spinlock *
ports_lock(int kind)
{
  return kind == SK_UDP ? &udp_ports_lock : &tcp_ports_lock;
}

static struct port_slot *
ports_table(int kind)
{
  return kind == SK_UDP ? udp_ports : tcp_ports;
}

/* register sk on port (port 0 picks an ephemeral). 0 ok, -EADDRINUSE,
 * -ENOMEM (registry full) */
static int
port_register(struct sock *sk, uint16_t port)
{
  struct spinlock *l = ports_lock(sk->kind);
  struct port_slot *tab = ports_table(sk->kind);
  int i;

  acquire(l);
  if(port == 0) {
    int tries;
    for(tries = 0; tries < 0x8000; tries++) {
      uint16_t cand = next_ephemeral++;
      if(cand == 0)
        continue;
      for(i = 0; i < NPORTSLOTS; i++)
        if(tab[i].port == cand && tab[i].sk)
          break;
      if(i == NPORTSLOTS) {
        port = cand;
        break;
      }
    }
    if(port == 0) {
      release(l);
      return -EADDRNOTAVAIL;
    }
  } else {
    for(i = 0; i < NPORTSLOTS; i++)
      if(tab[i].port == port && tab[i].sk) {
        release(l);
        return -EADDRINUSE;
      }
  }
  for(i = 0; i < NPORTSLOTS; i++)
    if(tab[i].sk == 0) {
      tab[i].port = port;
      tab[i].sk = sk;
      release(l);
      sk->lport = port;
      return 0;
    }
  release(l);
  return -ENOMEM;
}

static void
port_unregister(struct sock *sk)
{
  struct spinlock *l = ports_lock(sk->kind);
  struct port_slot *tab = ports_table(sk->kind);
  int i;

  acquire(l);
  for(i = 0; i < NPORTSLOTS; i++)
    if(tab[i].sk == sk) {
      tab[i].sk = 0;
      tab[i].port = 0;
    }
  release(l);
}

static struct sock *
port_lookup(int kind, uint16_t port)
{
  struct spinlock *l = ports_lock(kind);
  struct port_slot *tab = ports_table(kind);
  struct sock *sk = 0;
  int i;

  acquire(l);
  for(i = 0; i < NPORTSLOTS; i++)
    if(tab[i].port == port && tab[i].sk) {
      sk = tab[i].sk;
      break;
    }
  release(l);
  return sk;
}

/* ---- stream path: pipes (see pipe.c) ------------------------------ */

static struct sock *
sock_new_stream(struct pipe *rp, struct pipe *wp)
{
  struct sock *sk;

  if((sk = (struct sock *)kmalloc(sizeof(*sk))) == 0)
    return 0;
  memset(sk, 0, sizeof(*sk));
  initlock(&sk->lock, "sock");
  sk->kind = SK_TCP_CONN;
  sk->rp = rp;
  sk->wp = wp;
  sk->laddr = INADDR_LOOPBACK;
  return sk;
}

static struct sock *
sock_new(int kind)
{
  struct sock *sk;

  if((sk = (struct sock *)kmalloc(sizeof(*sk))) == 0)
    return 0;
  memset(sk, 0, sizeof(*sk));
  initlock(&sk->lock, "sock");
  sk->kind = kind;
  sk->laddr = INADDR_ANY;
  if(kind == SK_UDP)
    INIT_LIST_HEAD(&sk->dgrams);
  return sk;
}

/* ---- socketpair(2): two cross-connected pipes ---------------------- */

int
sockpairalloc(struct file **f0, struct file **f1)
{
  struct pipe *pa = 0, *pb = 0;
  struct sock *sa = 0, *sb = 0;

  *f0 = *f1 = 0;
  sock_init_once();
  if((pa = pipenew()) == 0 || (pb = pipenew()) == 0)
    goto bad_pipes;
  if((sa = sock_new_stream(pb, pa)) == 0 ||  /* fd0: reads pb, writes pa */
     (sb = sock_new_stream(pa, pb)) == 0)   /* fd1: reads pa, writes pb */
    goto bad_socks;
  if((*f0 = filealloc()) == 0 || (*f1 = filealloc()) == 0)
    goto bad_files;
  (*f0)->type = FD_SOCKET;
  SET_READABLE((*f0)->flags);
  SET_WRITABLE((*f0)->flags);
  (*f0)->private_data = sa;
  (*f1)->type = FD_SOCKET;
  SET_READABLE((*f1)->flags);
  SET_WRITABLE((*f1)->flags);
  (*f1)->private_data = sb;
  return 0;

 bad_files:
  if(*f0)
    fileclose(*f0, 0);
  if(*f1)
    fileclose(*f1, 0);
 bad_socks:
  if(sa)
    kfree(sa);
  if(sb)
    kfree(sb);
 bad_pipes:
  if(pa)
    kfree(pa);
  if(pb)
    kfree(pb);
  return -1;
}

/* ---- lifecycle ------------------------------------------------------ */

static void
udp_drain(struct sock *sk)
{
  struct dgram *d, *tmp;

  list_for_each_entry_safe(d, tmp, &sk->dgrams, list) {
    list_del_reinit(&d->list);
    kfree(d);
  }
  sk->dgram_cnt = 0;
}

/* stream release: one write ref on wp, one read ref on rp (dropping
 * both makes the peer read EOF / fail writes, exactly like
 * socketpair close). Listener release: drop every queued connector
 * the same way, wake accept sleepers. UDP: drop the port and the
 * queued datagrams. Called from fileclose with no locks held. */
static void
sock_release(struct sock *sk)
{
  if(sk == 0)
    return;
  if(sk->kind == SK_TCP_LISTEN) {
    int i;
    acquire(&sk->lock);
    sk->closed = 1;
    for(i = 0; i < sk->pend_cnt; i++) {
      struct sock *c = sk->pend[(sk->pend_head + i) % SOCK_QLEN];
      pipeclose(c->wp, 1);
      pipeclose(c->rp, 0);
      kfree(c);
    }
    sk->pend_cnt = 0;
    release(&sk->lock);
    port_unregister(sk);
    thread_wakeup_chan(&sk->pend);
    kfree(sk);
    return;
  }
  if(sk->kind == SK_TCP_CONN) {
    /* rd_shut/wr_shut mean "this end's pipe ref was already dropped
     * (by shutdown)": the pipe may already be freed, never touch it
     * again */
    if(!sk->wr_shut && sk->wp)
      pipeclose(sk->wp, 1);
    if(!sk->rd_shut && sk->rp)
      pipeclose(sk->rp, 0);
    port_unregister(sk);
    kfree(sk);
    return;
  }
  if(sk->kind == SK_UDP) {
    udp_drain(sk);
    port_unregister(sk);
    thread_wakeup_chan(&sk->dgrams);
    kfree(sk);
    return;
  }
  kfree(sk);
}

void
sock_close(struct file *f)
{
  sock_release((struct sock *)f->private_data);
}

/* ---- I/O dispatch (fileread/filewrite/fd_revents) ------------------ */

int
sock_read(struct file *f, int user_dst, uint64 addr, int n)
{
  struct sock *sk = (struct sock *)f->private_data;
  struct tcb *t = mythread();
  struct timespec slice = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};

  if(sk->kind == SK_TCP_CONN) {
    if(sk->rd_shut)
      return 0; /* EOF after SHUT_RD */
    if(sk->rp == 0)
      return -ENOTCONN;
    return piperead(sk->rp, user_dst, addr, n);
  }
  if(sk->kind == SK_UDP) {
    for(;;) {
      struct dgram *d;
      int len;

      if(signal_intr_pending(t))
        return -EINTR;
      acquire(&sk->lock);
      if(sk->dgram_cnt > 0) {
        d = list_first_entry(&sk->dgrams, struct dgram, list);
        len = d->len < n ? d->len : n; /* UDP truncates, never merges */
        if(either_copyout(user_dst, addr, d->data, len) < 0) {
          release(&sk->lock);
          return -EFAULT;
        }
        list_del_reinit(&d->list);
        kfree(d);
        sk->dgram_cnt--;
        release(&sk->lock);
        thread_wakeup_chan(&sk->dgrams); /* queue space: wake senders */
        return len;
      }
      thread_sleep(&sk->dgrams, &sk->lock, &slice);
      release(&sk->lock);
    }
  }
  return -EBADF; /* listeners have no data path */
}

int
sock_write(struct file *f, int user_src, uint64 addr, int n)
{
  struct sock *sk = (struct sock *)f->private_data;

  if(sk->kind == SK_TCP_CONN) {
    if(sk->wr_shut)
      return -EPIPE; /* write after SHUT_WR */
    if(sk->wp == 0)
      return -ENOTCONN;
    return pipewrite(sk->wp, user_src, addr, n);
  }
  if(sk->kind == SK_UDP)
    return sock_sendto(f, user_src, addr, n, 0);
  return -EBADF;
}

/* ---- sendto / recvfrom --------------------------------------------- */

int
sock_sendto(struct file *f, int user_src, uint64 buf, int len,
            struct ksockaddr_in *to)
{
  struct sock *sk = (struct sock *)f->private_data;
  struct tcb *t = mythread();
  struct timespec slice = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};

  if(len < 0)
    return -EINVAL;
  if(len == 0)
    return 0;
  if(sk->kind == SK_TCP_CONN) {
    if(to)
      return -EISCONN; /* TCP ignores per-call addresses */
    if(sk->wr_shut)
      return -EPIPE;
    if(sk->wp == 0)
      return -ENOTCONN;
    return pipewrite(sk->wp, user_src, buf, len);
  }
  if(sk->kind != SK_UDP)
    return -EBADF;

  {
    uint32_t daddr;
    uint16_t dport;

    if(to) {
      if(to->family != AF_INET)
        return -EAFNOSUPPORT;
      if(to->addr != INADDR_LOOPBACK && to->addr != INADDR_ANY)
        return -ENETUNREACH;
      daddr = to->addr == INADDR_ANY ? INADDR_LOOPBACK : to->addr;
      dport = ntohs(to->port);
    } else if(sk->connected) {
      daddr = sk->raddr;
      dport = sk->rport;
    } else {
      return -EDESTADDRREQ;
    }
    if(len > SOCK_MAXDG)
      return -EMSGSIZE; /* documented cap: one-page datagrams */

    /* autobind an ephemeral port on the first send: replies (and
     * the receiver's recvfrom report) need a real source port */
    if(sk->lport == 0) {
      int r = port_register(sk, 0);
      if(r < 0)
        return r;
    }

    for(;;) {
      struct sock *dst;
      struct dgram *d;

      if(signal_intr_pending(t))
        return -EINTR;
      if((dst = port_lookup(SK_UDP, dport)) == 0)
        return -ECONNREFUSED; /* no socket bound: refuse (documented) */
      acquire(&dst->lock);
      if(dst->dgram_cnt < SOCK_QLEN) {
        int r = 0;
        if((d = (struct dgram *)kmalloc(sizeof(*d))) == 0) {
          release(&dst->lock);
          return -ENOMEM;
        }
        d->from_addr = sk->laddr == INADDR_ANY ? INADDR_LOOPBACK : sk->laddr;
        d->from_port = sk->lport;
        d->len = len;
        if(either_copyin(d->data, user_src, buf, len) < 0)
          r = -EFAULT;
        else {
          list_add_tail(&d->list, &dst->dgrams);
          dst->dgram_cnt++;
          r = len;
        }
        release(&dst->lock);
        thread_wakeup_chan(&dst->dgrams);
        return r;
      }
        /* queue full: block until the reader drains (loopback flow
       * control; real UDP would drop -- documented deviation) */
      thread_sleep(&dst->dgrams, &dst->lock, &slice);
      release(&dst->lock);
      (void)daddr;
    }
  }
}

int
sock_recvfrom(struct file *f, int user_dst, uint64 buf, int len,
              struct ksockaddr_in *from)
{
  struct sock *sk = (struct sock *)f->private_data;
  struct tcb *t = mythread();
  struct timespec slice = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};

  if(len < 0)
    return -EINVAL;
  if(sk->kind == SK_TCP_CONN) {
    if(from)
      memset(from, 0, sizeof(*from)), from->family = AF_INET,
      from->addr = INADDR_LOOPBACK, from->port = htons(sk->peer_port);
    return sock_read(f, user_dst, buf, len);
  }
  if(sk->kind != SK_UDP)
    return -EBADF;

  for(;;) {
    struct dgram *d;
    int rlen;

    if(signal_intr_pending(t))
      return -EINTR;
    acquire(&sk->lock);
    if(sk->dgram_cnt > 0) {
      d = list_first_entry(&sk->dgrams, struct dgram, list);
      rlen = d->len < len ? d->len : len;
      if(either_copyout(user_dst, buf, d->data, rlen) < 0) {
        release(&sk->lock);
        return -EFAULT;
      }
      if(from) {
        memset(from, 0, sizeof(*from));
        from->family = AF_INET;
        from->addr = d->from_addr;
        from->port = htons(d->from_port);
      }
      list_del_reinit(&d->list);
      kfree(d);
      sk->dgram_cnt--;
      release(&sk->lock);
      thread_wakeup_chan(&sk->dgrams);
      return rlen;
    }
    thread_sleep(&sk->dgrams, &sk->lock, &slice);
    release(&sk->lock);
  }
}

/* ---- addr / state ops ---------------------------------------------- */

int
sock_bind(struct file *f, struct ksockaddr_in *sa)
{
  struct sock *sk = (struct sock *)f->private_data;

  if(sa->family != AF_INET)
    return -EAFNOSUPPORT;
  if(sa->addr != INADDR_LOOPBACK && sa->addr != INADDR_ANY)
    return -EADDRNOTAVAIL;
  if(sk->kind != SK_TCP_LISTEN && sk->kind != SK_TCP_CONN && sk->kind != SK_UDP)
    return -EBADF;
  if(sk->lport != 0)
    return -EINVAL; /* already bound */
  sk->laddr = sa->addr;
  return port_register(sk, ntohs(sa->port));
}

int
sock_listen(struct file *f, int backlog)
{
  struct sock *sk = (struct sock *)f->private_data;

  if(sk->kind != SK_TCP_CONN)
    return -EBADF;
  if(backlog < 0)
    return -EINVAL;
  if(sk->lport == 0) {
    int r = port_register(sk, 0); /* autobind */
    if(r < 0)
      return r;
  }
  sk->kind = SK_TCP_LISTEN;
  return 0;
}

/* accept: pop the next queued connector (blocks until one arrives or
 * a signal interrupts) */
int
sock_accept(struct file *f, struct file **nfp, struct ksockaddr_in *peer)
{
  struct sock *sk = (struct sock *)f->private_data;
  struct tcb *t = mythread();
  struct timespec slice = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};

  if(sk->kind != SK_TCP_LISTEN)
    return -EINVAL;
  for(;;) {
    struct sock *c;
    struct file *nf;

    if(signal_intr_pending(t))
      return -EINTR;
    acquire(&sk->lock);
    if(sk->closed) {
      release(&sk->lock);
      return -EINVAL;
    }
    if(sk->pend_cnt > 0) {
      c = sk->pend[sk->pend_head];
      sk->pend[sk->pend_head] = 0;
      sk->pend_head = (sk->pend_head + 1) % SOCK_QLEN;
      sk->pend_cnt--;
      release(&sk->lock);
      if((nf = filealloc()) == 0) {
        pipeclose(c->wp, 1);
        pipeclose(c->rp, 0);
        kfree(c);
        return -ENOMEM;
      }
      nf->type = FD_SOCKET;
      SET_READABLE(nf->flags);
      SET_WRITABLE(nf->flags);
      nf->private_data = c;
      *nfp = nf;
      if(peer) {
        memset(peer, 0, sizeof(*peer));
        peer->family = AF_INET;
        peer->addr = INADDR_LOOPBACK;
        peer->port = htons(c->peer_port);
      }
      return 0;
    }
    thread_sleep(&sk->pend, &sk->lock, &slice);
    release(&sk->lock);
  }
}

int
sock_connect(struct file *f, struct ksockaddr_in *sa)
{
  struct sock *sk = (struct sock *)f->private_data;
  struct sock *lsn, *srv;
  struct pipe *pa, *pb;

  if(sa->family != AF_INET)
    return -EAFNOSUPPORT;
  if(sa->addr != INADDR_LOOPBACK && sa->addr != INADDR_ANY)
    return -ENETUNREACH;
  if(sa->port == 0)
    return -EADDRNOTAVAIL;

  if(sk->kind == SK_UDP) {
    sk->raddr = sa->addr == INADDR_ANY ? INADDR_LOOPBACK : sa->addr;
    sk->rport = ntohs(sa->port);
    sk->connected = 1;
    if(sk->lport == 0)
      return port_register(sk, 0); /* autobind: replies need a port */
    return 0;
  }
  if(sk->kind != SK_TCP_CONN)
    return -EBADF;

  /* loopback connect: build the pipe pair, hand the server end to
   * the listener's queue; the "handshake" completes when accept
   * pops it (connect returns immediately -- documented shortcut) */
  if((lsn = port_lookup(SK_TCP_LISTEN, ntohs(sa->port))) == 0)
    return -ECONNREFUSED;
  acquire(&lsn->lock);
  if(lsn->closed || lsn->pend_cnt >= SOCK_QLEN) {
    release(&lsn->lock);
    return -ECONNREFUSED;
  }
  if((pa = pipenew()) == 0 || (pb = pipenew()) == 0) {
    if(pa)
      kfree(pa); /* never shared: direct free, like pipealloc's bad path */
    if(pb)
      kfree(pb);
    release(&lsn->lock);
    return -ENOMEM;
  }
  if((srv = sock_new_stream(pa, pb)) == 0) { /* server reads pa, writes pb */
    kfree(pa);
    kfree(pb);
    release(&lsn->lock);
    return -ENOMEM;
  }
  if(sk->lport == 0 && port_register(sk, 0) < 0) {
    kfree(srv);
    kfree(pa);
    kfree(pb);
    release(&lsn->lock);
    return -EADDRNOTAVAIL;
  }
  /* re-verify the listener still accepts (it cannot be released
   * while we hold its lock, but the port may have moved) */
  acquire(&sk->lock);
  if(sk->kind != SK_TCP_CONN || sk->rp || sk->wp) {
    release(&sk->lock);
    kfree(srv);
    kfree(pa);
    kfree(pb);
    release(&lsn->lock);
    return -EISCONN;
  }
  sk->rp = pb;       /* we read what the server writes */
  sk->wp = pa;       /* what we write goes to the server */
  sk->peer_port = ntohs(sa->port); /* for getpeername */
  srv->peer_port = sk->lport;
  srv->lport = 0;    /* accepted sock is unbound (fresh endpoint) */
  release(&sk->lock);
  lsn->pend[(lsn->pend_head + lsn->pend_cnt) % SOCK_QLEN] = srv;
  lsn->pend_cnt++;
  release(&lsn->lock);
  thread_wakeup_chan(&lsn->pend);
  return 0;
}

int
sock_getname(struct file *f, struct ksockaddr_in *sa)
{
  struct sock *sk = (struct sock *)f->private_data;

  memset(sa, 0, sizeof(*sa));
  sa->family = AF_INET;
  sa->addr = sk->laddr == INADDR_ANY ? INADDR_ANY : sk->laddr;
  sa->port = htons(sk->lport);
  return 0;
}

int
sock_getpeer(struct file *f, struct ksockaddr_in *sa)
{
  struct sock *sk = (struct sock *)f->private_data;

  if(sk->kind != SK_TCP_CONN)
    return -ENOTCONN;
  memset(sa, 0, sizeof(*sa));
  sa->family = AF_INET;
  sa->addr = INADDR_LOOPBACK;
  sa->port = htons(sk->peer_port);
  return 0;
}

int
sock_shutdown(struct file *f, int how)
{
  struct sock *sk = (struct sock *)f->private_data;

  if(sk->kind != SK_TCP_CONN)
    return -ENOTCONN;
  if(how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR)
    return -EINVAL;
  if((how == SHUT_RD || how == SHUT_RDWR) && !sk->rd_shut) {
    sk->rd_shut = 1;
    if(sk->rp)
      pipeclose(sk->rp, 0); /* peer writes now fail */
  }
  if((how == SHUT_WR || how == SHUT_RDWR) && !sk->wr_shut) {
    sk->wr_shut = 1;
    if(sk->wp)
      pipeclose(sk->wp, 1); /* peer reads now EOF */
  }
  return 0;
}

/* ---- ppoll readiness ------------------------------------------------ */

short
sock_ready(struct file *f, short events)
{
  struct sock *sk = (struct sock *)f->private_data;
  short re = 0;

  if(sk->kind == SK_TCP_CONN) {
    /* stream: read bits from rp (POLLIN, POLLHUP when the peer
     * closed its write side), write bits from wp (POLLOUT, POLLERR
     * when the peer closed its read side) */
    if(sk->rp == 0 && sk->wp == 0)
      return 0; /* unconnected: nothing to report */
    if(sk->rd_shut)
      re |= POLLIN | POLLRDNORM | POLLHUP;
    else
      re |= pipeready(sk->rp, events);
    if(sk->wr_shut)
      re |= POLLERR;
    else
      re |= pipeready(sk->wp, events) & (POLLOUT | POLLWRNORM | POLLERR);
    return re & (events | POLLERR | POLLHUP | POLLNVAL);
  }
  if(sk->kind == SK_TCP_LISTEN) {
    if(sk->pend_cnt > 0)
      re |= POLLIN | POLLRDNORM;
    return re & events;
  }
  if(sk->kind == SK_UDP) {
    acquire(&sk->lock);
    if(sk->dgram_cnt > 0)
      re |= POLLIN | POLLRDNORM;
    if(sk->dgram_cnt < SOCK_QLEN)
      re |= POLLOUT | POLLWRNORM;
    release(&sk->lock);
    return re & events;
  }
  return 0;
}

/* ---- socket() ------------------------------------------------------- */

/* getsockopt(SO_TYPE) support: the socket kind without exposing
 * struct sock outside socket.c */
int
sock_type(struct file *f)
{
  struct sock *sk = (struct sock *)f->private_data;

  if(sk->kind == SK_UDP)
    return SOCK_DGRAM;
  return SOCK_STREAM;
}

int
sock_alloc(int type, struct file **fp)
{
  struct sock *sk;
  struct file *f;

  sock_init_once();
  if(type != SOCK_STREAM && type != SOCK_DGRAM)
    return -EPROTONOSUPPORT;
  if((sk = sock_new(type == SOCK_DGRAM ? SK_UDP : SK_TCP_CONN)) == 0)
    return -ENOMEM;
  if((f = filealloc()) == 0) {
    kfree(sk);
    return -ENOMEM;
  }
  f->type = FD_SOCKET;
  SET_READABLE(f->flags);
  SET_WRITABLE(f->flags);
  f->private_data = sk;
  *fp = f;
  return 0;
}
