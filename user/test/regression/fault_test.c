/* fault & hardening regression: user faults must kill the offending
 * process (not the kernel), syscall edge cases must fail cleanly. */
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/syscall.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

/* a faulting child must die (nonzero/abnormal status) and must not
 * take the kernel with it (the parent is still here to observe) */
static int expect_fault(const char *name, int (*fn)(void)) {
    pid_t pid = fork();
    if (pid == 0)
        _exit(fn()); /* fn must not return; returns 0 if it does */
    int st = 0;
    waitpid(pid, &st, 0);
    if (st == 0) { printf("[FAIL] %s: child survived\n", name); return 0; }
    printf("[PASS] %s (st=%d)\n", name, st);
    return 1;
}

static int f_null_read(void)  { volatile int *p = 0; return *p; }
static int f_null_write(void) { volatile int *p = 0; *p = 1; return 0; }
static int f_wild(void)       { volatile int *p = (int *)0xdead0000UL; return *p; }

static int f_ro_write(void) {
    char *m = mmap(NULL, 4096, PROT_READ, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (m == MAP_FAILED) return 0;
    m[0] = 1; /* write to read-only mapping */
    return 0;
}

static int f_prot_none(void) {
    char *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (m == MAP_FAILED) return 0;
    m[0] = 1;
    if (mprotect(m, 4096, PROT_NONE) != 0) return 0;
    return m[0]; /* access PROT_NONE page */
}

static int f_heap_prot_none(void) {
    /* PROT_NONE on non-VMA (heap) memory used to write a reserved
     * PTE encoding that panicked uvmunmap at exit */
    char *m = sbrk(4096);
    if (m == (void *)-1) return 0;
    if (mprotect(m, 4096, PROT_NONE) != 0) return 0;
    return m[0];
}

int main(void) {
    /* 1. user faults kill the process, not the kernel */
    {
        int n = 0;
        n += expect_fault("NULL deref read kills process", f_null_read);
        n += expect_fault("NULL deref write kills process", f_null_write);
        n += expect_fault("wild pointer access kills process", f_wild);
        n += expect_fault("write to read-only mmap kills process", f_ro_write);
        n += expect_fault("access to PROT_NONE mmap kills process", f_prot_none);
        n += expect_fault("access to PROT_NONE heap kills process", f_heap_prot_none);
        CHECK(n == 6, "all fault cases survived by kernel");
    }

    /* 2. PROT_NONE heap page then exit: uvmunmap must not panic */
    {
        pid_t pid = fork();
        if (pid == 0) {
            char *m = sbrk(4096);
            mprotect(m, 4096, PROT_NONE);
            _exit(0); /* exits with a cleared heap PTE below brk */
        }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "exit after mprotect(PROT_NONE) is clean");
    }

    /* 3. wait4(0,...) (process group) returns EINVAL, not a panic */
    {
        errno = 0;
        long r = syscall(SYS_wait4, 0, 0, 0, 0);
        CHECK(r == -1 && errno == EINVAL, "wait4(0) returns EINVAL");
    }

    /* 4. mkdirat actually creates a directory: SYS_mkdirat used to
     * collide with SYS_sync (both 34) and silently ran sync instead */
    {
        const char *d = "/tmp/mkdirat_probe";
        unlink(d);
        errno = 0;
        long r = syscall(SYS_mkdirat, AT_FDCWD, d, 0755);
        struct stat sb;
        CHECK(r == 0 && stat(d, &sb) == 0 && S_ISDIR(sb.st_mode),
              "mkdirat creates a real directory");
        rmdir(d);
    }

    /* 5. getrandom with a bad user pointer fails cleanly and does
     * not leak the kernel buffer (repeat 200x, heap must survive) */
    {
        int ok = 1;
        for (int i = 0; i < 200; i++) {
            if (syscall(SYS_getrandom, 1, 32, 0) != -1) ok = 0;
        }
        unsigned char good[32];
        CHECK(ok && syscall(SYS_getrandom, good, 32, 0) == 32,
              "getrandom bad pointer x200 leaks nothing");
    }

    if (failures == 0) { printf("ALL FAULT TESTS PASSED\n"); return 0; }
    printf("%d FAULT FAILURES\n", failures);
    return 1;
}
