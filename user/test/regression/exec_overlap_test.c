/* exec overlap (OR) semantics: LOAD segments that share pages must be
 * accepted -- the shared pages are unmapped and remapped with the later
 * segment's permissions -- instead of failing with -ENOEXEC (or
 * panicking on remap). Both fixtures exit 0 from their own checks;
 * exit 1 means a check inside the ELF failed, 126 means exec rejected
 * the ELF, and a fault/kill means the wrong pages were remapped. */
#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

static int run_elf(const char *path) {
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = {(char *)path, 0};
        execve(path, argv, 0);
        _exit(126); /* exec rejected the ELF outright */
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

int main(void) {
    /* seg2 (RW) begins mid-way inside seg1's last page: the program's
     * entry lives in an untouched page and verifies the shared page
     * was remapped with seg2's permissions (data + writable) */
    CHECK(run_elf("/overlap_sane.elf") == 0,
          "boundary-page overlap: exec accepted, program runs");

    /* seg2 (RW) sits fully inside seg1's first page: only seg2's own
     * page may be remapped, the RX entry page must survive */
    CHECK(run_elf("/overlap_inside.elf") == 0,
          "fully-inside overlap: only the segment's pages remapped");

    if (failures == 0) { printf("ALL OVERLAP TESTS PASSED\n"); return 0; }
    printf("%d OVERLAP FAILURES\n", failures);
    return 1;
}
