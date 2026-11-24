/* POSIX record locks (fcntl F_GETLK/F_SETLK/F_SETLKW).
 * - cross-process conflict + F_GETLK holder report
 * - split: unlocking a sub-range of a held lock leaves two pieces
 * - merge: byte-adjacent same-type locks coalesce (observable via
 *   F_GETLK, which reports the first conflicting lock)
 * - SEEK_CUR / SEEK_END / negative l_len range resolution
 * - F_SETLKW blocks until the range is unlocked (SIGALRM-bounded)
 * - locks die when the holder closes the fd / exits */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>

#define PATH "/fcntl_test_file"

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); bad = 1; } \
} while (0)

/* child probe: does another process hold a W lock on [s, e)?
 * exit 1 = locked (our nonblocking F_SETLK got EAGAIN), 0 = free */
static int range_locked(off_t s, off_t e)
{
  pid_t pid = fork();
  int status;

  if (pid == 0) {
    struct flock fl;
    int fd = open(PATH, O_RDWR);
    if (fd < 0) _exit(2);
    memset(&fl, 0, sizeof fl);
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = s;
    fl.l_len = e - s;
    _exit(fcntl(fd, F_SETLK, &fl) == -1 ? 1 : 0);
  }
  waitpid(pid, &status, 0);
  return WIFEXITED(status) && WEXITSTATUS(status) == 1;
}

/* child F_GETLK probe for [s, e): returns the first conflicting
 * lock's start/len/pid through a pipe, exit 0 on success */
static int getlk_report(off_t s, off_t e, struct flock *out)
{
  int pfd[2];
  pid_t pid;
  int status, ok = 0;

  if (pipe(pfd) < 0) return -1;
  pid = fork();
  if (pid == 0) {
    struct flock fl;
    int fd = open(PATH, O_RDWR);
    if (fd < 0) _exit(2);
    memset(&fl, 0, sizeof fl);
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = s;
    fl.l_len = e - s;
    close(pfd[0]);
    if (fcntl(fd, F_GETLK, &fl) != 0) _exit(2);
    if (write(pfd[1], &fl, sizeof fl) != sizeof fl) _exit(2);
    _exit(0);
  }
  close(pfd[1]);
  if (read(pfd[0], out, sizeof *out) == sizeof *out)
    ok = 1;
  close(pfd[0]);
  waitpid(pid, &status, 0);
  return ok && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

int main(void) {
  int bad = 0;
  int fd;
  struct flock fl;
  struct flock rep;
  pid_t pid;
  int status;
  char buf[256];

  fd = open(PATH, O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) { printf("FAIL open %s errno %d\n", PATH, errno); return 1; }
  memset(buf, 'x', sizeof buf);
  if (write(fd, buf, sizeof buf) != sizeof buf) { printf("FAIL write\n"); return 1; }

  /* basic: lock [0,100), conflict seen cross-process, GETLK reports */
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_start = 0;
  fl.l_len = 100;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "F_SETLK [0,100) succeeds");
  CHECK(range_locked(50, 60), "cross-process conflict");
  CHECK(getlk_report(50, 60, &rep) == 0 && rep.l_type == F_WRLCK &&
        rep.l_pid == getpid(), "F_GETLK reports holder");

  /* split: unlock [40,60) leaves [0,40) and [60,100) held */
  fl.l_type = F_UNLCK;
  fl.l_start = 40;
  fl.l_len = 20;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "unlock sub-range");
  CHECK(range_locked(30, 40), "split keeps left piece");
  CHECK(!range_locked(40, 60), "split frees middle");
  CHECK(range_locked(60, 100), "split keeps right piece");

  /* merge: release all, lock [0,10) then [10,20): F_GETLK for
   * [15,25) must report one merged [0,20) lock */
  fl.l_type = F_UNLCK;
  fl.l_start = 0;
  fl.l_len = 0;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "unlock all");
  fl.l_type = F_WRLCK;
  fl.l_start = 0;
  fl.l_len = 10;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "lock [0,10)");
  fl.l_start = 10;
  fl.l_len = 10;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "lock [10,20)");
  CHECK(getlk_report(15, 25, &rep) == 0 && rep.l_type == F_WRLCK &&
        rep.l_start == 0 && rep.l_len == 20,
        "adjacent locks merge (F_GETLK sees [0,20))");
  fl.l_type = F_UNLCK;
  fl.l_start = 0;
  fl.l_len = 0;
  fcntl(fd, F_SETLK, &fl);

  /* SEEK_CUR: lseek to 50, lock 10 bytes from there */
  lseek(fd, 50, SEEK_SET);
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_whence = SEEK_CUR;
  fl.l_start = 0;
  fl.l_len = 10;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "F_SETLK SEEK_CUR accepted");
  CHECK(range_locked(50, 60) && !range_locked(60, 70), "SEEK_CUR locks [50,60)");
  fl.l_whence = SEEK_SET;
  fl.l_type = F_UNLCK;
  fl.l_start = 50;
  fl.l_len = 10;
  fcntl(fd, F_SETLK, &fl);

  /* SEEK_END: file is 256 bytes; [-10 from EOF, to EOF) = [246, EOF) */
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_whence = SEEK_END;
  fl.l_start = -10;
  fl.l_len = 0;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "F_SETLK SEEK_END accepted");
  CHECK(range_locked(250, 256) && !range_locked(240, 246), "SEEK_END locks [246,EOF)");
  fl.l_whence = SEEK_SET;
  fl.l_type = F_UNLCK;
  fl.l_start = 246;
  fl.l_len = 0;
  fcntl(fd, F_SETLK, &fl);

  /* negative l_len: [start+len, start) = [20,30) */
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_start = 30;
  fl.l_len = -10;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "F_SETLK negative len accepted");
  CHECK(range_locked(25, 26) && !range_locked(19, 20) && !range_locked(30, 31),
        "negative len locks [20,30)");
  fl.l_type = F_UNLCK;
  fl.l_start = 20;
  fl.l_len = 10;
  fcntl(fd, F_SETLK, &fl);

  /* F_SETLKW blocks until the range is free (bounded by SIGALRM) */
  memset(&fl, 0, sizeof fl);
  fl.l_type = F_WRLCK;
  fl.l_start = 0;
  fl.l_len = 100;
  if (fcntl(fd, F_SETLK, &fl) != 0) { printf("FAIL relock\n"); return 1; }
  pid = fork();
  if (pid == 0) {
    struct flock cfl;
    int cfd = open(PATH, O_RDWR);
    signal(SIGALRM, SIG_DFL);
    alarm(5); /* fail (die) instead of hanging forever */
    if (cfd < 0) _exit(2);
    memset(&cfl, 0, sizeof cfl);
    cfl.l_type = F_WRLCK;
    cfl.l_start = 0;
    cfl.l_len = 10;
    if (fcntl(cfd, F_SETLKW, &cfl) != 0) _exit(2);
    _exit(0); /* acquired (locks die with us) */
  }
  sleep(1); /* let the child block (tick-granular sleeps) */
  fl.l_type = F_UNLCK;
  fl.l_start = 0;
  fl.l_len = 100;
  CHECK(fcntl(fd, F_SETLK, &fl) == 0, "unlock while child waits");
  waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "F_SETLKW acquired after unlock");
  CHECK(!range_locked(0, 100), "locks die when holder exits");

  close(fd);
  if (bad)
    return 1;
  printf("ALL FCNTL TESTS PASSED\n");
  return 0;
}
