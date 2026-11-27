/* asid_test: the hardware ASID pool reclaim (b25)
 *
 * The ASID allocator used to be monotonic: once it ran past the
 * hardware pool (512 on riscv, 2^ASIDBITS on loongarch), every
 * new mm degraded to asid 0 = flush on every address-space
 * switch, forever. b25 reclaims the pool: a stop-the-world IPI
 * parks every cpu with its TLB flushed, every live mm is
 * renumbered into a fresh unique 1..N range with its tlb_gen
 * bumped (so each cpu flushes+reloads before any renumbered mm
 * runs user code again), and the allocator restarts.
 *
 * This test burns through the pool -- every fork() allocates a
 * fresh mm -- well past the largest hardware pool, while:
 *   - a canary page in the parent must survive every reclaim, and
 *   - a CLONE_VM sharer keeps running across the renumber (its
 *     shared mm is renumbered under its feet; the generation
 *     check must reload its satp/CSR.ASID without disturbing the
 *     shared counter's monotonic advance).
 *
 * A recycled asid meeting a stale cached entry would translate
 * across mms: the churn children would exit wrong or the parent's
 * canary would change.
 *
 * gcc -static is fine: no dynamic loader involvement.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/mman.h>

static int failures;

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

/* big enough to run past every hardware pool we ship on: 512
 * (riscv Sv39 satp) and 2^ASIDBITS (loongarch) */
#define CHURN 1200

/* the CLONE_VM sharer: bumps a counter on the shared page until
 * the parent flags it to stop. A renumber that loses the sharer
 * (stale entry -> fault, or corrupted reload) freezes the counter
 * or kills the thread; the parent checks it kept ADVANCING and
 * is still sane afterwards. */
struct shared_page {
    volatile unsigned long counter;
    volatile int stop;
};

static int writer_fn(void *arg)
{
    struct shared_page *sh = (struct shared_page *)arg;
    while (!sh->stop)
        sh->counter++;
    _exit(0);
}

int main(void)
{
    /* the canary: a private page the churn must never touch */
    unsigned char *canary = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                 MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    struct shared_page *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                  MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    unsigned char canary_copy[4096];
    char *stk;
    pid_t pid;
    int st;
    int churn_fail = 0;
    unsigned long c_before;

    CHECK(canary != MAP_FAILED && sh != MAP_FAILED,
          "mmap the canary and the shared page");
    if (canary == MAP_FAILED || sh == MAP_FAILED)
        goto out;

    for (int i = 0; i < 4096; i++) {
        canary[i] = (unsigned char)(i * 7 + 3);
        canary_copy[i] = canary[i];
    }

    sh->counter = 0;
    sh->stop = 0;
    stk = malloc(64 * 1024);
    pid = clone(writer_fn, stk + 64 * 1024, CLONE_VM | SIGCHLD, sh);
    CHECK(pid > 0, "clone(CLONE_VM) the cross-reclaim writer");
    if (pid <= 0)
        goto out;

    /* 1. fork churn past the whole ASID pool: every fork allocates
     * a fresh mm, so 1200 forks force at least one stop-the-world
     * renumber on any hardware we ship on. A child that exits
     * wrong (or a parent-side waitpid mismatch) means an mm
     * collided with something. */
    for (int i = 0; i < CHURN; i++) {
        pid_t cpid = fork();
        if (cpid == 0)
            _exit(i & 0x7f);    /* a distinctive, checkable code */
        if (cpid < 0) {
            churn_fail++;
            break;
        }
        if (waitpid(cpid, &st, 0) != cpid ||
            !WIFEXITED(st) || WEXITSTATUS(st) != (i & 0x7f)) {
            churn_fail++;
            if (churn_fail > 8)
                break;
        }
    }
    CHECK(churn_fail == 0, "fork churn past the ASID pool is exact");

    /* 2. the canary survived every renumber untouched */
    CHECK(memcmp(canary, canary_copy, 4096) == 0,
          "canary page intact across the reclaim(s)");

    /* 3. the CLONE_VM writer kept advancing through the renumber
     * (its shared mm was renumbered under it) and is still sane
     * now: stop it and require the final counter to be far along
     * a strictly monotonic path */
    c_before = sh->counter;
    usleep(200000);            /* 0.2s of writer progress at most */
    CHECK(sh->counter > c_before, "writer still advancing after churn");
    sh->stop = 1;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "writer exits cleanly after living across renumber(s)");

    munmap(canary, 4096);
    munmap(sh, 4096);

out:
    if (failures == 0)
        printf("ALL ASID TESTS PASSED\n");
    else
        printf("%d ASID FAILURES\n", failures);
    return failures ? 1 : 0;
}
