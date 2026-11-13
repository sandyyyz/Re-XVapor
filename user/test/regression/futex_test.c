/* futex regression tests: value mismatch, timeout wakeup, cross-process
 * wake, and the timed-out-waiter vs waker race that used to panic the
 * kernel. Exit code 0 = all passed. */
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <sys/wait.h>
#include <errno.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

struct timespec ts100ms = { .tv_sec = 0, .tv_nsec = 100000000 };
struct timespec ts300ms = { .tv_sec = 0, .tv_nsec = 300000000 };

int main(void) {
    /* 1. value mismatch: WAIT must fail immediately with EWOULDBLOCK
     * (EWOULDBLOCK == EAGAIN on Linux), not sleep and not fake success */
    {
        unsigned int val = 1;
        long r = syscall(98, &val, 0 /*FUTEX_WAIT*/, 2 /*mismatch*/, NULL, 0, 0);
        printf("mismatch wait ret=%ld errno=%d\n", r, errno);
        CHECK(r == -1 && errno == EAGAIN,
              "futex_wait value mismatch returns EAGAIN immediately");
    }

    /* 2. timeout: WAIT with 100ms timeout must return in ~100ms, not hang */
    {
        unsigned int val = 7;
        long t0 = syscall(113 /*clock_gettime is 113? no: 113=clock_gettime*/, 0, 0);
        (void)t0;
        struct timespec a = {0, 0}, b = {0, 0};
        syscall(113, 0, &a);
        long r = syscall(98, &val, 0, 7, &ts100ms, 0, 0);
        syscall(113, 0, &b);
        long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
        printf("timeout wait ret=%ld elapsed=%ldms\n", r, ms);
        CHECK(ms >= 90 && ms < 1000, "futex_wait timeout wakes up on time");
    }

    /* 3. cross-process wake: child waits (no timeout), parent wakes it */
    {
        static unsigned int val = 42;
        val = 42;
        pid_t pid = fork();
        if (pid == 0) {
            /* child: wait on the futex */
            long r = syscall(98, &val, 0, 42, NULL, 0, 0);
            _exit(r == 0 ? 0 : 1);
        }
        usleep(200000); /* let the child actually sleep */
        long w = syscall(98, &val, 1 /*FUTEX_WAKE*/, 1, NULL, 0, 0);
        int st = 0;
        waitpid(pid, &st, 0);
        printf("cross wake nwoken=%ld status=%d\n", w, st);
        CHECK(w == 1 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "futex cross-process wake");
    }

    /* 4. timed-out waiter vs waker race: two waiters, one with a short
     * timeout; parent wakes 2. This used to panic
     * ("futex wakeup : this thread is not sleeping"). */
    {
        static unsigned int val = 99;
        val = 99;
        pid_t p1 = fork();
        if (p1 == 0) {
            syscall(98, &val, 0, 99, &ts100ms, 0, 0); /* times out */
            _exit(0);
        }
        pid_t p2 = fork();
        if (p2 == 0) {
            syscall(98, &val, 0, 99, NULL, 0, 0); /* waits for wake */
            _exit(0);
        }
        usleep(150000); /* first child has (probably) timed out */
        syscall(98, &val, 1, 2, NULL, 0, 0); /* wake up to 2 */
        int s1, s2;
        waitpid(p1, &s1, 0);
        waitpid(p2, &s2, 0);
        printf("race waiters done: %d %d\n", WEXITSTATUS(s1), WEXITSTATUS(s2));
        CHECK(WIFEXITED(s1) && WIFEXITED(s2), "timed-out waiter + waker race does not panic");
    }

    /* 5. wake with no waiters returns 0 */
    {
        unsigned int val = 5;
        long w = syscall(98, &val, 1, 1, NULL, 0, 0);
        CHECK(w == 0, "futex_wake with no waiters returns 0");
    }

    if (failures == 0) {
        printf("ALL FUTEX TESTS PASSED\n");
        return 0;
    }
    printf("%d FUTEX FAILURES\n", failures);
    return 1;
}
