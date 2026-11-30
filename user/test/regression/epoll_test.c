/* epoll_test: level-triggered epoll over pipes/files (b32).
 *
 * epoll is ppoll with a persistent registration: create/ctl register
 * fds with an interest mask, wait scans and returns the ready ones,
 * sleeping on the same wake channel the pipes/sockets broadcast
 * through. EPOLLET is accepted-and-ignored (LT semantics), ONESHOT
 * is refused.
 *
 * gcc -static is fine: glibc implements epoll_wait via epoll_pwait
 * on this ABI.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/wait.h>

#define CHECK(cond, msg) do {                                   \
        if (cond) { printf("[PASS] %s\n", msg); }              \
        else      { printf("[FAIL] %s\n", msg); failures++; }  \
    } while (0)

static int failures = 0;

static void usr1_handler(int sig) { (void)sig; }

int main(void)
{
    struct epoll_event ev, out[8];
    int epfd, pfd[2];
    int r, n, i;
    int st;
    pid_t pid;
    char buf[8];

    /* unbuffered: a hang mid-test must not swallow the [PASS] lines
     * (glibc fully buffers stdout when it is not a tty) */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* 1. create + flag validation */
    epfd = epoll_create1(0);
    CHECK(epfd >= 0, "epoll_create1(0) returns an fd");
    r = epoll_create1(EPOLL_CLOEXEC);
    CHECK(r >= 0, "epoll_create1(EPOLL_CLOEXEC) accepted");
    if (r >= 0) close(r);
    errno = 0;
    r = epoll_create1(0x4);
    CHECK(r == -1 && errno == EINVAL, "epoll_create1(bogus flag) is EINVAL");
    errno = 0;
    r = epoll_pwait(epfd, out, 0, 0, NULL);
    CHECK(r == -1 && errno == EINVAL, "epoll_pwait maxevents=0 is EINVAL");

    /* 2. an empty pipe is not ready; timeout expires */
    CHECK(pipe(pfd) == 0, "pipe for the epoll cases");
    ev.events = EPOLLIN;
    ev.data.u64 = 0xfeed1234;
    r = epoll_ctl(epfd, EPOLL_CTL_ADD, pfd[0], &ev);
    CHECK(r == 0, "epoll_ctl ADD the read end");
    n = epoll_wait(epfd, out, 8, 0);
    CHECK(n == 0, "empty pipe: immediate wait returns 0");
    n = epoll_wait(epfd, out, 8, 120 /* ms */);
    CHECK(n == 0, "empty pipe: 120ms wait times out");

    /* 3. data arrives from a child: EPOLLIN + data passthrough, and
     * the readiness clears once drained (level-triggered) */
    pid = fork();
    if (pid == 0) {
        usleep(100000);
        write(pfd[1], "x", 1);
        usleep(300000);         /* keep the write end open a while */
        _exit(0);
    }
    n = epoll_wait(epfd, out, 8, 2000);
    CHECK(n == 1 && (out[0].events & EPOLLIN),
          "child's write makes the fd ready (EPOLLIN)");
    CHECK(n == 1 && out[0].data.u64 == 0xfeed1234,
          "epoll_event.data passes through");
    r = read(pfd[0], buf, sizeof(buf));
    CHECK(r == 1, "the ready fd reads the byte");
    n = epoll_wait(epfd, out, 8, 0);
    CHECK(n == 0, "drained fd is no longer ready (level-triggered)");

    /* 4. MOD changes the interest: EPOLLOUT on the READ end never
     * fires (it is not a writable file), the WRITE end does */
    ev.events = EPOLLOUT;
    ev.data.u32 = 7;
    r = epoll_ctl(epfd, EPOLL_CTL_MOD, pfd[0], &ev);
    CHECK(r == 0, "epoll_ctl MOD changes the interest");
    n = epoll_wait(epfd, out, 8, 0);
    CHECK(n == 0, "MOD took effect: read end is never EPOLLOUT-ready");
    ev.events = EPOLLOUT;
    ev.data.u32 = 9;
    r = epoll_ctl(epfd, EPOLL_CTL_ADD, pfd[1], &ev);
    CHECK(r == 0, "ADD the write end with EPOLLOUT");
    n = epoll_wait(epfd, out, 8, 0);
    CHECK(n == 1 && (out[0].events & EPOLLOUT),
          "the write end reports EPOLLOUT (pipe has space)");
    r = epoll_ctl(epfd, EPOLL_CTL_DEL, pfd[1], NULL);
    CHECK(r == 0, "DEL the write end registration");
    ev.events = EPOLLIN;
    ev.data.u32 = 0;
    r = epoll_ctl(epfd, EPOLL_CTL_MOD, pfd[0], &ev);
    CHECK(r == 0, "MOD the read end back to EPOLLIN");

    /* 5. peer close: EPOLLHUP once EVERY writer is gone (the child's
     * end AND ours), like ppoll's closed-pipe reporting */
    waitpid(pid, &st, 0);
    close(pfd[1]);              /* our write end: now no writers left */
    usleep(50000);
    n = epoll_wait(epfd, out, 8, 0);
    CHECK(n == 1 && (out[0].events & EPOLLHUP),
          "peer close reports EPOLLHUP");

    /* 6. DEL removes the registration entirely (fd still open here) */
    r = epoll_ctl(epfd, EPOLL_CTL_DEL, pfd[0], NULL);
    CHECK(r == 0, "epoll_ctl DEL the live registration");
    r = epoll_ctl(epfd, EPOLL_CTL_DEL, pfd[0], NULL);
    CHECK(r == -1 && errno == ENOENT, "DEL of unregistered fd is ENOENT");
    close(pfd[0]);
    errno = 0;
    r = epoll_ctl(epfd, EPOLL_CTL_ADD, pfd[0], &ev);
    CHECK(r == -1 && errno == EBADF, "ADD of a closed fd is EBADF");

    /* 7. ctl errors: duplicate ADD, ONESHOT refusal, non-epoll epfd;
     * a regular file is always ready */
    {
        int fd = open("/hello.txt", O_RDONLY);
        CHECK(fd >= 0, "open a regular file");
        if (fd >= 0) {
            ev.events = EPOLLIN;
            ev.data.u32 = 1;
            CHECK(epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) == 0,
                  "ADD a regular file");
            errno = 0;
            r = epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
            CHECK(r == -1 && errno == EEXIST, "duplicate ADD is EEXIST");
            n = epoll_wait(epfd, out, 8, 0);
            CHECK(n == 1 && (out[0].events & EPOLLIN),
                  "regular file is always ready");
            ev.events = EPOLLIN | EPOLLONESHOT;
            errno = 0;
            r = epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev);
            CHECK(r == -1 && errno == EINVAL, "EPOLLONESHOT is refused");
            errno = 0;
            r = epoll_ctl(fd /* not an epoll fd */, EPOLL_CTL_ADD, fd, &ev);
            CHECK(r == -1 && errno == EINVAL,
                  "epoll_ctl on non-epoll fd is EINVAL");
            close(fd);
            errno = 0;
            r = epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev);
            CHECK(r == -1 && errno == EBADF, "MOD of closed fd is EBADF");
        }
    }

    /* 8. epoll_pwait with a sigmask: a pending unblocked signal
     * EINTRs the wait (the ppoll discipline) */
    {
        struct sigaction sa = {0};
        sa.sa_handler = usr1_handler;
        sigaction(SIGUSR1, &sa, NULL);

        int ep2 = epoll_create1(0);
        CHECK(ep2 >= 0, "second epoll fd for the pwait case");
        if (ep2 >= 0) {
            pid = fork();
            if (pid == 0) {
                usleep(100000);
                kill(getppid(), SIGUSR1);
                _exit(0);
            }
            sigset_t block, old, waitmask;
            sigemptyset(&block);
            sigaddset(&block, SIGUSR1);
            sigprocmask(SIG_BLOCK, &block, &old);
            sigemptyset(&waitmask);   /* unblock everything in the wait */
            errno = 0;
            n = epoll_pwait(ep2, out, 8, 3000, &waitmask);
            CHECK(n == -1 && errno == EINTR,
                  "epoll_pwait EINTRs on an incoming signal");
            waitpid(pid, &st, 0);
            sigprocmask(SIG_SETMASK, &old, NULL);
            close(ep2);
        }
    }

    /* 9. closing the epoll fd drops the registrations (no leaks):
     * close and re-create, then a fresh wait works */
    close(epfd);
    epfd = epoll_create1(0);
    CHECK(epfd >= 0, "epoll fd after close+create (refs survived)");
    n = epoll_wait(epfd, out, 8, 0);
    CHECK(n == 0, "fresh epoll fd waits empty");
    close(epfd);

    if (failures == 0)
        printf("ALL EPOLL TESTS PASSED\n");
    else
        printf("%d EPOLL FAILURES\n", failures);
    return failures ? 1 : 0;
}
