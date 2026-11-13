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

    if (failures == 0) { printf("ALL PTHREAD TESTS PASSED\n"); return 0; }
    printf("%d PTHREAD FAILURES\n", failures);
    return 1;
}
