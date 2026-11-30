/* pthread regression: CLONE_THREAD threads actually work end to end
 * (glibc needs clone3 to fail with ENOSYS so it falls back to clone,
 * and join needs FUTEX_WAIT_BITSET|flags to be accepted), trapframe
 * slots are REUSED (tidx used to be monotonic and ran off the window
 * on the 5th thread ever created), and the per-process thread limit
 * rejects cleanly with EAGAIN. */
#include <stdio.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

static void *fn(void *arg) { return (void *)((long)arg + 1); }

/* locks the robust mutex and DIES holding it (b31): returning without
 * unlocking leaves the futex word owned by this (dead) thread */
static void *robust_owner_fn(void *arg) {
    pthread_mutex_lock((pthread_mutex_t *)arg);
    return NULL;
}

/* stays alive long enough for all 5 create attempts to run against a
 * full thread table (fn returns instantly and frees its slot, making
 * the limit check racy) */
static void *slow_fn(void *arg) { usleep(400000); return 0; }

int main(void) {
    /* 3 rounds x 3 sequential threads: 9 threads ever created through
     * 4 slots -- exercises slot reuse after thread exit */
    int ok = 1;
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < 3; i++) {
            pthread_t th;
            void *ret;
            if (pthread_create(&th, 0, fn, (void *)(long)i) != 0 ||
                pthread_join(th, &ret) != 0 || (long)ret != i + 1)
                ok = 0;
        }
    }
    CHECK(ok, "pthread create/join x9 (trapframe slots reused)");

    /* concurrent limit: leader + 3 = NTHREADS_PER_PROC; more must be
     * rejected, not corrupt the mmap window */
    pthread_t th[5];
    int n = 0;
    for (int i = 0; i < 5; i++) {
        errno = 0;
        if (pthread_create(&th[i], 0, slow_fn, 0) == 0) n++;
    }
    CHECK(n == 3, "thread limit rejects the 4th concurrent thread");
    for (int i = 0; i < n; i++) pthread_join(th[i], 0);

    /* mmap still intact after all the thread churn (the trapframe
     * window lives just above the mmap area: a tidx overrun lands
     * exactly here) */
    {
        unsigned char *m = mmap(0, 4096, PROT_READ | PROT_WRITE,
                                MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        int ok2 = (m != MAP_FAILED);
        if (ok2) { m[0] = 0x5a; ok2 = (m[0] == 0x5a); munmap(m, 4096); }
        CHECK(ok2, "mmap area intact after thread churn");
    }

    /* robust mutex (b31): an owner thread dies holding the lock -- the
     * kernel's exit walk (futex_exit_robust_list) ORs OWNER_DIED into
     * the futex word and wakes the next locker, which then sees
     * EOWNERDEAD, makes the mutex consistent, and the lock recovers */
    {
        static pthread_mutex_t rm;
        pthread_mutexattr_t a;
        int ok = 1;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
        pthread_mutex_init(&rm, &a);

        pthread_t th;
        pthread_create(&th, NULL, robust_owner_fn, &rm);
        pthread_join(th, NULL);         /* owner exited holding rm */

        int r = pthread_mutex_lock(&rm);
        ok &= (r == EOWNERDEAD);
        CHECK(ok, "robust mutex reports EOWNERDEAD after owner death");
        r = pthread_mutex_consistent(&rm);
        CHECK(r == 0, "pthread_mutex_consistent marks it usable again");
        r = pthread_mutex_unlock(&rm);
        ok &= (r == 0);
        r = pthread_mutex_lock(&rm);     /* must be a normal lock now */
        ok &= (r == 0);
        pthread_mutex_unlock(&rm);
        CHECK(ok, "recovered robust mutex locks/unlocks normally");
        pthread_mutex_destroy(&rm);
        pthread_mutexattr_destroy(&a);
    }

    if (failures == 0) { printf("ALL PTHREAD TESTS PASSED\n"); return 0; }
    printf("%d PTHREAD FAILURES\n", failures);
    return 1;
}
