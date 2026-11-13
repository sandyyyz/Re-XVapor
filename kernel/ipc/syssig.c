#include "types.h"
#include "../include/signal.h"
#include "debug.h"
#include "defs.h"
#include "proc.h"
#include "signal.h"

/**
 * @brief    The sigaction() system call is used to change the action taken by
       a process on receipt of a specific signal. (examine and change a signal action)

       signum specifies the signal and can be any valid signal except
       SIGKILL and SIGSTOP.

       If act is non-NULL, the new action for signal signum is installed
       from act.  If oldact is non-NULL, the previous action is saved in
       oldact.

 * 
 * @property int sigaction(int signum,
                     const struct sigaction *_Nullable restrict act,
                     struct sigaction *_Nullable restrict oldact);
 * @return sigaction() returns 0 on success; on error, -1 is returned, and
       errno is set to indicate the error.
 */
uint64 sys_sigaction() {
    int signum, ret;
    uint64 act_addr, oldact_addr;
    struct sigaction act, oldact;
    struct proc *p = myproc();

    argint(0, &signum);
    argaddr(1, &act_addr);
    argaddr(2, &oldact_addr);
#ifdef __DEBUG_SYS_SIGACTION
    Log("[sys_sigaction] signum: %d, act_addr: %p, oldact_addr: %p", signum, act_addr, oldact_addr);
#endif
    if(act_addr) {
        if(copyin(p->mm.pagetable, (char*) &act, act_addr, sizeof(act)) < 0) {
            return -1;
        }
#ifdef __DEBUG_SYS_SIGACTION
    Log("[sys_sigaction] act: sa_handler: %p, sa_flags: %d, sa_mask: %p", act.sa_handler, act.sa_flags, act.sa_mask);
#endif
    }
    ret = do_sigaction(signum, act_addr ? &act : NULL, oldact_addr ? &oldact : NULL);
    if(!ret && oldact_addr) {
        /* was (char*)&oldact_addr (the ADDRESS of the pointer, 8 bytes of
         * kernel stack leaked to userspace and garbage in oldact) */
        if(copyout(p->mm.pagetable, oldact_addr, (char*) &oldact, sizeof(oldact)) < 0) {
            return -1;
        }
    }
    return ret;
}

/**
 * @brief sigprocmask() is used to fetch and/or change the signal mask of
       the calling thread.
 * @property int syscall(SYS_rt_sigprocmask, int how,
                                  const kernel_sigset_t *_Nullable set,
                                  kernel_sigset_t *_Nullable oldset,
                                  size_t sigsetsize);
 * @return  sigprocmask() returns 0 on success.  On failure, -1 is returned
       and errno is set to indicate the error.
 */
uint64 sys_rt_sigprocmask() {
    int how, ret;
    uint64 set_addr, oldset_addr, size;
    sigset_t set, oldset;

    argint(0, &how);
    argaddr(1, &set_addr);
    argaddr(2, &oldset_addr);
    arguint64(3, &size);
#ifdef __DEBUG_SYS_SIGPROCMASK
    Log("[sys_sigprocmask] how: %d, set_addr: %p, oldset_addr: %p, size %d", how, set_addr, oldset_addr, size);
#endif
    if(size != sizeof(sigset_t)) {
        Warn("sys_rt_sigprocmask: invalid size %d, expected %d", size, sizeof(sigset_t));
        return -1;
    }
    if(set_addr) {
        if(copyin(myproc()->mm.pagetable, (char*) &set, set_addr, sizeof(set)) < 0) {
            return -1;
        }
    }
    ret = do_sigprocmask(how, set_addr ? &set : NULL, oldset_addr ? &oldset : NULL);
    if(!ret && oldset_addr) {
        if(copyout(myproc()->mm.pagetable, oldset_addr, (char*) &oldset, sizeof(oldset)) < 0) {
            return -1;
        }
    }
    return ret;
}

uint64 sys_sigreturn() {
    struct tcb *t = mythread();
    struct rt_sigframe *rtf = (struct rt_sigframe *)t->trapframe->sp;

    if (signal_frame_restore(t, rtf) != 0) {
        /* the sigframe lives at a user-controlled sp: if it does not
         * validate the thread context is untrustworthy -- kill the
         * thread group instead of returning through a garbage or
         * half-restored trapframe (and without clearing the pending
         * mask, which assumes a successful restore) */
        struct proc *p = myproc();
        struct tcb *it;
        printf("sigreturn: pid %d bad sigframe at %p\n", p->pid, rtf);
        list_for_each_entry(it, &p->tg.threads, threads) {
            thread_setkilled(it);
        }
        proc_setkilled(p);
        thread_exit(-1);
    }
    sig_del_set_mask(t->sig_pending.signal, sig_gen_mask(t->sig_processing));

    return t->trapframe->a0; 
}

/**
 * @brief The sigwaitinfo() function selects the pending signal from the set
       specified by set.  Should any of multiple pending signals in the
       range SIGRTMIN to SIGRTMAX be selected, it shall be the lowest
       numbered one.
       The sigtimedwait() function shall be equivalent to sigwaitinfo()
       except that if none of the signals specified by set are pending,
       sigtimedwait() shall wait for the time interval specified in the
       timespec structure referenced by timeout.
 * @property int sigtimedwait(const sigset_t *restrict set,
           siginfo_t *restrict info,
           const struct timespec *restrict timeout);
 * @return Upon successful completion (that is, one of the signals specified
       by set is pending or is generated) sigwaitinfo() and
       sigtimedwait() shall return the selected signal number. Otherwise,
       the function shall return a value of -1 and set errno to indicate
       the error.
 */
uint64 sys_sigtimedwait(void) {
    sigset_t set;
    siginfo_t info;
    uint64 set_addr, info_addr, timeout_addr;
    struct timespec timeout;
    int ret;

    argaddr(0, &set_addr);
    argaddr(1, &info_addr);
    argaddr(2, &timeout_addr);
#ifdef __DEBUG_SYS_SIGTIMEDWAIT
    Log("[sys_sigtimedwait] set_addr: %p, info_addr: %p, timeout_addr: %p", set_addr, info_addr, timeout_addr);
#endif

    if(!set_addr)
        return -EINVAL;
    if(copyin(myproc()->mm.pagetable, (char*) &set, set_addr, sizeof(set)) < 0)
        return -EFAULT;
    if(timeout_addr) {
        if(copyin(myproc()->mm.pagetable, (char*) &timeout, timeout_addr, sizeof(timeout)) < 0)
            return -EFAULT;
    }

    ret = do_sigtimedwait(&set, info_addr ? &info : NULL, timeout_addr ? &timeout : NULL);
    if(ret < 0) {
        return ret;
    }
    if(info_addr) {
        if(copyout(myproc()->mm.pagetable, info_addr, (char*) &info, sizeof(info)) < 0)
            return -EFAULT;
    }
    return ret;
}