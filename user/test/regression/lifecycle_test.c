/* lifecycle regression tests: fork after anonymous mmap (used to NULL-
 * deref the kernel), repeated exec (used to leak one file-table slot
 * per exec until the system ran out), fork+exit loops (freeproc used to
 * decrement the PARENT's thread count on failure), waitpid semantics. */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <string.h>
#include <errno.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

int main(void) {
    /* 1. fork after anonymous mmap: the child inherits the VMA list;
     * proc_copy_vma used to deref vma->file == NULL and panic. */
    {
        unsigned char *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        CHECK(p != MAP_FAILED, "anonymous mmap works");
        if (p == MAP_FAILED) goto next1;
        p[0] = 0xab; p[4095] = 0xcd;
        pid_t pid = fork();
        if (pid == 0) {
            /* touch the inherited (COW) mapping in the child */
            p[100] = 42;
            _exit(p[0] == 0xab && p[4095] == 0xcd ? 0 : 1);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "fork after anon mmap: child sees inherited pages");
        CHECK(p[0] == 0xab && p[100] == 0, "parent mapping intact after fork");
        munmap(p, 4096);
    }
next1:

    /* 2. repeated fork + exec: each exec leaked an ftable slot; the
     * shell in this kernel runs every command through clone+execve,
     * and a busybox loop would exhaust NFILE and wedge the system. */
    {
        int ok = 1;
        for (int i = 0; i < 40; i++) {
            pid_t pid = fork();
            if (pid == 0) {
                char *argv[] = {"/bin/true", NULL};
                char *envp[] = {NULL};
                execve("/bin/true", argv, envp);
                _exit(127); /* exec failed */
            }
            int st = 0;
            waitpid(pid, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) ok = 0;
        }
        CHECK(ok, "40x fork+exec of /bin/true all succeed (no ftable leak)");
    }

    /* 3. fork storm + exit: exercise freeproc/wait reaping */
    {
        int ok = 1;
        for (int i = 0; i < 30; i++) {
            pid_t pid = fork();
            if (pid == 0) _exit(i & 0x7f);
            int st = 0;
            waitpid(pid, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st) != (i & 0x7f)) ok = 0;
        }
        CHECK(ok, "30x fork+exit reaped with correct status");
    }

    /* 4. waitpid for a specific pid must not be fooled by other children */
    {
        pid_t slow = fork();
        if (slow == 0) { usleep(400000); _exit(7); }
        pid_t fast = fork();
        if (fast == 0) { usleep(50000); _exit(3); }
        int st = 0;
        pid_t got = waitpid(slow, &st, 0);   /* must block through fast's exit */
        CHECK(got == slow && WIFEXITED(st) && WEXITSTATUS(st) == 7,
              "waitpid(specific pid) ignores other children");
        waitpid(fast, &st, 0);
    }

    /* 4b. waitpid(-1, WNOHANG) semantics (b31): 0 while the child lives,
     * the pid once it exited, and ECHILD with no children. The old
     * kernel routed this into wait4's pid-matching scan, never matched
     * pid == -1, and returned ECHILD for a LIVE child */
    {
        int st = 0;
        int r;
        pid_t pid = fork();
        if (pid == 0) { usleep(150000); _exit(5); }
        r = waitpid(-1, NULL, WNOHANG);
        CHECK(r == 0, "waitpid(-1, WNOHANG) returns 0 while the child lives");
        usleep(300000);                  /* let it exit */
        r = waitpid(-1, &st, WNOHANG);
        CHECK(r == pid && WIFEXITED(st) && WEXITSTATUS(st) == 5,
              "waitpid(-1, WNOHANG) reaps the exited child");
        r = waitpid(pid, &st, 0);
        CHECK(r == -1 && errno == ECHILD,
              "waitpid(already-reaped pid) returns ECHILD");
        r = waitpid(999999, &st, 0);
        CHECK(r == -1 && errno == ECHILD,
              "waitpid(unknown pid) returns ECHILD");
    }

    /* 5. file mmap round-trip: write via fd, read via mapping */
    {
        const char *msg = "mmap-roundtrip-payload";
        char buf[64];
        int fd = open("/tmp/mmtest", 1 /*O_WRONLY*/ | 0100 /*O_CREAT*/, 0644);
        if (fd < 0) { printf("open failed errno=%d\n", errno); }
        CHECK(fd >= 0, "open /tmp/mmtest for write");
        if (fd >= 0) {
            write(fd, msg, strlen(msg));
            close(fd);
        }
        fd = open("/tmp/mmtest", 0 /*O_RDONLY*/);
        if (fd >= 0) {
            char *m = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
            CHECK(m != MAP_FAILED, "file mmap");
            if (m != MAP_FAILED) {
                int n = read(fd, buf, sizeof(buf)-1);
                CHECK(n == (int)strlen(msg) && memcmp(m, msg, n) == 0,
                      "file mmap content matches fd read");
                munmap(m, 4096);
            }
            close(fd);
        }
    }

    if (failures == 0) { printf("ALL LIFECYCLE TESTS PASSED\n"); return 0; }
    printf("%d LIFECYCLE FAILURES\n", failures);
    return 1;
}
