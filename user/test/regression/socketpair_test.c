#define _GNU_SOURCE
/* socketpair(AF_UNIX, SOCK_STREAM): full-duplex stream pair built
 * from cross-connected pipes.
 * - same-process: each direction works (sv[0]<->sv[1])
 * - fork echo round-trip (lat_unix pattern)
 * - peer close: pending data drains first, then read gives EOF
 * - ppoll: POLLIN on pending data, POLLHUP after peer close,
 *   write after peer close fails (POLLERR/EPIPE semantics) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); bad = 1; } \
} while (0)

int main(void) {
  int bad = 0;
  int sv[2];
  char buf[64];
  struct pollfd pfd;
  int status;
  pid_t pid;
  ssize_t n;

  /* unsupported domain must fail, not fake success */
  errno = 0;
  CHECK(socketpair(2 /* AF_INET */, SOCK_STREAM, 0, sv) == -1 && errno != 0,
        "unsupported domain rejected");

  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
    printf("FAIL socketpair: errno %d\n", errno);
    return 1;
  }

  /* same-process, both directions */
  if (write(sv[1], "hello", 6) != 6) { printf("FAIL write sv[1]\n"); return 1; }
  n = read(sv[0], buf, sizeof buf);
  CHECK(n == 6 && strcmp(buf, "hello") == 0, "sv[1] -> sv[0]");
  if (write(sv[0], "world", 6) != 6) { printf("FAIL write sv[0]\n"); return 1; }
  n = read(sv[1], buf, sizeof buf);
  CHECK(n == 6 && strcmp(buf, "world") == 0, "sv[0] -> sv[1]");

  /* ppoll: pending data reports POLLIN, socket is writable */
  write(sv[1], "p", 1);
  pfd.fd = sv[0];
  pfd.events = POLLIN | POLLOUT;
  ppoll(&pfd, 1, 0, NULL);
  CHECK((pfd.revents & POLLIN) && (pfd.revents & POLLOUT),
        "ppoll POLLIN|POLLOUT on pending data");
  read(sv[0], buf, 1); /* drain */

  /* fork: child echoes on sv[0], parent round-trips on sv[1] */
  pid = fork();
  if (pid < 0) { printf("FAIL fork\n"); return 1; }
  if (pid == 0) {
    close(sv[1]);
    while ((n = read(sv[0], buf, sizeof buf)) > 0)
      if (write(sv[0], buf, n) != n)
        break;
    _exit(0);
  }
  close(sv[0]);
  strcpy(buf, "roundtrip");
  n = write(sv[1], buf, 11);
  n = read(sv[1], buf, sizeof buf);
  CHECK(n == 11 && strcmp(buf, "roundtrip") == 0, "fork echo round-trip");
  kill(pid, SIGKILL);
  waitpid(pid, &status, 0);

  /* peer close: buffered data drains, then EOF; writes fail;
   * ppoll reports HUP/ERR */
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) { printf("FAIL socketpair 2\n"); return 1; }
  pid = fork();
  if (pid == 0) {
    write(sv[0], "lastwords", 10);
    close(sv[0]);
    _exit(0);
  }
  close(sv[0]);
  waitpid(pid, &status, 0);
  n = read(sv[1], buf, sizeof buf);
  CHECK(n == 10 && strcmp(buf, "lastwords") == 0, "pending data drains after peer close");
  n = read(sv[1], buf, sizeof buf);
  CHECK(n == 0, "read after peer close gives EOF");
  CHECK(write(sv[1], "x", 1) == -1, "write after peer close fails");
  pfd.fd = sv[1];
  pfd.events = POLLIN | POLLOUT;
  ppoll(&pfd, 1, 0, NULL);
  CHECK((pfd.revents & POLLHUP) && (pfd.revents & POLLERR),
        "ppoll POLLHUP|POLLERR after peer close");
  close(sv[1]);

  if (bad)
    return 1;
  printf("ALL SOCKETPAIR TESTS PASSED\n");
  return 0;
}
