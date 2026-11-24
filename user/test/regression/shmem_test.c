/* MAP_SHARED|MAP_ANONYMOUS: pages shared verbatim across fork.
 * - parent writes, child reads the same bytes (no copy)
 * - child writes, parent sees it
 * - unmap in the child does not corrupt the parent's view; the
 *   pages die only when the last sharer unmaps/exits
 * - MAP_PRIVATE anon fork semantics unchanged (COW-by-copy) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define NPAGES 8

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); bad = 1; } \
} while (0)

int main(void) {
  int bad = 0;
  char *sh;
  int status;
  pid_t pid;

  sh = mmap(NULL, NPAGES * 4096, PROT_READ | PROT_WRITE,
            MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (sh == MAP_FAILED) { printf("FAIL mmap shared: errno %d\n", errno); return 1; }

  strcpy(sh, "parent-was-here");
  strcpy(sh + (NPAGES - 1) * 4096, "edge");

  pid = fork();
  if (pid < 0) { printf("FAIL fork\n"); return 1; }
  if (pid == 0) {
    /* child sees the parent's writes through its own mapping */
    if (strcmp(sh, "parent-was-here") != 0) { printf("FAIL child read: '%s'\n", sh); _exit(1); }
    if (strcmp(sh + (NPAGES - 1) * 4096, "edge") != 0) { printf("FAIL child edge\n"); _exit(1); }
    /* child writes back */
    strcpy(sh, "child-was-here");
    /* private anon fork copy semantics: grandchild's copy must NOT
     * leak into the shared mapping */
    _exit(0);
  }
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { printf("FAIL child status\n"); return 1; }
  CHECK(strcmp(sh, "child-was-here") == 0, "shared read/write across fork");

  /* child unmaps; parent's mapping must stay valid */
  pid = fork();
  if (pid == 0) {
    if (munmap(sh, NPAGES * 4096) != 0) { printf("FAIL child munmap\n"); _exit(1); }
    _exit(0);
  }
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { printf("FAIL munmap child status\n"); return 1; }
  CHECK(strcmp(sh, "child-was-here") == 0, "parent survives child munmap");

  /* MAP_PRIVATE anon: copy semantics (parent's later writes invisible
   * to the child's snapshot taken at fork) */
  char *priv = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (priv == MAP_FAILED) { printf("FAIL mmap private\n"); return 1; }
  strcpy(priv, "orig");
  pid = fork();
  if (pid == 0) {
    usleep(200000); /* let the parent write after the fork */
    if (strcmp(priv, "orig") != 0) { printf("FAIL private mapping shared: '%s'\n", priv); _exit(1); }
    _exit(0);
  }
  usleep(100000);
  strcpy(priv, "parent-clobber");
  waitpid(pid, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "private anon stays private");

  /* large shared mapping: more pages than fit in one pointer page
   * (512), so the second-level dir spans several pointer pages */
  {
    enum { BIG = 600 };
    char *big = mmap(NULL, BIG * 4096, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (big == MAP_FAILED) { printf("FAIL mmap big\n"); return 1; }
    strcpy(big, "big");
    strcpy(big + 511 * 4096, "last-in-dir0");
    strcpy(big + 512 * 4096, "first-in-dir1");
    strcpy(big + (BIG - 1) * 4096, "big-edge");
    pid = fork();
    if (pid == 0) {
      if (strcmp(big, "big") != 0 || strcmp(big + 511 * 4096, "last-in-dir0") != 0 ||
          strcmp(big + 512 * 4096, "first-in-dir1") != 0 ||
          strcmp(big + (BIG - 1) * 4096, "big-edge") != 0) { printf("FAIL big child read\n"); _exit(1); }
      strcpy(big + (BIG - 1) * 4096, "child-big");
      _exit(0);
    }
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { printf("FAIL big child status\n"); return 1; }
    CHECK(strcmp(big + (BIG - 1) * 4096, "child-big") == 0, "600-page shared mapping works across dir pages");
    CHECK(munmap(big, BIG * 4096) == 0, "big munmap");
  }

  CHECK(munmap(sh, NPAGES * 4096) == 0, "final munmap");
  if (bad) { printf("SHMEM TESTS FAILED\n"); return 1; }
  printf("ALL SHMEM TESTS PASSED\n");
  return 0;
}
