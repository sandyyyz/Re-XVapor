#include "types.h"
#include "arch.h"
#include "timer.h"
#include "param.h"
#include "proc.h"
#include "defs.h"
#include "uname.h"
#include "debug.h"
#include "sysinfo.h"
#include "ext4fs.h"
#include "signal.h"
#include "file.h"
#include "poll.h"
#include "trap.h"
#include "errno.h"
#include "socket.h"
#include "spinlock.h"

/* ---- ppoll(2) machinery ------------------------------------------- */

/* every ppoll/epoll sleeper waits on this one channel; any pipe
 * state change wakes it (see poll_wake()) */
struct spinlock ppoll_lock;
int ppoll_chan;

/* bounded kernel copy of the user pollfd array */
#define MAX_POLL_FDS 64

void
ppollinit(void)
{
    initlock(&ppoll_lock, "ppoll");
}

/* wake all ppoll sleepers: called on every pipe data/space/close
 * state change so they re-check their fd sets (harmless no-op when
 * nobody is waiting) */
void
poll_wake(void)
{
    thread_wakeup_chan(&ppoll_chan);
}

/* revents for a non-pipe fd, given the requested event bits: also
 * the epoll readiness oracle (epoll.c) */
short
fd_revents(struct file *f, short events)
{
    switch (f->type) {
    case FD_PIPE: {
        /* pipeready is PIPE-level (it cannot know which end this
         * file is): mask the result by the file's own open mode --
         * a read-only end never reports write-readiness (b32, shared
         * by ppoll and epoll) */
        short re = pipeready(f->pipe, events);
        if (!IS_WRITABLE(f->flags))
            re &= ~(POLLOUT | POLLWRNORM);
        if (!IS_READABLE(f->flags))
            re &= ~(POLLIN | POLLPRI | POLLRDNORM);
        return re;
    }
    case FD_SOCKET:
        return sock_ready(f, events);
    case FD_DEVICE:
        /* console input may still block inside read(); reporting it
         * ready keeps shell-style poll-then-read loops working (the
         * read blocks instead of the poll spinning) */
        return events & (POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM);
    default:
        /* regular files/directories (ext4, VFS): I/O never blocks */
        {
            short re = events & (POLLIN | POLLRDNORM);
            if (IS_WRITABLE(f->flags))
                re |= events & (POLLOUT | POLLWRNORM);
            return re;
        }
    }
}

extern struct proc proc[NPROC];

struct utsname g_uts;

uint64 sys_times(void){ 
    struct tms ptms;
    uint64 utms;
    argaddr(0, &utms);
    struct proc *curr_p = myproc();
    ptms.tms_utime = curr_p->utime;
    ptms.tms_stime = curr_p->ktime;
    ptms.tms_cstime = 0;
    ptms.tms_cutime = 0;

    struct proc *p;
    for (p = proc; p < proc + NPROC; p++)
    {
        acquire(&p->lock);
        if (p->parent == curr_p)
        {
            ptms.tms_cutime += p->utime;
            ptms.tms_cstime += p->ktime;
        }
        release(&p->lock);
    }
    if (copyout(curr_p->mm->pagetable, utms, (char *)&ptms, sizeof(ptms)) < 0)
        return -1;
    return ptms.tms_utime + ptms.tms_stime;
}

uint64
sys_uname(void)
{
    uint64 addr;
    argaddr(0, &addr);

    if (copyout(myproc()->mm->pagetable, addr, (char *)&g_uts, sizeof(g_uts)) < 0)
        return -1;
    return 0;
}

uint64
sys_sched_yield(void)
{
    thread_yield();
    return 0;
}


uint64
sys_gettimeofday(void)
{
    uint64 addr;
    argaddr(0, &addr);
    uint64 t = arch_clock();
    struct timeval ts;
    ts.tv_sec = t / CLK_FREQ;
    ts.tv_usec = (t % CLK_FREQ) * 1000000 / CLK_FREQ;
    // printf("%d  %d\n",ts.tv_sec,ts.tv_usec);
    if (copyout(myproc()->mm->pagetable, addr, (char *)&ts, sizeof(struct timeval)) < 0)
        return -1;
    return 0;
}


static // from FreeBSD.
int
do_rand_kernel(unsigned long *ctx)
{
/*
 * Compute x = (7^5 * x) mod (2^31 - 1)
 * without overflowing 31 bits:
 *      (2^31 - 1) = 127773 * (7^5) + 2836
 * From "Random number generators: good ones are hard to find",
 * Park and Miller, Communications of the ACM, vol. 31, no. 10,
 * October 1988, p. 1195.
 */
    long hi, lo, x;

    /* Transform to [1, 0x7ffffffe] range. */
    x = (*ctx % 0x7ffffffe) + 1;
    hi = x / 127773;
    lo = x % 127773;
    x = 16807 * lo - 2836 * hi;
    if (x < 0)
        x += 0x7fffffff;
    /* Transform to [0, 0x7ffffffd] range. */
    x--;
    *ctx = x;
    return (x);
}


unsigned long rand_next_kernel = 1;

int randkernel(void)
{
    return (do_rand_kernel(&rand_next_kernel));
}

/**
 * @brief getrandom() - get random bytes
 * 
 * @return  On success, getrandom() returns the number of bytes that were
       copied to the buffer buf.  This may be less than the number of
       bytes requested via buflen if either GRND_RANDOM was specified in
       flags and insufficient entropy was present in the random source or
       the system call was interrupted by a signal.

       On error, -1 is returned, and errno is set to indicate the error.
 */
uint64 sys_getrandom(void)
{
//        ssize_t getrandom(void buf[.buflen], size_t buflen, unsigned int flags);
    uint64 addr;
    uint64 buflen;
    argaddr(0, &addr);
    argaddr(1, &buflen);
    if (buflen > 4096)
        return -1;
    char *buf = (char *)kmalloc(buflen);
    if (buf == NULL)
        return -1;
    for (uint64 i = 0; i < buflen; i++)
        buf[i] = randkernel();
    if (copyout(myproc()->mm->pagetable, addr, buf, buflen) < 0) {
        kfree(buf); /* was leaked: a repeatable bad user pointer
                       exhausted the kernel heap */
        return -EFAULT;
    }
    kfree(buf);
    return buflen;
}

//TODO

uint64 sys_getuid() {
    return 0;
}

uint64 sys_setuid() {
    return 0; 
}

uint64 sys_getgid() {
    return 0;
}

uint64 sys_setgid() {
    return 0;
}

uint64 sys_geteuid() {
    return 0;
}

/**
 * @brief ppoll() - wait for events on file descriptors
 * @property int ppoll(struct pollfd *fds, nfds_t nfds,
        const struct timespec *timeout_ts, const sigset_t *sigmask);
 * @return On success, ppoll() returns the number of file descriptors
       ready for reading or writing, or 0 if the timeout expired.  On
       error, -1 is returned, and errno is set to indicate the error.
 *
 * Readiness rules: pipes report real state (data/space/closed ends);
 * regular files and directories never block, so they always report
       ready; devices report ready (a console read may still block in
       read()).
 *
 * Sleepers all share one global wait channel that every pipe state
       change wakes (thundering herd, but the fd sets are tiny and it
       keeps the wait correct without per-fd wait queues). A signal
       wakes the sleeper immediately (proc_sendsignal_all_thread ->
       thread_try_wakeup); the one-tick slice timeout is a backstop.
 */
uint64 sys_ppoll() {
    uint64 fds_addr;
    uint64 nfds;
    uint64 tmo_addr;
    uint64 sigmask_addr;
    struct proc *p = myproc();
    struct tcb *t = mythread();
    struct kpollfd kfds[MAX_POLL_FDS];
    struct file *files[MAX_POLL_FDS];
    short fixed_revents[MAX_POLL_FDS];
    uint64 deadline = 0;
    int has_deadline = 0;
    sigset_t set, saved;
    int masked = 0;
    int i, n = -1;

    argaddr(0, &fds_addr);
    argaddr(1, &nfds);
    argaddr(2, &tmo_addr);
    argaddr(3, &sigmask_addr);
    if (nfds > MAX_POLL_FDS)
        return -EINVAL;
    if (nfds > 0 &&
        copyin(p->mm->pagetable, (char *)kfds, fds_addr,
               nfds * sizeof(kfds[0])) < 0)
        return -EFAULT;

    /* snapshot the file objects (with a reference each) so a close()
     * racing on another thread cannot free them under us */
    for (i = 0; i < (int)nfds; i++) {
        files[i] = 0;
        fixed_revents[i] = 0;
        kfds[i].revents = 0;
        if (kfds[i].fd < 0)
            continue; /* negative fd: ignored, revents stays 0 */
        if (kfds[i].fd >= NOFILE || p->fdt->ofile[kfds[i].fd] == 0) {
            fixed_revents[i] = POLLNVAL;
            continue;
        }
        files[i] = filedup(p->fdt->ofile[kfds[i].fd]);
    }

    if (tmo_addr) {
        struct timespec ts;
        if (copyin(p->mm->pagetable, (char *)&ts, tmo_addr, sizeof(ts)) < 0) {
            n = -EFAULT;
            goto out;
        }
        if (ts.tv_sec < 0 || ts.tv_nsec < 0 ||
            ts.tv_nsec >= 1000000000L) {
            n = -EINVAL;
            goto out;
        }
        uint64 tmo_ticks = TIMESPEC2TICKS(ts);
        if (tmo_ticks == 0 && (ts.tv_sec != 0 || ts.tv_nsec != 0))
            tmo_ticks = 1; /* a nonzero timeout sleeps at least one tick */
        deadline = get_ticksnow() + tmo_ticks;
        has_deadline = 1;
    }

    if (sigmask_addr) {
        if (copyin(p->mm->pagetable, (char *)&set, sigmask_addr,
                   sizeof(set)) < 0) {
            n = -EFAULT;
            goto out;
        }
        do_sigprocmask(SIG_SETMASK, &set, &saved);
        masked = 1;
    }

    /* sleep in one-tick slices: a signal wakes us immediately
     * (proc_sendsignal_all_thread -> thread_try_wakeup), and pipe
     * events through poll_wake(); the slice timeout is only a
     * backstop against a missed wakeup */
    struct timespec slice = {
        .tv_sec = 0,
        .tv_nsec = 1000000000 / TICKS_PER_SECOND};

    for (;;) {
        /* a pending unblocked signal beats the wait: ppoll must
         * return -EINTR instead of sleeping through it */
        if (signal_intr_pending(t)) {
            n = -EINTR;
            break;
        }

        acquire(&ppoll_lock);
        n = 0;
        for (i = 0; i < (int)nfds; i++) {
            if (files[i])
                kfds[i].revents = fd_revents(files[i], kfds[i].events);
            else
                kfds[i].revents = fixed_revents[i];
            if (kfds[i].revents)
                n++;
        }
        if (n > 0) {
            release(&ppoll_lock);
            break;
        }
        if (has_deadline && get_ticksnow() >= deadline) {
            release(&ppoll_lock);
            n = 0; /* timeout expired */
            break;
        }
        /* thread_sleep releases ppoll_lock and REACQUIRES it on
         * return, so drop it before looping */
        thread_sleep(&ppoll_chan, &ppoll_lock, &slice);
        release(&ppoll_lock);
    }

    if (n >= 0 && nfds > 0 &&
        copyout(p->mm->pagetable, fds_addr, (char *)kfds,
                nfds * sizeof(kfds[0])) < 0)
        n = -EFAULT;

    if (masked)
        do_sigprocmask(SIG_SETMASK, &saved, NULL);

out:
    for (i = 0; i < (int)nfds; i++)
        if (files[i])
            fileclose(files[i], 0);
    return n;
}


uint64 sys_clock_gettime() {
    uint64 clkid;
    uint64 tp;
    arguint64(0, &clkid);
    argaddr(1, &tp);

    volatile struct timespec ts;
    ts = TIME2TIMESPEC(arch_clock());
    if(copyout(myproc()->mm->pagetable, tp, (char *)&ts, sizeof(ts)) < 0)
        return -1;
    return 0;
}

uint64 sys_syslog(void) {
    int priority;
    uint64 addr;
    argint(0, &priority);
    argaddr(1, &addr);

    char buf[128];
    if (copyin(myproc()->mm->pagetable, buf, addr, sizeof(buf)) < 0) {
        return -1;
    }
    /* user bytes carry no NUL guarantee: 128 non-zero bytes would run
     * printf("%s") off the end of the stack buffer */
    buf[sizeof(buf) - 1] = '\0';

    Log("%s", buf);
    return 0;
}

/* sigsuspend(2): replace the signal mask and sleep until a signal is
 * delivered. POSIX restores the mask (and returns EINTR) only after a
 * handler has run; here the mask is restored just before returning,
 * so the delivery -- which happens on the user-return path -- sees
 * the original mask and the handler runs with the pre-suspend mask
 * instead of the suspend mask. Sleeps in one-tick slices (same
 * one-tick-slice backstop as ppoll). */
uint64 sys_rt_sigsuspend(void)
{
    uint64 mask_addr;
    sigset_t set, old;
    struct proc *p = myproc();
    struct tcb *t = mythread();
    argaddr(0, &mask_addr);
    if (mask_addr == 0)
        return -EFAULT;
    if (copyin(p->mm->pagetable, (char *)&set, mask_addr, sizeof(set)) < 0)
        return -EFAULT;
    /* SIGKILL/SIGSTOP must remain deliverable */
    sig_del_set_mask(set, sig_gen_mask(SIGKILL) | sig_gen_mask(SIGSTOP));

    acquire(&t->sig_pending.siglock);
    old = t->blocked;
    t->blocked = set;
    release(&t->sig_pending.siglock);

    for (;;) {
        if (signal_intr_pending(t))
            break;
        struct timespec one_tick = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};
        acquire(&t->sig_pending.siglock);
        /* thread_sleep releases the lock while sleeping and
         * reacquires it before returning: do not acquire twice */
        thread_sleep(&t->sig_pending, &t->sig_pending.siglock, &one_tick);
        release(&t->sig_pending.siglock);
    }

    acquire(&t->sig_pending.siglock);
    t->blocked = old;
    release(&t->sig_pending.siglock);
    return -EINTR;
}

uint64 sys_sysinfo(void) {
    uint64 addr;
    argaddr(0, &addr);

    struct sysinfo info;
    info.uptime = TIME2SEC(arch_clock());
    info.totalram = totalram_bytes();
    info.freeram = freemem_bytes();
    info.sharedram = 0; // not supported
    info.bufferram = 0; // not supported
    info.totalswap = 0; // not supported
    info.freeswap = 0; // not supported
    info.procs = procs_cnt();
    
    if (copyout(myproc()->mm->pagetable, addr, (char *)&info, sizeof(info)) < 0) {
        return -1;
    }
    
    return 0;
}

// static int qemu_raw_poweroff() {
//     volatile uint32_t *poweroff = (uint32_t *)FINISHER_BASE;
//     *poweroff = 0x5555; 
//     // while(1);
//     return 0;
// }

static int opensbi_poweroff(int sysfail) {
    arch_shutdown(sysfail);
    return 0;
}

/* sync(2)/syncfs(2): push the ext4 cache to the block device. The
 * lwext4 cache runs in write-back mode (enabled at mount); toggling
 * it off flushes everything, then we re-enable it. The reboot path
 * additionally stops the journal (ext4_shutdown_flush). */
static int ext4_sync_all(void) {
    int r = 0;
    if (ext4_cache_write_back("/", false) != EOK)
        r = -1;
    if (ext4_cache_write_back("/", true) != EOK)
        r = -1;
    return r;
}

uint64 sys_sync(void) {
    return ext4_sync_all();
}

uint64 sys_syncfs(void) {
    int fd;
    argint(0, &fd);
    return ext4_sync_all();
}

/* reboot(2) as specified by Linux: magic + command. The kernel used to
 * expose this under the MADE-UP syscall number 4 -- which is Linux
 * unlinkat -- so any program that tried unlinkat() would have powered
 * the machine off, and real reboot(2) users (busybox poweroff) failed
 * with EPERM because 142 was unimplemented. */
uint64 sys_reboot(void) {
    int magic1, magic2, cmd;
    argint(0, &magic1);
    argint(1, &magic2);
    argint(2, &cmd);

    if (magic1 != (int)0xfee1dead ||
        (magic2 != (int)0x28121969 && magic2 != (int)0xfeed0000 + cmd))
        return -EINVAL;

    switch (cmd) {
    case 0x01234567: /* LINUX_REBOOT_CMD_RESTART */
    case 0xA1B2C3D4: /* LINUX_REBOOT_CMD_RESTART2 (args ignored) */
        ext4_shutdown_flush();
        arch_reboot();
        break;
    case 0xCDEF0123:  /* LINUX_REBOOT_CMD_HALT */
    case 0x4321FEDC:  /* LINUX_REBOOT_CMD_POWER_OFF */
        ext4_shutdown_flush();
        opensbi_poweroff(0);
        break;
    case 0x00000000: /* LINUX_REBOOT_CMD_CAD_ON (no ctrl-alt-del here) */
    case 0x00000001: /* LINUX_REBOOT_CMD_CAD_OFF */
        return 0;
    default:
        return -EINVAL;
    }
    /* arch reset should not return; if it did, report failure */
    return -EINVAL;
}
/* b33: known-but-unimplemented msync. The table stub keeps the
 * unknown-syscall WARN quiet (lmbench's lat_pagefault calls it
 * expecting failure and falls back) while returning the same
 * -ENOSYS the dispatcher would. */
uint64
sys_msync(void)
{
    return -ENOSYS;
}
