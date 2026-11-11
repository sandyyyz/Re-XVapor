/* iovec (readv/writev) regression: the loops used 'vec[i]' together
 * with 'vec++', reading/writing every OTHER iovec and running off the
 * end of the array into adjacent kernel heap. */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/uio.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

int main(void) {
    char buf0[16], buf1[16], buf2[16], buf3[16];
    struct iovec iov[4];
    int fd, r;

    /* writev: 4 iovecs, all must land in the file in order */
    fd = open("/tmp/iovtest", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0, "open /tmp/iovtest for writev");
    if (fd < 0) return 1;

    strcpy(buf0, "AA"); strcpy(buf1, "BB"); strcpy(buf2, "CC"); strcpy(buf3, "DD");
    iov[0].iov_base = buf0; iov[0].iov_len = 2;
    iov[1].iov_base = buf1; iov[1].iov_len = 2;
    iov[2].iov_base = buf2; iov[2].iov_len = 2;
    iov[3].iov_base = buf3; iov[3].iov_len = 2;
    r = writev(fd, iov, 4);
    printf("writev 4x2 -> %d errno=%d\n", r, errno);
    CHECK(r == 8, "writev writes all 4 iovecs");
    close(fd);

    /* readv: the file must contain AABBCCDD, all 4 buffers filled */
    fd = open("/tmp/iovtest", O_RDONLY);
    memset(buf0, 0, sizeof(buf0));
    memset(buf1, 0, sizeof(buf1));
    memset(buf2, 0, sizeof(buf2));
    memset(buf3, 0, sizeof(buf3));
    iov[0].iov_base = buf0; iov[0].iov_len = 2;
    iov[1].iov_base = buf1; iov[1].iov_len = 2;
    iov[2].iov_base = buf2; iov[2].iov_len = 2;
    iov[3].iov_base = buf3; iov[3].iov_len = 2;
    r = readv(fd, iov, 4);
    printf("readv 4x2 -> %d, got %.2s %.2s %.2s %.2s\n", r, buf0, buf1, buf2, buf3);
    CHECK(r == 8, "readv reads all 4 iovecs");
    CHECK(strcmp(buf0, "AA") == 0 && strcmp(buf1, "BB") == 0 &&
          strcmp(buf2, "CC") == 0 && strcmp(buf3, "DD") == 0,
          "readv fills every buffer with the right bytes");
    close(fd);

    if (failures == 0) { printf("ALL IOVEC TESTS PASSED\n"); return 0; }
    printf("%d IOVEC FAILURES\n", failures);
    return 1;
}
