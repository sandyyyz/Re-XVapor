/* clone_flags_test: CLONE_FILES and CLONE_FS truly share the fd
 * table and the cwd (b20).
 *
 * CLONE_FILES: the child shares the whole fdtable -- close() in the
 * child kills the parent's fd too, and an fd the child OPENS shows
 * up in the parent's table. Without the flag the child's close is
 * invisible (fork-copy semantics, the old behaviour).
 *
 * CLONE_FS: the child shares the cwd -- chdir() in the child moves
 * the parent. Without the flag the parent stays where it was.
 *
 * gcc -static is fine: no dynamic loader involvement.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/wait.h>
#include <sys/syscall.h>

#define CHECK(cond, msg) do {                                   \
        if (cond) { printf("[PASS] %s\n", msg); }              \
        else      { printf("[FAIL] %s\n", msg); failures++; }  \
    } while (0)

static int failures = 0;

/* the CLONE_FILES child: closes the parent's fd A, then opens a
 * fresh fd at the first free slot -- both mutations must land in
 * the SHARED table (the parent sees them) */
static int files_child(void *arg)
{
    int fd_a = (int)(long)arg;
    char buf[16];

    close(fd_a);                        /* kills the parent's fd too */

    /* the child's fresh fd lands in the shared table: pick a slot
     * well above stdio so the parent can check it directly */
    int nfd = open("/hello.txt", O_RDONLY);
    if (nfd < 0)
        _exit(1);
    if (nfd > 5) {
        /* move it to a KNOWN slot (7) for the parent to read */
        if (dup2(nfd, 7) < 0)
            _exit(2);
        close(nfd);
    } else if (nfd != 7) {
        if (dup2(nfd, 7) < 0)
            _exit(2);
        close(nfd);
    }
    if (read(7, buf, 5) < 0)
        _exit(3);                       /* sanity: fd 7 readable here */
    _exit(0);
}

/* plain fork-copy child: closing fd A must NOT affect the parent */
static int nocopy_child(void *arg)
{
    int fd_a = (int)(long)arg;
    close(fd_a);
    _exit(0);
}

/* the CLONE_FS child: chdir() moves every sharer */
static int fs_child(void *arg)
{
    const char *dir = (const char *)arg;
    if (chdir(dir) < 0)
        _exit(1);
    _exit(0);
}

int main(void)
{
    char *stk;
    pid_t pid;
    int st;
    char cwd[512];
    char buf[8];
    ssize_t r;
    long fd_a;

    /* ---- CLONE_FILES shares the fd table ---- */

    fd_a = open("/hello.txt", O_RDONLY);
    CHECK(fd_a >= 0, "parent opens /hello.txt");

    stk = malloc(64 * 1024);
    pid = clone(files_child, stk + 64 * 1024, CLONE_FILES | SIGCHLD,
                (void *)(long)fd_a);
    CHECK(pid > 0, "clone(CLONE_FILES) returns a child pid");
    if (pid > 0) {
        CHECK(waitpid(pid, &st, 0) == pid, "CLONE_FILES child reaped");
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "CLONE_FILES child exits 0");

        /* 1. the child's close() killed the SHARED fd: the read
         * must fail (the kernel's argfd reports the bare -1, the
         * xv6-style errno convention -- any failure is the share) */
        errno = 0;
        r = read((int)fd_a, buf, sizeof(buf));
        CHECK(r == -1,
              "child's close() killed the parent's fd (shared table)");

        /* 2. the fd the child opened is alive in the PARENT */
        r = read(7, buf, 5);
        CHECK(r == 5, "child's opened fd is readable by the parent");
    }

    /* ---- without CLONE_FILES the table is a copy (old behaviour) */

    fd_a = open("/hello.txt", O_RDONLY);
    CHECK(fd_a >= 0, "parent reopens /hello.txt");

    pid = clone(nocopy_child, stk + 64 * 1024, SIGCHLD,
                (void *)(long)fd_a);
    CHECK(pid > 0, "clone() without CLONE_FILES returns a child pid");
    if (pid > 0) {
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "plain clone child exits 0");
        r = read((int)fd_a, buf, sizeof(buf));
        CHECK(r > 0, "child's close() does NOT touch the parent's fd (copy)");
        close((int)fd_a);
    }

    /* ---- CLONE_FS shares the cwd ---- */
    /* the suite's shell may sit anywhere (/musl, for one): record
     * where we start and reason RELATIVE to it */
    char orig[512];
    if (getcwd(orig, sizeof(orig)) == 0)
        orig[0] = 0;
    CHECK(orig[0] == '/', "parent has a cwd to start from");
    printf("start cwd is '%s'\n", orig);

    pid = clone(fs_child, stk + 64 * 1024, CLONE_FS | SIGCHLD, (void *)"/bin");
    CHECK(pid > 0, "clone(CLONE_FS) returns a child pid");
    if (pid > 0) {
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "CLONE_FS child exits 0");
        if (getcwd(cwd, sizeof(cwd)) == 0)
            cwd[0] = 0;
        CHECK(strcmp(cwd, "/bin") == 0,
              "child's chdir() moved the parent (shared cwd)");
    }

    /* back to where we started; a plain clone's chdir must NOT move
     * us (copy semantics) */
    if (chdir(orig) < 0)
        printf("warning: chdir back to %s failed\n", orig);
    pid = clone(fs_child, stk + 64 * 1024, SIGCHLD, (void *)"/bin");
    CHECK(pid > 0, "clone() without CLONE_FS returns a child pid");
    if (pid > 0) {
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "plain clone child exits 0");
        if (getcwd(cwd, sizeof(cwd)) == 0)
            cwd[0] = 0;
        CHECK(strcmp(cwd, orig) == 0,
              "child's chdir() does NOT move the parent (copy)");
    }

    if (failures == 0)
        printf("ALL CLONE_FLAGS TESTS PASSED\n");
    else
        printf("%d CLONE_FLAGS FAILURES\n", failures);
    return failures ? 1 : 0;
}
