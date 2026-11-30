/* kernel/ipc/epoll.c: level-triggered epoll(2) (b32).
 *
 * epoll over the ppoll readiness machinery: a registration is a
 * HELD struct file reference plus an interest mask in POLL terms
 * (the EPOLL* user bits are numeric equals of the POLL* bits, so
 * fd_revents speaks the mask directly). epoll_wait is ppoll with a
 * persistent registration set: scan the items, and when nothing is
 * ready sleep on the same ppoll_chan the pipes/sockets broadcast
 * through (poll_wake), one-tick slices as the backstop -- the exact
 * ppoll discipline.
 *
 * Semantics deliberately NOT implemented (documented):
 *  - edge-triggered (EPOLLET): accepted and ignored -- an ET user
 *    gets LT behavior, i.e. possibly MORE wakeups, never fewer;
 *  - EPOLLONESHOT: rejected with EINVAL (cannot be emulated by LT);
 *  - epoll-inside-epoll: EPERM (nesting needs the callback machinery
 *    this design does not have);
 *  - no wait-queue callbacks: readiness is re-computed per scan, so
 *    epoll_wait is O(n) in registrations, same as ppoll.
 */
#include "types.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "proc.h"
#include "thread.h"
#include "file.h"
#include "futex.h"
#include "signal.h"
#include "timer.h"
#include "trap.h"
#include "errno.h"
#include "debug.h"

#define EP_MAX_ITEMS  64    /* registrations per epoll fd */
#define EP_MAX_EVENTS 64    /* epoll_wait maxevents bound */

/* user ABI constants (sys/epoll.h numerics) */
#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

#define EPOLLIN       0x001u
#define EPOLLPRI      0x002u
#define EPOLLOUT      0x004u
#define EPOLLERR      0x008u
#define EPOLLHUP      0x010u
#define EPOLLRDNORM   0x040u
#define EPOLLWRNORM   0x100u
#define EPOLLRDHUP    0x2000u
#define EPOLLONESHOT  0x40000000u
#define EPOLLET       0x80000000u

/* the interest bits we can honor in fd_revents terms */
#define EP_INTEREST  (EPOLLIN | EPOLLPRI | EPOLLOUT | \
                      EPOLLRDNORM | EPOLLWRNORM | EPOLLRDHUP)

/* the user struct epoll_event: 12 bytes, packed (glibc ABI) */
struct k_epoll_event {
  uint32_t events;
  uint64_t data;
} __attribute__((packed));

struct ep_item {
  struct file *file;   /* held reference (filedup'ed at ADD) */
  uint32_t events;     /* interest mask, POLL terms */
  uint64_t data;       /* epoll_event.data passthrough */
};

struct eventpoll {
  struct spinlock lock;
  int nitems;
  struct ep_item items[EP_MAX_ITEMS];
};

/* the close path: drop every registration's file reference, then the
 * object. Called from fileclose with no ftable lock held (like
 * sock_close / pipeclose). */
void
epoll_close(struct file *f)
{
  struct eventpoll *ep = (struct eventpoll *)f->private_data;
  int i;

  if (ep == 0)
    return;
  acquire(&ep->lock);
  for (i = 0; i < ep->nitems; i++)
    fileclose(ep->items[i].file, 0);
  ep->nitems = 0;
  release(&ep->lock);
  kfree((char *)ep);
  f->private_data = 0;
}

static int
epoll_from_fd(int fd, struct eventpoll **epp)
{
  struct proc *p = myproc();

  if (fd < 0 || fd >= NOFILE || p->fdt->ofile[fd] == 0)
    return -EBADF;
  if (p->fdt->ofile[fd]->type != FD_EPOLL)
    return -EINVAL;
  *epp = (struct eventpoll *)p->fdt->ofile[fd]->private_data;
  return 0;
}

uint64
sys_epoll_create1(void)
{
  uint64 flags;
  struct eventpoll *ep;
  struct file *f;
  int fd;

  arguint64(0, &flags);
  /* EPOLL_CLOEXEC (0x80000) is the only defined flag; the fd table has
   * no CLOEXEC semantics (no exec-closing yet) -- accept and ignore */
  if (flags & ~0x80000u)
    return -EINVAL;

  ep = kmalloc(sizeof(struct eventpoll));
  if (ep == 0)
    return -ENOMEM;
  memset(ep, 0, sizeof(*ep));
  initlock(&ep->lock, "epoll");

  if ((f = filealloc()) == 0) {
    kfree((char *)ep);
    return -ENFILE;
  }
  if ((fd = fdalloc(f)) < 0) {
    fileclose(f, 0);
    kfree((char *)ep);
    return -EMFILE;
  }
  /* no READABLE/WRITABLE flags: read()/write() on the epoll fd are
   * rejected by the generic I/O paths before any type dispatch */
  f->type = FD_EPOLL;
  f->private_data = ep;
  return fd;
}

static struct ep_item *
epoll_find(struct eventpoll *ep, int fd)
{
  struct proc *p = myproc();
  int i;

  for (i = 0; i < ep->nitems; i++)
    if (ep->items[i].file == p->fdt->ofile[fd])
      return &ep->items[i];
  return 0;
}

uint64
sys_epoll_ctl(void)
{
  int epfd, op, fd;
  uint64 ev_addr;
  struct proc *p = myproc();
  struct eventpoll *ep;
  struct ep_item *it;
  struct file *tf;
  struct k_epoll_event kev;
  int64_t ret;

  argint(0, &epfd);
  argint(1, &op);
  argint(2, &fd);
  argaddr(3, &ev_addr);

  if ((ret = epoll_from_fd(epfd, &ep)) < 0)
    return (uint64)ret;

  if (fd < 0 || fd >= NOFILE || (tf = p->fdt->ofile[fd]) == 0)
    return -EBADF;
  if (fd == epfd)
    return -EINVAL;
  if (tf->type == FD_EPOLL)
    return -EPERM;   /* nesting needs the callback machinery */

  acquire(&ep->lock);
  it = epoll_find(ep, fd);
  switch (op) {
  case EPOLL_CTL_ADD:
    if (it) {
      ret = -EEXIST;
      break;
    }
    if (copyin(p->mm->pagetable, (char *)&kev, ev_addr, sizeof(kev)) < 0) {
      ret = -EFAULT;
      break;
    }
    /* ONESHOT cannot be emulated by a level-triggered scan; ET is
     * accepted and ignored (an ET user gets more wakeups, not fewer) */
    if (kev.events & EPOLLONESHOT) {
      ret = -EINVAL;
      break;
    }
    if (ep->nitems == EP_MAX_ITEMS) {
      ret = -ENOMEM;
      break;
    }
    if ((tf = filedup(p->fdt->ofile[fd])) == 0) {
      ret = -EMFILE;
      break;
    }
    it = &ep->items[ep->nitems++];
    it->file = tf;
    it->events = (uint32_t)(kev.events & EP_INTEREST);
    it->data = kev.data;
    ret = 0;
    break;
  case EPOLL_CTL_MOD:
    if (it == 0) {
      ret = -ENOENT;
      break;
    }
    if (copyin(p->mm->pagetable, (char *)&kev, ev_addr, sizeof(kev)) < 0) {
      ret = -EFAULT;
      break;
    }
    if (kev.events & EPOLLONESHOT) {
      ret = -EINVAL;
      break;
    }
    it->events = (uint32_t)(kev.events & EP_INTEREST);
    it->data = kev.data;
    ret = 0;
    break;
  case EPOLL_CTL_DEL:
    if (it == 0) {
      ret = -ENOENT;
      break;
    }
    fileclose(it->file, 0);
    *it = ep->items[--ep->nitems];   /* swap-with-last removal */
    ret = 0;
    break;
  default:
    ret = -EINVAL;
    break;
  }
  release(&ep->lock);
  return (uint64)ret;
}

uint64
sys_epoll_pwait(void)
{
  int epfd, maxevents, timeout;
  uint64 events_addr, sigmask_addr, sigsetsize;
  struct proc *p = myproc();
  struct tcb *t = mythread();
  struct eventpoll *ep;
  struct k_epoll_event out[EP_MAX_EVENTS];
  sigset_t set, saved;
  int masked = 0;
  uint64 deadline = 0;
  int has_deadline = 0;
  int64_t n = -EINVAL;
  int i;

  argint(0, &epfd);
  argaddr(1, &events_addr);
  argint(2, &maxevents);
  argint(3, &timeout);
  argaddr(4, &sigmask_addr);
  arguint64(5, &sigsetsize);

  if (maxevents <= 0 || maxevents > EP_MAX_EVENTS)
    return -EINVAL;
  {
    int rret = epoll_from_fd(epfd, &ep);
    if (rret < 0)
      return (uint64)rret;
  }

  if (sigmask_addr) {
    if (sigsetsize != sizeof(sigset_t))
      return -EINVAL;
    if (copyin(p->mm->pagetable, (char *)&set, sigmask_addr,
               sizeof(set)) < 0)
      return -EFAULT;
    do_sigprocmask(SIG_SETMASK, &set, &saved);
    masked = 1;
  }

  if (timeout > 0) {
    /* int milliseconds -> ticks, rounded up, at least one */
    uint64 tmo_ticks = ((uint64)timeout * TICKS_PER_SECOND + 999) / 1000;
    if (tmo_ticks == 0)
      tmo_ticks = 1;
    deadline = get_ticksnow() + tmo_ticks;
    has_deadline = 1;
  }
  /* timeout == 0: immediate (one scan, no sleep); -1: forever */

  /* the ppoll discipline: one-tick slices on ppoll_chan -- poll_wake
   * broadcasts without holding ppoll_lock, so the slice is the
   * backstop against a missed broadcast */
  struct timespec slice = {
    .tv_sec = 0,
    .tv_nsec = 1000000000 / TICKS_PER_SECOND};

  for (;;) {
    if (signal_intr_pending(t)) {
      n = -EINTR;
      break;
    }

    n = 0;
    acquire(&ep->lock);
    for (i = 0; i < ep->nitems && n < maxevents; i++) {
      if (ep->items[i].events == 0)
        continue;
      short re = fd_revents(ep->items[i].file,
                            (short)ep->items[i].events);
      if (re) {
        out[n].events = (uint32_t)re;
        out[n].data = ep->items[i].data;
        n++;
      }
    }
    release(&ep->lock);
    if (n > 0)
      break;
    if (timeout == 0) {
      n = 0;   /* immediate check: nothing ready */
      break;
    }
    if (has_deadline && get_ticksnow() >= deadline) {
      n = 0;   /* timed out */
      break;
    }
    acquire(&ppoll_lock);
    thread_sleep(&ppoll_chan, &ppoll_lock, &slice);
    release(&ppoll_lock);
  }

  if (n > 0 &&
      copyout(p->mm->pagetable, events_addr, (char *)out,
              (uint64)n * sizeof(out[0])) < 0)
    n = -EFAULT;

  if (masked)
    do_sigprocmask(SIG_SETMASK, &saved, NULL);

  return (uint64)n;
}
