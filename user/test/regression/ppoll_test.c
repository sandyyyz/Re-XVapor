/* ppoll(2) regression: pipe readiness (data, free space, closed
 * ends), timeout expiry, POLLNVAL, EINTR on a pending signal (with
 * retry), and regular-file readiness.
 *
 * The timer ticks at 10Hz: timeouts/sleeps below one tick round up or
 * return early, so the tests use >= 1 tick intervals. Console writes
 * are slow: parent/child timing races are avoided by syncing on the
 * pipe itself and retrying ppoll on EINTR (a child's SIGCHLD is a
 * legitimate interrupt). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

/* >= 1 tick so the sleeper really sleeps (10Hz timer) */
#define TICK_MS 150

static volatile sig_atomic_t usr1_hit = 0;

static void usr1_handler(int sig) {
    (void)sig;
    usr1_hit = 1;
}

static int ppoll_retry(struct pollfd *fds, nfds_t n,
                       const struct timespec *tmo) {
    int rc;
    do {
        errno = 0;
        rc = ppoll(fds, n, tmo, NULL);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

int main(void) {
    /* 1. empty pipe: not ready, timeout returns 0 */
    {
        int pfd[2];
        struct pollfd p;
        struct timespec tmo = {.tv_sec = 0, .tv_nsec = TICK_MS * 1000000};
        CHECK(pipe(pfd) == 0, "pipe create");
        p.fd = pfd[0];
        p.events = POLLIN;
        p.revents = 0;
        CHECK(ppoll_retry(&p, 1, &tmo) == 0 && p.revents == 0,
              "empty pipe: timeout returns 0");
        /* 2. written pipe: readable */
        CHECK(write(pfd[1], "x", 1) == 1, "pipe write");
        CHECK(ppoll_retry(&p, 1, &tmo) == 1 && (p.revents & POLLIN),
              "written pipe reports POLLIN");
        /* 3. full pipe: not writable */
        {
            struct pollfd w;
            char buf[512];
            memset(buf, 'y', sizeof(buf));
            w.fd = pfd[1];
            w.events = POLLOUT;
            /* pipe already holds 1 byte of 512: fill the rest */
            CHECK(write(pfd[1], buf, 511) == 511, "fill pipe");
            w.revents = 0;
            CHECK(ppoll_retry(&w, 1, &tmo) == 0 && w.revents == 0,
                  "full pipe: no POLLOUT");
        }
        /* 4. writer end closed: POLLHUP on the read end */
        close(pfd[1]);
        {
            char c;
            p.revents = 0;
            CHECK(ppoll_retry(&p, 1, NULL) == 1 &&
                  (p.revents & (POLLIN | POLLHUP)),
                  "written+closed pipe reports POLLIN|POLLHUP");
            CHECK(read(pfd[0], &c, 1) == 1 && c == 'x', "drain pipe");
            p.revents = 0;
            CHECK(ppoll_retry(&p, 1, NULL) == 1 && (p.revents & POLLHUP),
                  "drained pipe with no writers reports POLLHUP");
        }
        close(pfd[0]);
    }

    /* 5. bad fd: POLLNVAL, counts as ready */
    {
        struct pollfd p;
        p.fd = 12345;
        p.events = POLLIN;
        p.revents = 0;
        CHECK(ppoll_retry(&p, 1, NULL) == 1 && (p.revents & POLLNVAL),
              "bad fd reports POLLNVAL");
    }

    /* 6. regular file: always ready for read */
    {
        int fd = open("/hello.txt", O_RDONLY);
        struct pollfd p;
        CHECK(fd >= 0, "open /hello.txt");
        if (fd >= 0) {
            p.fd = fd;
            p.events = POLLIN | POLLOUT;
            p.revents = 0;
            CHECK(ppoll_retry(&p, 1, NULL) == 1 && (p.revents & POLLIN),
                  "regular file reports ready");
            close(fd);
        }
    }

    /* 7. wakeup by concurrent writer: parent blocks in ppoll (no
     *    timeout) until the child writes; the child outlives the
     *    write so the parent's SIGCHLD cannot preempt the data */
    {
        int pfd[2];
        struct pollfd p;
        pid_t pid;
        int status = -1;
        char c = 'z', r = 0;

        CHECK(pipe(pfd) == 0, "pipe create (wakeup)");
        pid = fork();
        if (pid == 0) {
            /* 3 ticks: the parent must be parked in ppoll by now */
            close(pfd[0]);
            usleep(3 * TICK_MS * 1000);
            if (write(pfd[1], &c, 1) != 1)
                _exit(2);
            usleep(3 * TICK_MS * 1000); /* stay alive past the write */
            _exit(0);
        }
        close(pfd[1]);
        p.fd = pfd[0];
        p.events = POLLIN;
        p.revents = 0;
        {
            int rc = ppoll_retry(&p, 1, NULL);
            CHECK(rc == 1 && (p.revents & POLLIN),
                  "blocked ppoll wakes on concurrent write");
        }
        CHECK(read(pfd[0], &r, 1) == 1 && r == 'z', "read after wakeup");
        CHECK(wait(&status) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0, "wakeup child exited cleanly");
        close(pfd[0]);
    }

    /* 8. EINTR, deterministic variant: SIGUSR1 is raised while
     *    blocked and then unblocked through ppoll's sigmask
     *    parameter - the pending signal must EINTR the call instead
     *    of being slept through */
    {
        int pfd[2];
        struct pollfd p;
        sigset_t block, empty;

        CHECK(pipe(pfd) == 0, "pipe create (eintr)");
        signal(SIGUSR1, usr1_handler);
        sigemptyset(&block);
        sigaddset(&block, SIGUSR1);
        CHECK(sigprocmask(SIG_BLOCK, &block, NULL) == 0, "block SIGUSR1");
        raise(SIGUSR1); /* pending, blocked: no delivery yet */
        sigemptyset(&empty);
        p.fd = pfd[0];
        p.events = POLLIN;
        p.revents = 0;
        errno = 0;
        CHECK(ppoll(&p, 1, NULL, &empty) == -1 && errno == EINTR,
              "pending signal unblocked via sigmask EINTRs ppoll");
        CHECK(sigprocmask(SIG_UNBLOCK, &block, NULL) == 0 && usr1_hit,
              "SIGUSR1 handler ran after EINTR");
        close(pfd[0]);
        close(pfd[1]);
    }

    /* 9. EINTR while parked: a child sends SIGUSR1 after 2 ticks
     *    while the parent is blocked in ppoll with no timeout */
    {
        int pfd[2];
        struct pollfd p;
        pid_t pid;
        int status = -1;

        CHECK(pipe(pfd) == 0, "pipe create (eintr parked)");
        usr1_hit = 0;
        pid = fork();
        if (pid == 0) {
            usleep(2 * TICK_MS * 1000);
            kill(getppid(), SIGUSR1);
            _exit(0);
        }
        p.fd = pfd[0];
        p.events = POLLIN;
        p.revents = 0;
        errno = 0;
        CHECK(ppoll(&p, 1, NULL, NULL) == -1 && errno == EINTR,
              "parked ppoll returns EINTR on incoming signal");
        CHECK(usr1_hit, "SIGUSR1 handler ran while parked");
        CHECK(wait(&status) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0, "signaller child exited cleanly");
        close(pfd[0]);
        close(pfd[1]);
    }

    if (failures == 0)
        printf("ALL PPOLL TESTS PASSED\n");
    return failures ? 1 : 0;
}
