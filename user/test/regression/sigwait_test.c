/* sigtimedwait regression tests: immediate hit on any set member
 * (not just the first), timeout -> EAGAIN, block-then-wake by another
 * process, and the {0,0} poll. Exit code 0 = all passed. */
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <errno.h>
#include <string.h>
#include <sys/syscall.h>

static int failures = 0;

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

struct timespec ts300ms = { .tv_sec = 0, .tv_nsec = 300000000 };
struct timespec ts0 = { .tv_sec = 0, .tv_nsec = 0 };

int main(void) {
    /* 1. immediate hit: SIGUSR2 pending (a NON-first member of the
     * set). The old implementation only waited for the first member
     * and timed out or returned -1. */
    {
        sigset_t set, old;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        sigaddset(&set, SIGUSR2);
        sigprocmask(SIG_BLOCK, &set, &old);
        raise(SIGUSR2);
        errno = 0;
        int r = syscall(__NR_rt_sigtimedwait, &set, NULL, NULL, sizeof(sigset_t));
        printf("imm hit ret=%d errno=%d\n", r, errno);
        CHECK(r == SIGUSR2, "sigtimedwait immediate hit on non-first member");
        sigprocmask(SIG_SETMASK, &old, NULL);
    }

    /* 2. timeout: nothing pending, 300ms timeout -> -1/EAGAIN */
    {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        errno = 0;
        int r = syscall(__NR_rt_sigtimedwait, &set, NULL, &ts300ms, sizeof(sigset_t));
        printf("timeout ret=%d errno=%d\n", r, errno);
        CHECK(r == -1 && errno == EAGAIN, "sigtimedwait timeout returns EAGAIN");
    }

    /* 3. block then wake: child sends a set member after a delay;
     * the parent must return the signal number, not the timeout */
    {
        sigset_t set, old;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        sigaddset(&set, SIGUSR2);
        sigprocmask(SIG_BLOCK, &set, &old);

        pid_t pid = fork();
        if (pid == 0) {
            usleep(200 * 1000);
            kill(getppid(), SIGUSR2);
            _exit(0);
        }
        errno = 0;
        int r = syscall(__NR_rt_sigtimedwait, &set, NULL, NULL, sizeof(sigset_t));
        int err = errno;
        int st;
        waitpid(pid, &st, 0);
        printf("block-wake ret=%d errno=%d\n", r, err);
        CHECK(r == SIGUSR2, "sigtimedwait blocked and woken by signal");
        sigprocmask(SIG_SETMASK, &old, NULL);
    }

    /* 4. {0,0} timeout polls once: nothing pending -> EAGAIN quickly */
    {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        errno = 0;
        int r = syscall(__NR_rt_sigtimedwait, &set, NULL, &ts0, sizeof(sigset_t));
        printf("poll ret=%d errno=%d\n", r, errno);
        CHECK(r == -1 && errno == EAGAIN, "sigtimedwait zero timeout polls and returns EAGAIN");
    }

    if (failures == 0) { printf("ALL SIGWAIT TESTS PASSED\n"); return 0; }
    printf("SIGWAIT FAILURES: %d\n", failures);
    return 1;
}
