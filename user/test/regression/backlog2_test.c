/* backlog-2 batch regression: readlinkat (was an empty stub returning
 * 0), /dev/zero (new device), device st_rdev encoding, unlink of
 * links==1 files (write_back refcount path in ext4_unlink). */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

int main(void) {
    /* 1. readlink on a prepared symlink (host-side `ln -s`) */
    {
        char buf[256];
        ssize_t r = readlink("/target.link", buf, sizeof buf);
        printf("readlink -> %zd errno=%d\n", r, errno);
        CHECK(r > 0, "readlink returns the target length");
        if (r > 0) {
            buf[r < 256 ? r : 255] = 0;
            printf("target: '%s'\n", buf);
            CHECK(strcmp(buf, "/hello.txt") == 0, "readlink target matches");
        }
    }

    /* 2. /dev/zero reads return zeros in any amount */
    {
        int fd = open("/dev/zero", O_RDONLY);
        CHECK(fd >= 0, "open /dev/zero");
        if (fd >= 0) {
            unsigned char buf[8192];
            ssize_t r = read(fd, buf, sizeof buf);
            int all_zero = 1;
            for (unsigned i = 0; i < (unsigned)r; i++)
                if (buf[i]) { all_zero = 0; break; }
            printf("read /dev/zero -> %zd, all_zero=%d\n", r, all_zero);
            CHECK(r == (ssize_t)sizeof buf, "/dev/zero reads full request (8192)");
            CHECK(all_zero, "/dev/zero reads are all zero bytes");
            close(fd);
        }
        /* write side drops */
        int w = open("/dev/zero", O_WRONLY);
        CHECK(w >= 0 && write(w, "xxxx", 4) == 4, "/dev/zero write is dropped, returns count");
        if (w >= 0) close(w);
    }

    /* 3. device node st_rdev encodes the right majors */
    {
        struct stat st;
        CHECK(stat("/dev/console", &st) == 0 && S_ISCHR(st.st_mode),
              "stat /dev/console is a character device");
        printf("console rdev=%lu major=%lu\n",
               (unsigned long)st.st_rdev, (unsigned long)major(st.st_rdev));
        CHECK(stat("/dev/console", &st) == 0 && major(st.st_rdev) == 1,
              "/dev/console st_rdev major == 1");
        CHECK(stat("/dev/zero", &st) == 0 && major(st.st_rdev) == 2,
              "/dev/zero st_rdev major == 2");
        CHECK(stat("/dev/null", &st) == 0 && major(st.st_rdev) == 0,
              "/dev/null st_rdev major == 0");
    }

    /* 4. unlink of a links==1 file: exercises the ext4_unlink
     * truncate branch (write_back refcount was leaked there on error) */
    {
        int ok = 1;
        for (int i = 0; i < 5; i++) {
            char n[32];
            snprintf(n, sizeof n, "/tmp/ul%d", i);
            int fd = open(n, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) { ok = 0; break; }
            write(fd, "data", 4);
            close(fd);
            if (unlink(n) != 0) { ok = 0; break; }
        }
        CHECK(ok, "create+unlink loop of fresh files succeeds");
        /* after unlinks, new file creation must still work (cache
         * bookkeeping not wedged by a leaked write-back count) */
        int fd = open("/tmp/after-ul", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        CHECK(fd >= 0, "file creation still works after unlinks");
        if (fd >= 0) { close(fd); unlink("/tmp/after-ul"); }
    }

    if (failures == 0) { printf("ALL BACKLOG2 TESTS PASSED\n"); return 0; }
    printf("%d BACKLOG2 FAILURES\n", failures);
    return 1;
}
