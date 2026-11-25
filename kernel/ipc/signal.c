#include "types.h"
/* SIGRETURN (the signal trampoline's user VA) is part of the
 * riscv TRAMPOLINE model pending its arch abstraction (b10-6) */
#include "memlayout.h"
#include "defs.h"
#include "../include/signal.h"
#include "proc.h"
#include "thread.h"
#include "debug.h"
#include "arch.h"
#include "trap.h"
#include "errno.h"
#include "vm.h"

static void signal_default(struct tcb *t, int sig_no);
static int do_handle_signal(struct tcb *t, int sig_no, struct sigaction *sig_act);
static int setup_rt_frame(struct sigaction *sig, sig_t signo, sigset_t *set, struct trapframe *tf);
static void *get_sigframe(struct sigaction *sig, struct trapframe *tf, size_t framesize);

int do_sigaction(int signum, __nullable struct sigaction *act, __nullable struct sigaction *oldact) {
    struct tcb *t = mythread();
    struct sigaction *sa;

    if(!valid_signal(signum))
        return -1;
    acquire(&t->sigs->siglock);
    sa = &sig_action(t, signum);
    if(oldact) {
        *oldact = *sa;
    }
    if (act) {
        // should never block or ignore SIGKILL and SIGSTOP when handle the sigaction
        sig_del_set_mask(act->sa_mask, sig_gen_mask(SIGKILL) | sig_gen_mask(SIGSTOP));
        *sa = *act;
    }
    release(&t->sigs->siglock);
    return 0;
}

int do_sigprocmask(int how, __nullable const sigset_t *set, __nullable sigset_t *oldset) {
    struct tcb *t = mythread();
    sigset_t oldmask;

    acquire(&t->sigs->siglock);
    if (set) {
        switch (how) {
            case SIG_BLOCK:
                t->blocked.sig |= set->sig;
                break;
            case SIG_UNBLOCK:
                t->blocked.sig &= ~set->sig;
                break;
            case SIG_SETMASK:
                t->blocked.sig = set->sig;
                break;
            default:
                release(&t->sigs->siglock);
                Warn("do_sigprocmask: invalid how value: %d", how);
                return -1; // Invalid how value
        }
    }
    /*
     If set is NULL, then the signal mask is unchanged (i.e., how is
       ignored), but the current value of the signal mask is nevertheless
       returned in oldset (if it is not NULL). 
     */
    if (oldset) {
        oldmask = t->blocked;
        *oldset = oldmask;
    }
    sig_del_set_mask(t->blocked, sig_gen_mask(SIGKILL) | sig_gen_mask(SIGSTOP));
    release(&t->sigs->siglock);
    return 0;
}


/**
 * @brief default action for a signal when no specific handler is set
 * 
 * @param t given thread 
 * @param sig_no signal number
 */
static void signal_default(struct tcb *t, int sig_no) {
    switch (sig_no) {
        case SIGKILL:
            // Terminate the thread
            thread_setkilled(t);
            break;
        case SIGCHLD:
            // Default action for SIGCHLD is to ignore it
            // wait_one(0); // Wait for the child process to exit
            break;
        case SIGSEGV:
        case SIGILL:
        case SIGFPE:
        case SIGBUS:
        case SIGTRAP:
        case SIGHUP:
        case SIGINT:
        case SIGQUIT:
        case SIGABRT:
        case SIGUSR1:
        case SIGUSR2:
        case SIGPIPE:
        case SIGALRM:
        case SIGVTALRM:
        case SIGPROF:
        case SIGTERM:
            /* terminate (default action): raw flag stores only -- we
             * run with the sig_pending lock held, and taking
             * t->lock/p->lock here would invert the t->lock ->
             * siglock order used by thread_kill(). The trap-return
             * path (thread_killed check in usertrap) performs the
             * group exit. */
            t->killed = 1;
            t->p->killed = 1;
            break;
        default:
            // For other signals, we can just ignore them or log a warning
            Warn("Default action for signal %d not implemented", sig_no);
            break;
    }
}


/**
 * @brief handle one or more pending signal (specially delete signal ignored from list) for the given thread
 * 
 * @param t thread
 * @param sig signal number to handle, if == 0, not specified
 * @param retinfo if not NULL, will be filled with the siginfo of the handled signal
 * @return 0 if success, -1 if error
 */
/* is a pending, unblocked, non-ignored signal waiting for delivery?
 * ppoll(2) uses this to return -EINTR instead of sleeping through a
 * signal: signals are otherwise only delivered on the return to user
 * mode, and signallers cannot wake arbitrary kernel sleepers */
int signal_intr_pending(struct tcb *t)
{
    struct sigqueue *q;
    int ret = 0;

    if (t->pending_cnt == 0)
        return 0;
    acquire(&t->sig_pending.siglock);
    list_for_each_entry(q, &t->sig_pending.list, list) {
        sig_t s = q->info.si_signo;
        if (sig_is_member(t->blocked, s))
            continue; /* blocked: stays pending, no EINTR */
        if (sig_action(t, s).sa_handler == SIG_IGN)
            continue; /* ignored: dropped at delivery, no EINTR */
        if (sig_action(t, s).sa_handler == SIG_DFL &&
            (s == SIGCHLD || s == SIGURG || s == SIGWINCH))
            continue; /* default action is to ignore: no EINTR (a
                       * dying child's SIGCHLD must not abort
                       * blocked reads and recvfroms) */
        ret = 1;
        break;
    }
    release(&t->sig_pending.siglock);
    return ret;
}

int signal_handle(struct tcb *t, int sig, __nullable siginfo_t *retinfo) {
    struct sigqueue *sig_cur = NULL;
    struct sigqueue *sig_tmp = NULL;
    struct sigaction sig_act;
    int sig_no;

    if(t->pending_cnt == 0) {
        return 0; // No pending signals
    }
    acquire(&t->sig_pending.siglock);
    list_for_each_entry_safe(sig_cur, sig_tmp, &t->sig_pending.list, list) {
        sig_no = sig_cur->info.si_signo;
        if (sig > 0 && sig_no != sig) {
            // If a specific signal is requested, skip others
            continue;
        }
        if (!valid_signal(sig_no)) {
            Warn("Invalid signal number: %d", sig_no);
            panic("Invalid signal number in signal_handle");
        }
        if (retinfo) {
            *retinfo = sig_cur->info; // Fill the retinfo with the siginfo
        }
        sig_act = sig_action(t, sig_no);
        if (sig_act.sa_handler == SIG_IGN) {
            /* Explicitly ignored signal: drop the pending entry (it
             * used to stay queued forever, leaking the node and making
             * every later signal_send of the same number fail with
             * "already exists") */
            t->pending_cnt--;
            list_del_reinit(&sig_cur->list);
            sig_del_set(t->sig_pending.signal, sig_no);
            kfree(sig_cur);
            continue;
        } else if (sig_is_member(t->blocked, sig_no)) {
            /* BLOCKED is not IGNORED: a blocked signal must stay
             * pending until it is unblocked (or consumed by
             * sigtimedwait). The old sig_ignored() check treated
             * blocked as ignored and silently dropped these signals
             * on every user-return scan, so raise() on a blocked
             * signal vanished before sigtimedwait could see it. */
            continue;
        } else if (sig_act.sa_handler == SIG_DFL) {
            // Default action
            signal_default(t, sig_no);
            t->pending_cnt--;
            list_del_reinit(&sig_cur->list);
            kfree(sig_cur); // Free the signal queue
        } else {
            // Custom handler
            if(do_handle_signal(t, sig_no, &sig_act) != 0) {
                Warn("Failed to handle signal %d for thread %d", sig_no, t->tid);
                release(&t->sig_pending.siglock);
                return -1; // Error handling the signal
            }
            // After handling, we can remove the signal from the pending list
            t->pending_cnt--;
            t->sig_processing = sig_no; // Set the signal being processed
            list_del_reinit(&sig_cur->list);
            kfree(sig_cur); // Free the signal queue
            break;
        }
    }
    release(&t->sig_pending.siglock);
    return 0; // Successfully handled signals
}

static int do_handle_signal(struct tcb *t, int sig_no, struct sigaction *sig_act) {
    sigset_t *oldset = &t->blocked;
 
    return setup_rt_frame(sig_act, sig_no, oldset, t->trapframe);
}

/**
 * @brief setup the signal frame for the given signal action
 * 
 * @param sig signal action
 * @param signo signal number
 * @param set signal mask to be applied
 * @param tf trapframe to be used
 * @return 0 if success, -1 if error
 */
static int setup_rt_frame(struct sigaction *sig, sig_t signo, sigset_t *set, struct trapframe *tf) {
    struct rt_sigframe *frame;
    frame = get_sigframe(sig, tf, sizeof(*frame));
    if (signal_frame_setup(set, tf, frame, signo) < 0) {
        return -1;
    }

    tf->ra = (uint64)SIGRETURN; // trampoline to call sigreturn syscall
    tf->sp = (uint64)frame;
    if (sig->sa_flags & SA_SIGINFO) {
        tf->epc = (uint64)sig->sa_sigaction;
        tf->a0 = (uint64)signo; /* a0: signal number */
        tf->a1 = (uint64)&frame->info;  // tf->a1  = (uint64)(&frame->info); 
        tf->a2 = (uint64)&frame->uc;  // tf->a2 = (uint64)(&frame->uc);  // TODO or uc_riscv?
    } else {
        tf->epc = (uint64)sig->sa_handler;
        tf->a0 = (uint64)signo;
        tf->a1 = 0;
        tf->a2 = 0;
    }

    return 0;
}


/**
 * @brief Get position of the signal frame in the stack.
 * 
 * @param sig signal action
 * @param tf thread's trapframe
 * @param framesize signal frame size
 * @details put the signal frame on the top of the stack right now , size == framesize
 * @return void* pointer to the signal frame in the stack, or a bogus address if it would overflow the alternate signal stack
 */
static void *get_sigframe(struct sigaction *sig, struct trapframe *tf, size_t framesize) {
    uint64 sp;
    /* Default to using normal stack */
    sp = tf->sp;
    /*
     * If we are on the alternate signal stack and would overflow it, don't.
     * Return an always-bogus address instead so we will die with SIGSEGV.
     */
    // if (on_sig_stack(sp) && !likely(on_sig_stack(sp - framesize)))
    // 	return (void __user __force *)(-1UL);

    /* This is the X/Open sanctioned signal stack switching. */
    // sp = sigsp(sp, ksig) - framesize;
    sp -= framesize;

    /* Align the stack frame. */
    sp &= ~0xfUL;

    return (void *)sp;
}

/**
 * @brief setup the signal frame on stack, first setup myproc's ucontext, then setup the ucontext_riscv
 * 
 * @param set signal set to be applied
 * @param tf trapframe to be used
 * @param rtf signal frame to be used
 * @param signo sigal number
 * @details just set the uc_riscv to zero right now, we can extend it later. we have saved the trapframe on the stack in this function
 * @return return 0 if success, -1 if error.
 */
int signal_frame_setup(sigset_t *set, struct trapframe *tf, struct rt_sigframe *rtf, sig_t signo) {
    struct ucontext uc;
    struct proc *p = myproc();

    uc.uc_sigmask = *set;
    uc.uc_mcontext.tf = *tf; // save the trapframe to ucontext
    uc.sigprocessing = signo;
    if (copyout(p->mm.pagetable, (uint64)&rtf->uc, (char *)&uc, sizeof(struct ucontext)))
        return -1;

    ucontext_t uc_riscv;
    memset((void *)&uc_riscv, 0, sizeof(uc_riscv));
    if (copyout(p->mm.pagetable, (uint64)&rtf->uc_riscv, (char *)&uc_riscv, sizeof(ucontext_t))) {
        return -1;
    }
    return 0;
}

/**
 * @brief restore thread's trapframe and signal mask from the signal frame
 * 
 * @param t thread
 * @param rtf rt_sigframe pointer
 * @return 0 if success, -1 if error
 */
int signal_frame_restore(struct tcb *t, struct rt_sigframe *rtf) {
    struct ucontext uc;
    struct proc *p  = myproc();
    if (copyin(p->mm.pagetable, (char *)&uc, (uint64)&rtf->uc, sizeof(struct ucontext)) != 0)
        return -1;
    t->blocked = uc.uc_sigmask;
    *(t->trapframe) = uc.uc_mcontext.tf;
    t->sig_processing = uc.sigprocessing;

    ucontext_t uc_riscv;
    if (copyin(p->mm.pagetable, (char *)&uc_riscv, (uint64)&rtf->uc_riscv, sizeof(ucontext_t)) != 0)
        return -1;
    uint64 MC_PC = uc_riscv.uc_mcontext.__gregs[0];// for libc-test (pthread_cancel)
    if(MC_PC) {
        t->trapframe->epc = MC_PC; 
    }
    return 0;
}

void sigpending_init(struct sigpending *sig) {
    sig_empty_set(&sig->signal);
    initlock(&sig->siglock, "siglock");
    INIT_LIST_HEAD(&sig->list);
}

/**
 * @brief delete all pending signals in the given pending signal queue
 * 
 * @param pending pending signal queue
 * @return 0 if success, -1 if error
 */
int signal_queue_flush(struct sigpending *pending) {
    ASSERT(pending != NULL);
    struct sigqueue *sig_cur;
    struct sigqueue *sig_tmp;
    sig_empty_set(&pending->signal);
    list_for_each_entry_safe(sig_cur, sig_tmp, &pending->list, list) {
        list_del_reinit(&sig_cur->list);
        kfree(sig_cur);
    }
    return 0;
}

/**
 * @brief send a signal to the given thread
 * 
 * @param info siginfo_t pointer containing signal information
 * @param t thread to which the signal is sent
 * @attention call with the thread's lock held
 * @return return 0 if success, -1 if error
 */
int signal_send(siginfo_t *info, struct tcb *t) {
    ASSERT(t != NULL);
    ASSERT(info != NULL);

    // signo
    sig_t sig = info->si_signo;

    if(!valid_signal(sig)) {
        Warn("signal_send : invalid signal %d", sig);
        return -1;
    }
    /* fast path: only SIGKILL kills unconditionally; SIGTERM kills
     * only when no custom handler was installed (the old code killed on
     * SIGTERM/SIGSTOP unconditionally, making user SIGTERM handlers
     * and stop semantics impossible) */
    if (sig == SIGKILL) {
        t->killed = 1;
    } else if (sig == SIGTERM && sig_action(t, sig).sa_handler == SIG_DFL) {
        t->killed = 1;
    }

    struct sigqueue *q;
    if ((q = (struct sigqueue *)kmalloc(sizeof(struct sigqueue))) == NULL) {
        Warn("signal_send : no space in heap\n");
        return -1;
    }

    q->info = *info;
    INIT_LIST_HEAD(&q->list);
    acquire(&t->sig_pending.siglock);
    /* the duplicate check and the enqueue must happen under the same
     * lock acquisition, otherwise two senders race past the check and
     * both enqueue the same signal */
    if (sig_existed(t, sig)) {
        release(&t->sig_pending.siglock);
        kfree(q);
        return -1;
    }
    list_add_tail(&q->list, &t->sig_pending.list);
    sig_add_set(t->sig_pending.signal, sig);
    t->pending_cnt++;
    release(&t->sig_pending.siglock);

    return 0;
}

/**
 * @brief initialize signal info 
 * 
 * @param sig signo
 * @param info pointer to siginfo
 * @param opt 0 means SI_USER, 1 for SI_KERNEL
 */
void signal_info_init(sig_t sig, siginfo_t *info, int opt) {
    // USER
    if (opt == 0) {
        info->si_signo = sig;
        info->si_code = SI_USER;
        // KERNEL
    } else if (opt == 1) {
        info->si_signo = sig;
        info->si_code = SI_KERNEL;
    } else {
        panic("signal info : error\n");
    }
}

/**
 * @brief do sigtimedwait common function
 * 
 * @param set set of signals to wait for
 * @param info if not NULL, will be filled with the siginfo of the handled signal
 * @param timeout sleeping timeout, if NULL, will wait indefinitely
 * @return return the signal number if success, -1 if error or timeout
 */
/* POSIX sigtimedwait: wait for ANY member of `set` to become pending.
 * Returns the consumed signal number; -EAGAIN on timeout, -EINVAL on
 * a bad set/timeout, -EFAULT handled by the syscall wrapper. A NULL
 * timeout means wait indefinitely. The old implementation only ever
 * waited for the FIRST member of the set and spun on a hand-rolled
 * t->timeout flag that thread_sleep resets, so it effectively slept
 * once and returned -1. */
int do_sigtimedwait(__kernel_space sigset_t *set,  __nullable __kernel_space siginfo_t *info, __nullable __kernel_space struct timespec *timeout) {

    struct tcb *t = mythread();
    siginfo_t siginfo;

    if (!set || sig_test_empty((*set)))
        return -EINVAL;

    bool timed = false;
    uint64_t deadline = 0;
    if (timeout) {
        if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
            timeout->tv_nsec >= 1000000000)
            return -EINVAL;
        timed = true;
        /* get_timeout_ticks rounds up, so {0,0} polls once */
        deadline = get_timeout_ticks(timeout);
    }

    /* Loop protocol: we hold sig_pending.siglock at the top of every
     * iteration. thread_sleep() drops it while sleeping and
     * REACQUIRES it before returning, so the loop must NOT acquire it
     * again (that double-acquire panicked). The hit/timeout paths
     * release it before returning. */
    acquire(&t->sig_pending.siglock);
    for (;;) {
        /* Dequeue the FIRST pending signal that is a member of set.
         * sigtimedwait CONSUMES the signal: it must not run a
         * handler or the default action, and it must succeed for
         * blocked signals -- that is its whole purpose. The old code
         * called signal_handle(), which drops blocked signals as
         * "ignored" and leaves retinfo unfilled (garbage return). */
        struct sigqueue *q, *qtmp;
        sig_t hit = 0;
        list_for_each_entry_safe(q, qtmp, &t->sig_pending.list, list) {
            sig_t cand = q->info.si_signo;
            if (sig_is_member((*set), cand)) {
                siginfo = q->info;
                hit = cand;
                list_del_reinit(&q->list);
                kfree(q);
                t->pending_cnt--;
                sig_del_set_mask(t->sig_pending.signal, sig_gen_mask(cand));
                break;
            }
        }
        if (hit) {
            release(&t->sig_pending.siglock);
            if (info)
                *info = siginfo;
            return hit;
        }

        if (timed && (uint64_t)get_ticksnow() >= deadline) {
            release(&t->sig_pending.siglock);
            return -EAGAIN; /* timeout expired */
        }

        /* Sleep in one-tick slices and re-check the pending set
         * after each slice. Signallers cannot wake us directly:
         * callers like thread_kill() hold the target's t->lock
         * while sending, so a wakeup from inside signal_send() would
         * re-acquire it and panic. One-tick polling at 10Hz is
         * cheap and keeps the wait correct for both timed and
         * infinite waits. */
        struct timespec one_tick = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};
        thread_sleep(&t->sig_pending, &t->sig_pending.siglock, &one_tick);
        /* woken (or timed out): loop and re-check the pending set
         * (siglock is held again on return from thread_sleep) */
    }
}

