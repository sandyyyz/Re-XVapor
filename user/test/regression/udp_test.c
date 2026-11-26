/* AF_INET loopback UDP: bind/ephemeral ports, sendto/recvfrom echo
 * across fork with correct source addresses, connected-UDP
 * send/recv, datagram boundaries (never merged), truncation, and
 * the ECONNREFUSED / EMSGSIZE error paths */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/wait.h>

#define PORT 15100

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
  int s, c;
  struct sockaddr_in a, from;
  socklen_t alen;
  socklen_t flen;
  char buf[128];
  ssize_t n;
  pid_t pid;
  int status;
  int cport;

  /* ephemeral bind + getsockname */
  s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) { printf("FAIL socket: errno %d\n", errno); return 1; }
  fill_addr(&a, 0);
  CHECK(bind(s, (struct sockaddr *)&a, sizeof a) == 0, "bind port 0 (ephemeral)");
  alen = sizeof a;
  CHECK(getsockname(s, (struct sockaddr *)&a, &alen) == 0 && ntohs(a.sin_port) != 0,
        "getsockname reports ephemeral port");
  close(s);

  /* echo server: recvfrom + sendto back to the source address */
  s = socket(AF_INET, SOCK_DGRAM, 0);
  fill_addr(&a, PORT);
  if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { printf("FAIL bind %d\n", errno); return 1; }
  pid = fork();
  if (pid == 0) {
    for (;;) {
      struct sockaddr_in cli;
      socklen_t clen = sizeof cli;
      char b[256];
      n = recvfrom(s, b, sizeof b, 0, (struct sockaddr *)&cli, &clen);
      if (n <= 0)
        break;
      /* stop token: the client asks the server to exit */
      if (n == 4 && memcmp(b, "stop", 4) == 0)
        break;
      if (sendto(s, b, n, 0, (struct sockaddr *)&cli, clen) != n)
        break;
    }
    close(s);
    _exit(0);
  }
  close(s);

  c = socket(AF_INET, SOCK_DGRAM, 0);
  fill_addr(&a, PORT);
  /* sendto without connect: source address must come back right */
  strcpy(buf, "hello");
  CHECK(sendto(c, buf, 6, 0, (struct sockaddr *)&a, sizeof a) == 6, "sendto server");
  flen = sizeof from;
  n = recvfrom(c, buf, sizeof buf, 0, (struct sockaddr *)&from, &flen);
  CHECK(n == 6 && strcmp(buf, "hello") == 0, "UDP echo round-trip");
  CHECK(from.sin_family == AF_INET &&
        ntohl(from.sin_addr.s_addr) == 0x7f000001 &&
        ntohs(from.sin_port) == PORT,
        "recvfrom reports the server's address");

  /* datagram boundaries: two sends never merge */
  buf[0] = 'a'; buf[1] = 'b';
  sendto(c, buf, 2, 0, (struct sockaddr *)&a, sizeof a);
  buf[0] = 'c';
  sendto(c, buf, 1, 0, (struct sockaddr *)&a, sizeof a);
  n = recvfrom(c, buf, sizeof buf, 0, 0, 0);
  CHECK(n == 2, "first datagram arrives whole");
  n = recvfrom(c, buf, sizeof buf, 0, 0, 0);
  CHECK(n == 1, "second datagram separate");

  /* truncation: a short buffer yields a prefix, the rest is gone */
  memset(buf, 'x', 100);
  sendto(c, buf, 100, 0, (struct sockaddr *)&a, sizeof a);
  {
    char small[50];
    n = recvfrom(c, small, sizeof small, 0, 0, 0);
    CHECK(n == 50, "oversized datagram truncated to buffer");
  }

  /* connected UDP: connect + send/recv */
  CHECK(connect(c, (struct sockaddr *)&a, sizeof a) == 0, "UDP connect");
  alen = sizeof a;
  CHECK(getsockname(c, (struct sockaddr *)&a, &alen) == 0 && ntohs(a.sin_port) != 0,
        "UDP connect autobinds a source port");
  cport = ntohs(a.sin_port);
  strcpy(buf, "conn");
  CHECK(send(c, buf, 5, 0) == 5, "connected send");
  n = recv(c, buf, sizeof buf, 0);
  CHECK(n == 5 && strcmp(buf, "conn") == 0, "connected recv");

  /* errors: dead port refused, oversized datagram */
  {
    int d = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in dead;
    fill_addr(&dead, PORT + 9);
    CHECK(sendto(d, "x", 1, 0, (struct sockaddr *)&dead, sizeof dead) == -1 &&
          errno == ECONNREFUSED, "sendto dead port ECONNREFUSED");
    fill_addr(&a, PORT);
    {
      char big[5000];
      memset(big, 'y', sizeof big);
      CHECK(connect(d, (struct sockaddr *)&a, sizeof a) == 0 &&
            send(d, big, sizeof big, 0) == -1 && errno == EMSGSIZE,
            "oversized datagram EMSGSIZE");
    }
    close(d);
  }

  /* server sees the client's (autobound) port in recvfrom: verified
   * by the round-trip echo already; stop the server */
  strcpy(buf, "stop");
  sendto(c, buf, 4, 0, (struct sockaddr *)&a, sizeof a);
  waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "server exits clean");
  close(c);

  (void)cport;
  if (bad)
    return 1;
  printf("ALL UDP TESTS PASSED\n");
  return 0;
}
