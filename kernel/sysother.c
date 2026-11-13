#include "types.h"
#include "riscv.h"
#include "timer.h"
#include "param.h"
#include "proc.h"
#include "defs.h"
#include "uname.h"
#include "debug.h"
#include "sysinfo.h"
#include "ext4fs.h"
#include "signal.h"
#include "memlayout.h"
#include "sbi.h"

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
    if (copyout(curr_p->mm.pagetable, utms, (char *)&ptms, sizeof(ptms)) < 0)
        return -1;
    return ptms.tms_utime + ptms.tms_stime;
}

uint64
sys_uname(void)
{
    uint64 addr;
    argaddr(0, &addr);

    if (copyout(myproc()->mm.pagetable, addr, (char *)&g_uts, sizeof(g_uts)) < 0)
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
    uint64 t = r_time();
    struct timeval ts;
    ts.tv_sec = t / CLK_FREQ;
    ts.tv_usec = (t % CLK_FREQ) * 1000000 / CLK_FREQ;
    // printf("%d  %d\n",ts.tv_sec,ts.tv_usec);
    if (copyout(myproc()->mm.pagetable, addr, (char *)&ts, sizeof(struct timeval)) < 0)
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

static int randkernel(void)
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
    if (copyout(myproc()->mm.pagetable, addr, buf, buflen) < 0) {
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
 */
uint64 sys_ppoll() {
    uint64 fds_addr;
    uint64 nfds;
    uint64 timeout_ts_addr;
    uint64 sigmask_addr;
    argaddr(0, &fds_addr);
    argaddr(1, &nfds);
    argaddr(2, &timeout_ts_addr);
    argaddr(3, &sigmask_addr);
    /* not implemented: reporting every fd "ready" (the old `return
     * nfds`) made callers spin on unready descriptors. Fail honestly
     * so libc can fall back (or the caller can bail) */
    return -ENOSYS;
}


uint64 sys_clock_gettime() {
    uint64 clkid;
    uint64 tp;
    arguint64(0, &clkid);
    argaddr(1, &tp);

    volatile struct timespec ts;
    ts = TIME2TIMESPEC(rdtime());
    if(copyout(myproc()->mm.pagetable, tp, (char *)&ts, sizeof(ts)) < 0)
        return -1;
    return 0;
}

uint64 sys_syslog(void) {
    int priority;
    uint64 addr;
    argint(0, &priority);
    argaddr(1, &addr);

    char buf[128];
    if (copyin(myproc()->mm.pagetable, buf, addr, sizeof(buf)) < 0) {
        return -1;
    }
    /* user bytes carry no NUL guarantee: 128 non-zero bytes would run
     * printf("%s") off the end of the stack buffer */
    buf[sizeof(buf) - 1] = '\0';

    Log("%s", buf);
    return 0;
}

uint64 sys_sysinfo(void) {
    uint64 addr;
    argaddr(0, &addr);

    struct sysinfo info;
    info.uptime = TIME2SEC(rdtime());
    info.totalram = totalram_bytes();
    info.freeram = freemem_bytes();
    info.sharedram = 0; // not supported
    info.bufferram = 0; // not supported
    info.totalswap = 0; // not supported
    info.freeswap = 0; // not supported
    info.procs = procs_cnt();
    
    if (copyout(myproc()->mm.pagetable, addr, (char *)&info, sizeof(info)) < 0) {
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
    sbi_shutdown(sysfail);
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
        sbi_call(SBI_EXT_SRST, SBI_EXT_SRST_RESET,
                 SBI_SRST_RESET_TYPE_COLD_REBOOT, 0, 0, 0, 0, 0);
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
    /* sbi reset should not return; if it did, report failure */
    return -EINVAL;
}