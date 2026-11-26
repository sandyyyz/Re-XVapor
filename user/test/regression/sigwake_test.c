#define _GNU_SOURCE
/* signal wake latency: every interruptible blocking wait must be
 * woken IMMEDIATELY by a signal (proc_sendsignal_all_thread ->
 * thread_try_wakeup), not at the next 100ms slice. POSIX delivery
 * happens on return to user mode, so the wait must first fail with
 * EINTR. Each case is bounded at 3s (1s of lead-in + slack). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>

#define PATH "/sigwake_file"

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); bad = 1; } \
} while (0)

static void h(int s) { (void)s; }

/* run `fn` in a forked child; the child must _exit(0) quickly
 * (within ~2s of the parent's kill); the parent sends SIGUSR1 after
 * 1s. Returns the child's exit status. */
static int child_case(void (*fn)(void))
{
  pid_t pid = fork();
  int status;

  if (pid == 0) {
    fn(); /* never returns */
    _exit(99);
  }
  sleep(1);
  kill(pid, SIGUSR1);
  waitpid(pid, &status, 0);
  return status;
}

static int now_secs(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec;
}

static int t0;

static void case_ppoll(void)
{
  int pp[2];
  struct pollfd pf;
  pipe(pp); /* no data ever: pf blocks (stdin, the console, is a
             * device whose poll is ALWAYS ready) */
  pf.fd = pp[0];
  pf.events = POLLIN;
  signal(SIGUSR1, h);
  t0 = now_secs();
  if (ppoll(&pf, 1, NULL, NULL) == -1 && errno == EINTR &&
      now_secs() - t0 < 3)
    _exit(0);
  _exit(1);
}

static int pfd[2];

static void case_read(void)
{
  char buf[16];
  pipe(pfd);
  signal(SIGUSR1, h);
  t0 = now_secs();
  if (read(pfd[0], buf, sizeof buf) == -1 && errno == EINTR &&
      now_secs() - t0 < 3)
    _exit(0);
  _exit(1);
}

static void case_write(void)
{
  char buf[65536];
  memset(buf, 'x', sizeof buf);
  pipe(pfd);
  signal(SIGUSR1, h);
  t0 = now_secs();
  {
    long r = write(pfd[1], buf, sizeof buf);
    if (r != sizeof buf && now_secs() - t0 < 3 &&
        ((r == -1 && errno == EINTR) || r >= 0))
      _exit(0); /* EINTR, or a partial write interrupted mid-way */
  }
  _exit(1);
}

static void case_sigsuspend(void)
{
  sigset_t empty, all;
  sigemptyset(&empty);
  sigfillset(&all);
  signal(SIGUSR1, h);
  sigprocmask(SIG_SETMASK, &all, NULL);
  t0 = now_secs();
  errno = 0;
  if (sigsuspend(&empty) == -1 && errno == EINTR &&
      now_secs() - t0 < 3)
    _exit(0);
  _exit(1);
}

static void case_sigtimedwait(void)
{
  sigset_t set;
  siginfo_t si;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  t0 = now_secs();
  if (sigtimedwait(&set, &si, NULL) == SIGUSR1 &&
      now_secs() - t0 < 3)
    _exit(0);
  _exit(1);
}

static void case_setlkw(void)
{
  struct flock fl;
  int fd = open(PATH, O_RDWR | O_CREAT, 0644);
  if (fd < 0) _exit(2);
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  t0 = now_secs();
  if (fcntl(fd, F_SETLKW, &fl) == 0 && now_secs() - t0 < 3)
    _exit(0);
  _exit(1);
}

int main(void) {
  int bad = 0;
  setvbuf(stdout, NULL, _IONBF, 0);
  int fd;
  struct flock fl;
  int st;
  pid_t pid;

  /* ppoll */
  st = child_case(case_ppoll);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "ppoll woken by signal immediately");

  /* blocking read on an empty pipe */
  st = child_case(case_read);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "pipe read EINTR by signal");

  /* blocking write on a full pipe */
  st = child_case(case_write);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "pipe write EINTR by signal");

  /* sigsuspend */
  st = child_case(case_sigsuspend);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "sigsuspend woken immediately");

  /* sigtimedwait consumes the waited-for signal */
  st = child_case(case_sigtimedwait);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "sigtimedwait consumes signal immediately");

  /* F_SETLKW: child blocks on our [0,100) lock; we unlock after 1s */
  fd = open(PATH, O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) { printf("FAIL open\n"); return 1; }
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_len = 100;
  if (fcntl(fd, F_SETLK, &fl) != 0) { printf("FAIL lock\n"); return 1; }
  pid = fork();
  if (pid == 0) {
    struct flock cfl;
    int cfd = open(PATH, O_RDWR);
    signal(SIGALRM, SIG_DFL);
    alarm(6);
    if (cfd < 0) _exit(2);
    memset(&cfl, 0, sizeof cfl);
    cfl.l_type = F_WRLCK;
    cfl.l_len = 100;
    t0 = now_secs();
    if (fcntl(cfd, F_SETLKW, &cfl) == 0 && now_secs() - t0 < 3)
      _exit(0);
    _exit(1);
  }
  sleep(1);
  fl.l_type = F_UNLCK;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "unlock while child waits");
  waitpid(pid, &st, 0);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "F_SETLKW acquires immediately after unlock");

  if (bad)
    return 1;
  printf("ALL SIGWAKE TESTS PASSED\n");
  return 0;
}
