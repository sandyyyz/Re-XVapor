#define _GNU_SOURCE
/* AF_INET loopback TCP: socket/bind/listen/accept/connect, stream
 * echo across fork, connection-refused, EOF/EPIPE on peer close,
 * shutdown half-close, setsockopt acceptance, getsockname/peername */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/wait.h>

#define PORT 15000

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); bad = 1; } \
} while (0)

static void fill_addr(struct sockaddr_in *a, int port)
{
  memset(a, 0, sizeof *a);
  a->sin_family = AF_INET;
  a->sin_port = htons(port);
  a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

int main(void) {
  int bad = 0;
  setvbuf(stdout, NULL, _IONBF, 0);
  int ls, cs, as;
  struct sockaddr_in a, pa;
  socklen_t alen;
  int one = 1, val;
  socklen_t vlen;
  pid_t pid;
  int status;
  char buf[64];
  ssize_t n;
  int i;

  ls = socket(AF_INET, SOCK_STREAM, 0);
  if (ls < 0) { printf("FAIL socket: errno %d\n", errno); return 1; }

  /* setsockopt accepted silently */
  CHECK(setsockopt(ls, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) == 0 &&
        setsockopt(ls, SOL_SOCKET, SO_RCVBUF, &one, sizeof one) == 0 &&
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == 0,
        "setsockopt accepted");

  /* getsockopt SO_TYPE */
  vlen = sizeof val;
  CHECK(getsockopt(ls, SOL_SOCKET, SO_TYPE, &val, &vlen) == 0 &&
        val == SOCK_STREAM, "getsockopt SO_TYPE == SOCK_STREAM");

  /* double bind refused */
  fill_addr(&a, PORT);
  CHECK(bind(ls, (struct sockaddr *)&a, sizeof a) == 0, "bind");
  {
    int ls2 = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(ls2 >= 0 && bind(ls2, (struct sockaddr *)&a, sizeof a) == -1 && errno == EADDRINUSE,
          "second bind EADDRINUSE");
    close(ls2);
  }

  /* getsockname reports the bound port */
  alen = sizeof a;
  CHECK(getsockname(ls, &a, &alen) == 0 && ntohs(a.sin_port) == PORT &&
        alen == sizeof a, "getsockname reports bound port");

  CHECK(listen(ls, 100) == 0, "listen");

  /* connect to a port with no listener */
  cs = socket(AF_INET, SOCK_STREAM, 0);
  fill_addr(&a, PORT + 7);
  CHECK(connect(cs, (struct sockaddr *)&a, sizeof a) == -1 && errno == ECONNREFUSED,
        "connect to dead port ECONNREFUSED");

  /* echo server: accept, then echo until EOF; on EOF write "bye" so
   * the client can verify the half-close semantics */
  pid = fork();
  if (pid == 0) {
    struct sockaddr_in ca;
    socklen_t calen = sizeof ca;
    int s = accept(ls, (struct sockaddr *)&ca, &calen);
    if (s < 0) _exit(1);
    if (calen != sizeof ca || ca.sin_family != AF_INET) _exit(2);
    for (;;) {
      char b[128];
      n = read(s, b, sizeof b);
      if (n <= 0)
        break;
      if (write(s, b, n) != n)
        break;
    }
    if (write(s, "bye", 4) != 4) _exit(3);
    close(s);
    close(ls);
    _exit(0);
  }
  close(ls); /* server owns the listener now */

  cs = socket(AF_INET, SOCK_STREAM, 0);
  fill_addr(&a, PORT);
  CHECK(connect(cs, (struct sockaddr *)&a, sizeof a) == 0, "connect");

  /* peername reports the server port */
  alen = sizeof a;
  CHECK(getpeername(cs, &a, &alen) == 0 && ntohs(a.sin_port) == PORT,
        "getpeername reports server port");

  /* ping-pong round trip */
  strcpy(buf, "ping");
  n = write(cs, buf, 5);
  n = read(cs, buf, sizeof buf);
  CHECK(n == 5 && strcmp(buf, "ping") == 0, "TCP echo round-trip");

  /* many round trips (stream integrity) */
  for (i = 0; i < 50; i++) {
    int len = (i % 17) + 1;
    int j, got = 0;
    for (j = 0; j < len; j++)
      buf[j] = 'a' + (i + j) % 26;
    if (write(cs, buf, len) != len) { printf("FAIL burst write\n"); return 1; }
    while (got < len) {
      n = read(cs, buf + got, len - got);
      if (n <= 0) { printf("FAIL burst read\n"); return 1; }
      got += n;
    }
    if (buf[0] != 'a' + (i % 26)) { printf("FAIL burst data\n"); return 1; }
  }
  CHECK(1, "50 variable-size round trips");

  /* half close: client shuts its write side; server sees EOF, still
   * answers with "bye" which the client can still read */
  CHECK(shutdown(cs, SHUT_WR) == 0, "shutdown SHUT_WR");
  n = read(cs, buf, sizeof buf);
  CHECK(n == 4 && strcmp(buf, "bye") == 0, "half-close: read server's goodbye");
  CHECK(write(cs, "x", 1) == -1, "write after SHUT_WR fails");
  close(cs);
  waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "server exits clean");

  /* peer close: read EOF then write fails */
  ls = socket(AF_INET, SOCK_STREAM, 0);
  fill_addr(&a, PORT + 1);
  bind(ls, (struct sockaddr *)&a, sizeof a);
  listen(ls, 1);
  pid = fork();
  if (pid == 0) {
    struct sockaddr_in ca;
    socklen_t calen = sizeof ca;
    int s = accept(ls, (struct sockaddr *)&ca, &calen);
    if (s < 0) _exit(1);
    close(s);
    close(ls);
    _exit(0);
  }
  close(ls);
  cs = socket(AF_INET, SOCK_STREAM, 0);
  fill_addr(&a, PORT + 1);
  if (connect(cs, (struct sockaddr *)&a, sizeof a) != 0) { printf("FAIL connect 2\n"); return 1; }
  sleep(1); /* let the server accept and close */
  n = read(cs, buf, sizeof buf);
  CHECK(n == 0, "read after peer close gives EOF");
  CHECK(write(cs, "x", 1) == -1, "write after peer close fails");
  close(cs);
  waitpid(pid, &status, 0);

  /* accept4 (flags 0) path */
  ls = socket(AF_INET, SOCK_STREAM, 0);
  fill_addr(&a, PORT + 2);
  bind(ls, (struct sockaddr *)&a, sizeof a);
  listen(ls, 1);
  pid = fork();
  if (pid == 0) {
    struct sockaddr_in ca;
    socklen_t calen = sizeof ca;
    int s = accept4(ls, (struct sockaddr *)&ca, &calen, 0);
    if (s < 0) _exit(1);
    close(s);
    close(ls);
    _exit(0);
  }
  close(ls);
  cs = socket(AF_INET, SOCK_STREAM, 0);
  fill_addr(&a, PORT + 2);
  CHECK(connect(cs, (struct sockaddr *)&a, sizeof a) == 0, "connect (accept4 server)");
  close(cs);
  waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "accept4 path works");

  if (bad)
    return 1;
  printf("ALL TCP TESTS PASSED\n");
  return 0;
}
