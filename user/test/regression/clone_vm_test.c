/* clone_vm_test: cross-process CLONE_VM truly shares the mm (b18).
 *
 * The kernel used to reject CLONE_VM (without CLONE_VFORK) with
 * -EPERM because sharing needs mm reference counting. Now the child
 * shares the WHOLE mm: pagetable, VMA list, asid -- so a write
 * through the child is immediately visible to the parent (a
 * fork-COPY child's write never is), and the last surviving
 * process tears the shared mm down exactly once.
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
#include <sys/syscall.h>
#include <sys/mman.h>

#define CHECK(cond, msg) do {                                   \
        if (cond) { printf("[PASS] %s\n", msg); }              \
        else      { printf("[FAIL] %s\n", msg); failures++; }  \
    } while (0)

static int failures = 0;

/* the child runs on its own stack (the glibc clone wrapper switches
 * to it); every memory write lands in the SHARED mm */
static int child_fn(void *arg)
{
    volatile int *shared = (volatile int *)arg;
    *shared = 42;                 /* through the shared pagetable */
    _exit(0);
}

static int exec_fn(void *arg)
{
    (void)arg;
    /* a sharer's exec replaces ITS mm with a fresh private one and
     * leaves the survivors' untouched */
    execl("/bin/true", "true", (char *)0);
    _exit(91);                    /* exec failed */
}

/* a brk in the sharer moves the shared mm's break */
static int brk_fn(void *arg)
{
    (void)arg;
    void *r = sbrk(64 * 1024);
    _exit(r == (void *)-1 ? 1 : 0);
}

/* spin writing the page until the parent's mprotect (plus the
 * shootdown) takes the translation away: the write must fault.
 * The loop is INFINITE on purpose: a bounded one can finish before
 * the parent's mprotect and exit 0, turning a stale-TLB bug into a
 * lucky pass -- here the only exit is being killed by SIGSEGV */
static int prot_fn(void *arg)
{
    volatile int *p = (volatile int *)arg;
    for (;;)
        *p = 1;
    _exit(42);      /* not reached: survived means a stale TLB entry */
}

/* vfork state: all of it lives in .data because the vfork child
 * runs on the parent's own user stack -- the parent's stack frames
 * do not survive the child (b29) */
static volatile int vfork_wrote;
static volatile unsigned long vfork_t0, vfork_t1;
static volatile pid_t vfork_pid;
static int vfork_st;

/* uptime is syscall 14 on our (xv6-style low numbers) table -- the
 * regression tests link glibc, which does not wrap it */
static long kuptime(void)
{
    return syscall(14);
}

int main(void)
{
    static int shared;
    char *stk;
    pid_t pid;
    int st;

    /* 1. the share itself: the parent must SEE the child's write */
    shared = 1;
    stk = malloc(64 * 1024);
    pid = clone(child_fn, stk + 64 * 1024, CLONE_VM | SIGCHLD, &shared);
    CHECK(pid > 0, "clone(CLONE_VM) returns a child pid");
    if (pid > 0) {
        CHECK(waitpid(pid, &st, 0) == pid, "CLONE_VM child reaped");
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "CLONE_VM child exits 0");
        CHECK(shared == 42,
              "parent sees the child's write (true mm sharing)");
    }

    /* 2. the parent's mm is still fully alive after the sharer
     * exited: allocate, write, and read through it */
    {
        char *m = malloc(4096);
        CHECK(m != 0, "parent malloc works after sharer exit");
        if (m) {
            memset(m, 0x5a, 4096);
            CHECK(m[2048] == 0x5a, "parent mm read/write intact");
            free(m);
        }
    }

    /* 3. CLONE_VM WITHOUT a stack is refused: the child would run
     * on the very pages of the parent's stack (same pagetable,
     * same saved sp) */
    {
        long r = syscall(__NR_clone, CLONE_VM | SIGCHLD,
                         0, 0, 0, 0);
        CHECK(r == -1 && errno == EINVAL,
              "CLONE_VM without a stack returns EINVAL");
    }

    /* 4. the break (mm->sz, b23) shares too: a brk in the child
     * moves the parent's -- the mm owns it, not the proc */
    {
        long before = (long)sbrk(0);
        CHECK(before >= 0, "sbrk(0) reads the current break");
        pid = clone(brk_fn, stk + 64 * 1024, CLONE_VM | SIGCHLD, NULL);
        CHECK(pid > 0, "clone(CLONE_VM) for the brk child");
        if (pid > 0) {
            waitpid(pid, &st, 0);
            CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
                  "brk child exits 0");
            long after = (long)sbrk(0);
            CHECK(after == before + 64 * 1024,
                  "child's brk moved the parent's break (shared mm->sz)");
            sbrk(-64 * 1024);          /* give it back */
        }
    }

    /* 5. a sharer's exec detaches it from the shared mm */
    stk = malloc(64 * 1024);
    pid = clone(exec_fn, stk + 64 * 1024, CLONE_VM | SIGCHLD, NULL);
    CHECK(pid > 0, "clone(CLONE_VM) for the exec child");
    if (pid > 0) {
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "sharer execs /bin/true and exits 0");
    }
    /* parent still alive and well on its (still-shared-but-)mm */
    CHECK(shared == 42, "parent memory intact after sharer exec");

    /* 6. the shootdown (b24): a sharer spinning on a page the
     * parent mprotects PROT_NONE must lose its cached TLB entry
     * and die of SIGSEGV -- a stale entry kept answering would be
     * use-after-unmap corruption of freed pages */
    {
        char *pg = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                        MAP_ANONYMOUS | MAP_SHARED, -1, 0);
        CHECK(pg != MAP_FAILED, "mmap a scratch page for the shootdown");
        if (pg != MAP_FAILED) {
            stk = malloc(64 * 1024);
            pid = clone(prot_fn, stk + 64 * 1024, CLONE_VM | SIGCHLD, pg);
            CHECK(pid > 0, "clone(CLONE_VM) for the spinning writer");
            if (pid > 0) {
                sleep(1);       /* let the writer get into its loop */
                CHECK(mprotect(pg, 4096, PROT_NONE) == 0,
                      "mprotect the page PROT_NONE under the writer");
                waitpid(pid, &st, 0);
                /* the kernel encodes default-action signal deaths as
                 * a nonzero exit (thread_exit(-1) -> st=-256), like
                 * fault_test's expect_fault: the loop cannot exit on
                 * its own, so ANY exit status means the fault got
                 * it -- a stale TLB entry instead hangs the child
                 * (and this waitpid) until the runner's timeout */
                CHECK(st != 0,
                      "spinning sharer faults on the PROT_NONE page");
            }
            munmap(pg, 4096);
        }
    }

    /* 7. true vfork (b29): CLONE_VM|CLONE_VFORK shares the mm and
     * suspends the parent until the child execs or exits. The
     * child runs on the parent's OWN user stack (no stack
     * argument), so after vfork() returns the parent trusts NO
     * stack state -- everything the parent needs afterwards lives
     * in .data (the child's libc frames trashed the stack) */
    {
        vfork_wrote = 0;
        vfork_t0 = kuptime();
        vfork_pid = vfork();
        if (vfork_pid == 0) {
            /* the child: the parent is suspended; contractually
             * limited to exec/exit (the sleep is only to keep the
             * parent suspended long enough to measure) */
            vfork_wrote = 42;
            sleep(1);
            vfork_wrote = 99;    /* the parent must see THIS, not 42 */
            execl("/bin/true", "true", (char *)0);
            _exit(1);             /* exec failed */
        }
        vfork_t1 = kuptime();
        CHECK(vfork_pid > 0, "vfork() returns a child pid");
        CHECK(vfork_wrote == 99,
              "child's last write visible (shared mm, parent ran after it)");
        /* sleep(1) is 10 ticks in this kernel: the parent must have
         * missed at least that many while suspended -- an unsuspended
         * parent resumes within a tick or two of the clone */
        CHECK(vfork_t1 - vfork_t0 >= 9,
              "parent was suspended while the child ran (sleep 1 = 10 ticks)");
        waitpid((pid_t)vfork_pid, &vfork_st, 0);
        CHECK(WIFEXITED(vfork_st) && WEXITSTATUS(vfork_st) == 0,
              "vfork child exec'ed /bin/true and exited 0");
        /* the parent's mm survived the child's exec untouched */
        CHECK(shared == 42, "parent memory intact after the vfork exec");
    }

    if (failures == 0)
        printf("ALL CLONE_VM TESTS PASSED\n");
    else
        printf("%d CLONE_VM FAILURES\n", failures);
    return failures ? 1 : 0;
}
