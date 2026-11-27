/* madvise_test: MADV_DONTNEED discards the range's pages, and the
 * next access refaults them (b21).
 *
 *  - anonymous memory: the refaulted pages read as ZEROS (the old
 *    contents are gone) and the mapping stays usable.
 *  - a MAP_PRIVATE file mapping: the private modifications are
 *    discarded -- the refaulted page shows the FILE's content.
 *  - MADV_WILLNEED prefaults a file mapping: the read content is
 *    correct without an explicit fault.
 *  - error paths: an unmapped range is ENOMEM, a bad advice value,
 *    an unaligned address and a zero length are EINVAL.
 *
 * gcc -static is fine: no dynamic loader involvement.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#define CHECK(cond, msg) do {                                   \
        if (cond) { printf("[PASS] %s\n", msg); }              \
        else      { printf("[FAIL] %s\n", msg); failures++; }  \
    } while (0)

static int failures = 0;

int main(void)
{
    unsigned char *m;
    long r;

    /* ---- MADV_DONTNEED on anonymous memory: zeros after refault */

    m = mmap(NULL, 8192, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(m != MAP_FAILED, "anon mmap");

    if (m != MAP_FAILED) {
        memset(m, 0xAA, 8192);
        CHECK(m[0] == 0xAA && m[8191] == 0xAA, "pattern written");

        r = madvise(m, 8192, MADV_DONTNEED);
        CHECK(r == 0, "madvise(MADV_DONTNEED) returns 0");

        /* the refaulted pages must read as zeros, and the mapping
         * must still work (no SIGSEGV): a fresh write sticks */
        CHECK(m[0] == 0 && m[4096] == 0 && m[8191] == 0,
              "anon pages read as zeros after DONTNEED");
        m[100] = 0x42;
        CHECK(m[100] == 0x42, "mapping still writable after DONTNEED");

        munmap(m, 8192);
    }

    /* ---- MADV_DONTNEED on a MAP_PRIVATE file mapping: private
     *      modifications are discarded, the FILE content returns */

    {
        int fd = open("/hello.txt", O_RDONLY);
        CHECK(fd >= 0, "open /hello.txt");

        if (fd >= 0) {
            char orig[32], buf[32];
            m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE, fd, 0);
            CHECK(m != MAP_FAILED, "private mmap of /hello.txt");

            if (m != MAP_FAILED) {
                strncpy(orig, (char *)m, 31);
                orig[31] = 0;
                CHECK(strncmp(orig, "hello", 5) == 0,
                      "mapped file content readable");

                m[0] = 'X';            /* a private modification */
                CHECK(m[0] == 'X', "private write sticks (COW page)");

                r = madvise(m, 4096, MADV_DONTNEED);
                CHECK(r == 0, "madvise(DONTNEED) on the file mapping");

                strncpy(buf, (char *)m, 31);
                buf[31] = 0;
                CHECK(strncmp(buf, orig, 31) == 0,
                      "private modification discarded, file content back");
                munmap(m, 4096);
            }
            close(fd);
        }
    }

    /* ---- MADV_WILLNEED prefaults a file mapping */

    {
        int fd = open("/hello.txt", O_RDONLY);
        CHECK(fd >= 0, "reopen /hello.txt");

        if (fd >= 0) {
            m = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
            CHECK(m != MAP_FAILED, "read-only mmap for WILLNEED");

            if (m != MAP_FAILED) {
                r = madvise(m, 4096, MADV_WILLNEED);
                CHECK(r == 0, "madvise(MADV_WILLNEED) returns 0");
                CHECK(strncmp((char *)m, "hello", 5) == 0,
                      "prefaulted file mapping reads the content");
                munmap(m, 4096);
            }
            close(fd);
        }
    }

    /* ---- error paths */

    {
        m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m != MAP_FAILED) {
            munmap(m, 4096);

            errno = 0;
            r = madvise(m, 4096, MADV_DONTNEED);
            CHECK(r == -1 && errno == ENOMEM,
                  "unmapped range returns ENOMEM");
        }

        m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m != MAP_FAILED) {
            errno = 0;
            r = madvise(m, 4096, 999);
            CHECK(r == -1 && errno == EINVAL,
                  "bad advice returns EINVAL");

            errno = 0;
            r = madvise(m + 1, 4096, MADV_DONTNEED);
            CHECK(r == -1 && errno == EINVAL,
                  "unaligned address returns EINVAL");

            errno = 0;
            r = madvise(m, 0, MADV_DONTNEED);
            CHECK(r == -1 && errno == EINVAL,
                  "zero length returns EINVAL");

            /* the no-op hints succeed on a mapped range */
            r = madvise(m, 4096, MADV_NORMAL);
            CHECK(r == 0, "MADV_NORMAL accepted as a no-op");
            r = madvise(m, 4096, MADV_SEQUENTIAL);
            CHECK(r == 0, "MADV_SEQUENTIAL accepted as a no-op");

            munmap(m, 4096);
        }
    }

    if (failures == 0)
        printf("ALL MADVISE TESTS PASSED\n");
    else
        printf("%d MADVISE FAILURES\n", failures);
    return failures ? 1 : 0;
}
