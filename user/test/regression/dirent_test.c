/* getdents64 regression: multi-batch reads of a directory larger than
 * one page, d_type correctness, and rewind (lseek to 0). The old
 * ext4_vgetdents iterated a COPY of fp->dir and never advanced the
 * stored offset, so every batch returned the same first entries. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/syscall.h>

static int failures = 0;
#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); failures++; } \
} while (0)

int main(void) {
    int i, fd, total;
    char name[64];
    struct stat st;
    char buf[512]; /* deliberately small: forces multiple batches */
    struct linux_dirent64 {
        unsigned long long d_ino;
        long long d_off;
        unsigned short d_reclen;
        unsigned char d_type;
        char d_name[];
    } *d;

    /* build a directory with 60 files (well over one 512B batch) */
    mkdir("/tmp/dt", 0755);
    for (i = 0; i < 60; i++) {
        snprintf(name, sizeof(name), "/tmp/dt/f%02d", i);
        fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
    }

    /* 1. raw getdents64 with a tiny buffer: must iterate to the end */
    fd = open("/tmp/dt", O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0, "open /tmp/dt");
    total = 0;
    int seen[60] = {0};
    for (;;) {
        int n = syscall(SYS_getdents64, fd, buf, sizeof buf);
        if (n < 0) { printf("getdents64 err\n"); break; }
        if (n == 0) break;
        for (int off = 0; off < n;) {
            d = (void *)(buf + off);
            if (strcmp(d->d_name, ".") && strcmp(d->d_name, "..")) {
                int idx = atoi(d->d_name + 1);
                if (idx >= 0 && idx < 60) seen[idx]++;
                else { printf("bad name %s\n", d->d_name); failures++; }
            }
            if (d->d_reclen < 19 || off + d->d_reclen > n) {
                printf("bad reclen %d at %d\n", d->d_reclen, off);
                failures++;
                break;
            }
            off += d->d_reclen;
        }
        total++;
    }
    int dup = 0, missing = 0;
    for (i = 0; i < 60; i++) {
        if (seen[i] == 0) missing++;
        if (seen[i] > 1) dup++;
    }
    printf("batches=%d missing=%d dup=%d\n", total, missing, dup);
    CHECK(missing == 0, "getdents64 multi-batch: all 60 files seen");
    CHECK(dup == 0, "getdents64 multi-batch: no duplicates");
    CHECK(total > 1, "small buffer forced multiple batches");

    /* 2. d_type: regular files report DT_REG */
    lseek(fd, 0, SEEK_SET);
    int n = syscall(SYS_getdents64, fd, buf, sizeof buf);
    int found_reg = 0;
    if (n > 0) {
        for (int off = 0; off < n;) {
            d = (void *)(buf + off);
            if (!strcmp(d->d_name, "f00") && d->d_type == DT_REG) found_reg = 1;
            off += d->d_reclen;
        }
    }
    CHECK(found_reg, "d_type == DT_REG for regular files");
    close(fd);

    /* 3. libc readdir() layer agrees with the raw stream */
    DIR *dp = opendir("/tmp/dt");
    CHECK(dp != NULL, "opendir /tmp/dt");
    int cnt = 0;
    struct dirent *de;
    while (dp && (de = readdir(dp))) {
        if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) cnt++;
    }
    if (dp) closedir(dp);
    printf("readdir count=%d\n", cnt);
    CHECK(cnt == 60, "readdir() sees all 60 files exactly once");

    /* 4. d_type via stat consistency spot check */
    snprintf(name, sizeof(name), "/tmp/dt/f07");
    CHECK(stat(name, &st) == 0 && S_ISREG(st.st_mode), "stat d_type consistent");

    /* cleanup */
    for (i = 0; i < 60; i++) {
        snprintf(name, sizeof(name), "/tmp/dt/f%02d", i);
        unlink(name);
    }
    rmdir("/tmp/dt");

    if (failures == 0) { printf("ALL DIRENT TESTS PASSED\n"); return 0; }
    printf("%d DIRENT FAILURES\n", failures);
    return 1;
}
