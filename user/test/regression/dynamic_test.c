/* Dynamic-linking regression: run as a glibc dynamically-linked PIE
 * binary (built WITHOUT -static by run-regression.sh). Exercises the
 * exec PT_INTERP path, ld.so's MAP_FIXED DSO mapping, lazy exec page
 * faults into the text segment, libm, malloc, and auxv-derived
 * glibc startup state. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <sys/auxv.h>
#include <sys/wait.h>

static int fails = 0;
#define CHECK(cond, name) do { \
    if (cond) { printf("[PASS] %s\n", name); } \
    else { printf("[FAIL] %s\n", name); fails++; } \
} while (0)

int main(int argc, char **argv, char **envp)
{
    /* 1. we are dynamic at all: AT_BASE points at the ld.so mapping */
    unsigned long at_base = getauxval(AT_BASE);
    CHECK(at_base != 0, "auxv AT_BASE present (dynamic loader mapped)");

    /* 2. glibc started: AT_RANDOM-derived canary exists (stack protector
     *    would have crashed before main if the auxv were broken) */
    CHECK(getauxval(AT_PAGESZ) == 4096, "AT_PAGESZ == 4096");

    /* 3. libm call from a separate DSO (lazy exec-fault into its text) */
    volatile double x = 2.0;
    CHECK(sqrt(x) == 1.4142135623730951, "libm sqrt from DSO");

    /* 4. printf float formatting (FPU state) */
    char buf[64];
    snprintf(buf, sizeof(buf), "%.3f", 3.14159 * 2.0);
    CHECK(strcmp(buf, "6.283") == 0, "snprintf float formatting");

    /* 5. malloc/free (glibc brk or mmap arena) */
    char *p = malloc(1 << 20);
    CHECK(p != NULL, "malloc 1MB");
    memset(p, 0x5a, 1 << 20);
    CHECK(p[12345] == 0x5a && p[(1 << 20) - 1] == 0x5a, "malloc contents");
    free(p);

    /* 6. argv/envp plumbing */
    CHECK(argc >= 1 && argv[0] != NULL, "argv[0] present");
    CHECK(envp != NULL && envp[0] != NULL, "envp present");

    /* 7. fork+exec of ANOTHER dynamic binary re-runs the whole path
     *    (the harness injects this test at /dynamic_test) */
    if (argc == 2 && strcmp(argv[1], "child") == 0)
        return 42;
    {
        int status = -1;
        pid_t pid = fork();
        if (pid == 0) {
            char *av[] = { "/dynamic_test", "child", NULL };
            char *ev[] = { "DYNAMIC_TEST=child", NULL };
            _exit(execve("/dynamic_test", av, ev) < 0 ? 1 : 0);
        }
        CHECK(wait(&status) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 42,
              "fork+exec of a dynamic binary");
    }

    if (fails == 0) {
        printf("ALL DYNAMIC TESTS PASSED\n");
        return 0;
    }
    printf("DYNAMIC TESTS FAILED: %d\n", fails);
    return 1;
}
