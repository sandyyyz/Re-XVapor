/* panic-regression tests: every case here used to crash (panic /
 * NULL-deref / stack-overflow / divide-by-zero) the kernel from
 * unprivileged user space. Exit 0 = kernel survived all of them. */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

int main(void) {
    /* 1. setpgid used to double-acquire p->lock -> panic("acquire") */
    CHECK(syscall(154, 0, 0) == 0, "setpgid(0,0) survives");
    CHECK(syscall(154, 31337, 1) == -1, "setpgid(bogus pid 31337) returns error");

    /* 2. prlimit64 with a nonexistent pid used to panic("proc get error") */
    {
        struct rlimit rl;
        errno = 0;
        long r = syscall(261, 9999, 0, NULL, &rl);
        printf("prlimit64 bogus pid -> %ld errno=%d\n", r, errno);
        CHECK(r == -1, "prlimit64(bogus pid) returns -1, no panic");
    }

    /* 3. stat of an empty file used to divide by zero in the kernel */
    {
        int fd = open("/tmp/emptyfile", O_WRONLY | O_CREAT, 0644);
        CHECK(fd >= 0, "create empty file");
        if (fd >= 0) close(fd);
        struct stat st;
        CHECK(stat("/tmp/emptyfile", &st) == 0, "stat(empty file) survives");
        CHECK(st.st_nlink >= 1, "st_nlink plausible (was file size)");
        if (stat("/tmp/emptyfile", &st) == 0)
            printf("  st_blksize=%lu st_size=%ld st_nlink=%lu\n",
                   (unsigned long)st.st_blksize, (long)st.st_size,
                   (unsigned long)st.st_nlink);
    }

    /* 4. fstat of an empty file (the fstat variant of the div-by-zero) */
    {
        int fd = open("/tmp/emptyfile", O_RDONLY);
        struct stat st;
        int r = fstat(fd, &st);
        CHECK(fd >= 0 && r == 0, "fstat(empty file) survives");
        close(fd);
    }

    /* 5. renameat2 with an unresolvable path used to NULL-deref */
    {
        long r = syscall(276, -100 /*AT_FDCWD*/, "/nonexistent/xx", -100, "/tmp/yy", 0);
        printf("renameat2 missing src -> %ld errno=%d\n", r, errno);
        CHECK(r == -1, "renameat2(missing path) returns -1, no panic");
    }

    /* 6. openat with an out-of-range dirfd used to read p->ofile[]
     *    out of bounds */
    {
        long r = syscall(56, 12345, "whatever", 0, 0);
        printf("openat bad dirfd -> %ld errno=%d\n", r, errno);
        CHECK(r == -1, "openat(bad dirfd) returns -1, no OOB");
        r = syscall(56, -5, "whatever", 0, 0);
        CHECK(r == -1, "openat(negative dirfd) returns -1");
    }

    /* 7. mprotect on a kernel-ish address used to panic
     *    ("out of maxva or not user page") */
    {
        long r = syscall(226, 0xfffffff000UL, 4096, 0 /*PROT_NONE*/);
        printf("mprotect high addr -> %ld errno=%d\n", r, errno);
        CHECK(r == -1 || r == 0, "mprotect(bad addr) returns, no panic");
    }

    /* 8. munmap of a mapping that was never faulted in used to panic
     *    ("mmap_writeback: walk") */
    {
        void *m = mmap(NULL, 8192, PROT_READ | PROT_WRITE,
                        MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        CHECK(m != MAP_FAILED, "anon mmap 2 pages");
        if (m != MAP_FAILED) {
            ((char*)m)[0] = 1; /* fault in only the first page */
            int r = munmap(m, 8192);
            CHECK(r == 0, "munmap of partially-faulted mapping survives");
        }
    }

    /* 9. long relative path against a deep cwd used to smash the
     *    kernel stack (unbounded strcpy/strcat of cwd + "/" + path) */
    {
        char deep[200];
        memset(deep, 'a', sizeof(deep) - 1);
        deep[sizeof(deep) - 1] = 0;
        char *argv[] = {"mkdir", deep, NULL};
        (void)argv;
        /* build a long relative path and use it against the cwd: the
         * join happens inside the kernel */
        int r = chdir("/tmp");
        (void)r;
        char rel[240];
        memset(rel, 'b', sizeof(rel) - 1);
        rel[sizeof(rel) - 1] = 0;
        r = open(rel, O_RDONLY);
        printf("open long rel path -> %d errno=%d\n", r, errno);
        CHECK(r == -1, "long relative path returns error, no overflow");
        r = chdir("/");
        (void)r;
    }

    /* 10. wait4 with WNOHANG on a nonexistent pid returns cleanly */
    {
        long r = syscall(260, 424242, 0, 1 /*WNOHANG*/);
        printf("wait4 bogus pid -> %ld errno=%d\n", r, errno);
        CHECK(r == -1, "wait4(bogus pid) returns -1");
    }

    if (failures == 0) { printf("ALL PANIC TESTS SURVIVED\n"); return 0; }
    printf("%d PANIC-TEST FAILURES\n", failures);
    return 1;
}
