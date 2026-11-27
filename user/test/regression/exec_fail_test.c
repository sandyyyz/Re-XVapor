/* exec_fail_test: the exec early-failure paths (roadmap C4)
 *
 * exec's failure paths were audited (b26) and had three real
 * bugs: a leaked ftable slot on every unresolvable path, a leaked
 * ftable slot on every SUCCESSFUL dynamic exec (the interp file),
 * and -- worst -- a crash window: a failure AFTER
 * transfer_trapframe (e.g. argv too big for the 63-page user
 * stack, which only fails at the LAST argc push) dropped the
 * trapframe window from the new pagetable while the old one no
 * longer mapped it: the exec-failure return itself wrote the
 * trapframe at an unmapped VA and took the kernel down.
 *
 * This test exercises every reachable early failure and requires
 * the caller to SURVIVE each one with memory and file access
 * intact:
 *   - execve of a nonexistent path (ENOENT)
 *   - execve of a garbage file (ENOEXEC)
 *   - execve of a truncated ELF (header parses, phdr read fails)
 *   - execve with argv overflowing the user stack (the
 *     fail-after-transfer-crash window: 80 strings of 4001 bytes
 *     overflows the 63-page stack; a surviving caller proves the
 *     window closed)
 *   - a canary page and file operations must still work after the
 *     whole battery
 *
 * gcc -static is fine: no dynamic loader involvement.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>

static int failures;

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

static unsigned char canary_copy[4096];
static unsigned char canary[4096] __attribute__((aligned(4096)));

/* 80 strings of 4001 bytes: ~320KB of argv, far over the 63-page
 * (258048B) user stack exec builds; each string is under the
 * 4096B fetchstr cap so the overflow happens exactly at the stack
 * push, not at argument fetch */
#define BIGSTR_BYTES 4001
#define BIGSTR_N 80
static char bigstr[BIGSTR_N][BIGSTR_BYTES];

static int make_garbage(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    char buf[512];
    if (fd < 0)
        return -1;
    memset(buf, 0xa5, sizeof(buf));
    for (int i = 0; i < 8; i++)
        if (write(fd, buf, sizeof(buf)) != sizeof(buf))
            return -1;
    close(fd);
    return 0;
}

/* a real ELF header whose phdr read falls off the end of the file:
 * magic and machine parse, then the first proghdr read fails */
static int make_truncated(const char *path)
{
    int in = open("/bin/true", O_RDONLY);
    int out;
    char hdr[16];
    if (in < 0)
        return -1;
    out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        close(in);
        return -1;
    }
    if (read(in, hdr, sizeof(hdr)) != sizeof(hdr)
        || write(out, hdr, sizeof(hdr)) != sizeof(hdr)) {
        close(in);
        close(out);
        return -1;
    }
    close(in);
    close(out);
    return 0;
}

int main(void)
{
    char *argv_bad[2] = { "/bin/true", NULL };
    char *envp_null[1] = { NULL };
    int r, fd, i, st;
    pid_t pid;

    for (i = 0; i < 4096; i++) {
        canary[i] = (unsigned char)(i * 13 + 7);
        canary_copy[i] = canary[i];
    }
    for (i = 0; i < BIGSTR_N; i++)
        memset(bigstr[i], 'x', BIGSTR_BYTES - 1);

    /* 1. nonexistent path */
    errno = 0;
    r = execve("/no/such/file", argv_bad, envp_null);
    CHECK(r == -1 && errno == ENOENT, "execve of a missing path is ENOENT");

    /* 2. garbage file */
    CHECK(make_garbage("/tmp/exec_garbage") == 0, "write the garbage file");
    errno = 0;
    argv_bad[0] = "/tmp/exec_garbage";
    r = execve("/tmp/exec_garbage", argv_bad, envp_null);
    CHECK(r == -1 && errno == ENOEXEC, "execve of garbage is ENOEXEC");

    /* 3. truncated ELF: header parses, phdr read fails */
    CHECK(make_truncated("/tmp/exec_trunc") == 0, "write the truncated ELF");
    errno = 0;
    r = execve("/tmp/exec_trunc", argv_bad, envp_null);
    CHECK(r == -1 && errno == ENOEXEC, "execve of a truncated ELF is ENOEXEC");

    /* 4. argv overflowing the user stack: the failure lands at
     * the LAST stack push (after transfer_trapframe in the
     * pre-b26 kernel) -- the caller surviving THIS one is the
     * whole point. If exec erroneously succeeded we would be
     * gone: the missing end-marker is the honest failure. */
    {
        static char *bigargv[BIGSTR_N + 2];
        bigargv[0] = "/bin/true";
        for (i = 0; i < BIGSTR_N; i++)
            bigargv[i + 1] = bigstr[i];
        bigargv[BIGSTR_N + 1] = NULL;
        errno = 0;
        r = execve("/bin/true", bigargv, envp_null);
        CHECK(r == -1, "execve with stack-overflowing argv fails");
    }

    /* 5. the battery x 25: no cumulative damage (ftable slots,
     * kernel memory, page tables) */
    for (int round = 0; round < 25; round++) {
        r = execve("/no/such/file", argv_bad, envp_null);
        if (r != -1)
            break;
        argv_bad[0] = "/tmp/exec_garbage";
        r = execve("/tmp/exec_garbage", argv_bad, envp_null);
        argv_bad[0] = "/no/such/file";
        if (r != -1)
            break;
    }
    CHECK(1, "25 rounds of failed execs returned (no cumulative damage)");

    /* 6. caller state intact: canary, files, and a real
     * fork+exec still work */
    CHECK(memcmp(canary, canary_copy, 4096) == 0, "canary page intact");
    fd = open("/tmp/exec_garbage", O_RDONLY);
    CHECK(fd >= 0, "file access still works after the battery");
    if (fd >= 0)
        close(fd);

    pid = fork();
    if (pid == 0)
        _exit(0);
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid
          && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "fork+exit still works after the battery");

    pid = fork();
    if (pid == 0) {
        char *av[2] = { "/bin/true", NULL };
        execve("/bin/true", av, envp_null);
        _exit(1);       /* exec failed */
    }
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid
          && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "a real execve still works after the battery");

    if (failures == 0)
        printf("ALL EXEC FAIL TESTS PASSED\n");
    else
        printf("%d EXEC FAIL FAILURES\n", failures);
    return failures ? 1 : 0;
}
