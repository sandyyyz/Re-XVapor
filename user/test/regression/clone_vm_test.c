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

    if (failures == 0)
        printf("ALL CLONE_VM TESTS PASSED\n");
    else
        printf("%d CLONE_VM FAILURES\n", failures);
    return failures ? 1 : 0;
}
