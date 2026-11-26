/* FP-context regression: floating point state must survive context
 * switches and fork. The kernel never emits FP instructions, so the
 * hart FP registers hold the interrupted user thread's state while in
 * the kernel; swtch() must save/restore f0-f31+fcsr (struct context)
 * or two user threads timesharing a hart clobber each other's FP
 * state, and a fork child must inherit the caller's live FP registers.
 *
 * The guard lives in a GLOBAL REGISTER VARIABLE (f9 = fs1,
 * callee-saved): the compiler reserves it for the whole compilation
 * unit, so it can never spill it to the stack (which would make the
 * test vacuous) and glibc preserves it per the psABI. Built -static
 * with -lpthread. */
#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>
#include <pthread.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

#if defined(__riscv)
/* riscv psABI: f8-f9 is the first callee-saved FP pair (fs1 == f9) */
register double fp_guard asm("f9");
#define READ_GUARD(var) asm volatile("fmv.d %0, fs1" : "=f"(var))
#elif defined(__loongarch__)
/* LoongArch psABI: $f24-$f31 are the callee-saved FP registers */
register double fp_guard asm("$f25");
#define READ_GUARD(var) asm volatile("fmov.d %0, $f25" : "=f"(var))
#endif

#define SENT_A 1.23456789
#define SENT_B 9.87654321
/* the timer ticks at 10Hz: a sleep must be >= 1 tick (100ms) to
 * actually block and force a context switch */
#define SLEEP_US 120000
#define ROUNDS 8

static void *fp_worker(void *arg) {
    /* mine is re-read from memory each iteration: the other thread's
     * switch clobbers BOTH fs0 and fs1 with its own (self-consistent)
     * values, which a register-resident mine would not detect */
    volatile double *mine = arg;
    long bad = 0;
    for (int i = 0; i < ROUNDS; i++) {
        fp_guard = *mine;
        usleep(SLEEP_US);
        if (fp_guard != *mine)
            bad++;
    }
    return (void *)(bad ? 0L : 1L);
}

int main(void) {
    double sa = SENT_A, sb = SENT_B;

    /* 1. sanity: one thread's guard survives its own context switches */
    CHECK((long)fp_worker(&sa) == 1, "single-thread FP survives context switches");

    /* 2. the real test: two workers with different guards timesharing
     *    the hart(s); a lost FP context makes each see the other's
     *    guard value after a switch */
    {
        pthread_t a, b;
        void *ra = 0, *rb = 0;
        int ok = pthread_create(&a, 0, fp_worker, &sa) == 0 &&
                 pthread_create(&b, 0, fp_worker, &sb) == 0;
        if (ok) {
            pthread_join(a, &ra);
            pthread_join(b, &rb);
        }
        CHECK(ok && (long)ra == 1 && (long)rb == 1,
              "concurrent threads keep isolated FP state");
    }

    /* 3. fork: the child must inherit the caller's live callee-saved
     *    FP registers. The child sleeps a full tick first: the parent
     *    (and anything else) has certainly run and clobbered the
     *    hart register by then, so only the kernel-side capture
     *    (fpu_save into the child's swtch context) can deliver
     *    SENT_A to the child. The register is read through inline
     *    asm: a plain comparison against fp_guard is constant-folded
     *    by the compiler (it can prove the psABI requires fork() to
     *    preserve fs1, so the value must still be SENT_B in the
     *    child). The parent's clobber must stay in the parent branch
     *    only: an unconditional store would run in the child too
     *    (fork returns 0 there) and destroy the inherited value. */
    {
        pid_t pid;
        int status = -1;
        double got = 0.0;
        fp_guard = SENT_A;
        pid = fork();
        if (pid == 0) {
            usleep(SLEEP_US);
            READ_GUARD(got);
            _exit(got == SENT_A ? 42 : 1);
        }
        fp_guard = SENT_B; /* parent-only clobber of the live register */
        CHECK(wait(&status) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 42,
              "fork child inherits callee-saved FP (f9)");
        CHECK(fp_guard == SENT_B, "parent FP survives the fork round-trip");
    }

    if (failures == 0) {
        printf("ALL FP CONCURRENCY TESTS PASSED\n");
        return 0;
    }
    printf("FP CONCURRENCY TESTS FAILED: %d\n", failures);
    return 1;
}
