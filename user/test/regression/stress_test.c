/* stress: parallel mixed workload to exercise cross-CPU contention on
 * the scheduler, slab/page allocators, pid bitmap, file table, bcache
 * and the ext4 global lock. N children run a mixed workload
 * concurrently (2 CPUs); the parent reaps all of them and verifies
 * every child succeeded. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define NCHILD 8
#define NLOOP 30

static int child_work(int id) {
    char path[64];
    unsigned seed = id * 7919 + 1;
    for (int i = 0; i < NLOOP; i++) {
        /* 1. allocator churn: mmap + touch + fork-less write + munmap */
        unsigned char *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        if (m == MAP_FAILED) return 1;
        m[0] = i; m[4095] = id;
        munmap(m, 4096);

        /* 2. file churn: create/write/read/unlink under the global
         * ext4 lock from several CPUs at once */
        snprintf(path, sizeof(path), "/tmp/stress_%d_%d", id, i);
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return 2;
        char buf[64];
        snprintf(buf, sizeof(buf), "stress %d %d", id, i);
        if (write(fd, buf, strlen(buf)) < 0) { close(fd); return 3; }
        close(fd);
        fd = open(path, O_RDONLY);
        if (fd < 0) return 4;
        char rbuf[64];
        int n = read(fd, rbuf, sizeof(rbuf) - 1);
        close(fd);
        if (n != (int)strlen(buf) || memcmp(buf, rbuf, n) != 0) return 5;
        if (unlink(path) != 0) return 6;

        /* 3. cpu burn: pseudo-random arithmetic (rd also mixes in a
         * cheap clock so harts interleave) */
        unsigned rd = seed + i;
        for (int j = 0; j < 20000; j++) {
            rd = rd * 1103515245 + 12345;
        }
        seed = rd;

        /* 4. a short sleep now and then puts this child through the
         * timer/tick wakeup path while siblings run elsewhere */
        if (i % 10 == 0) usleep(2000);
    }
    return 0;
}

int main(void) {
    pid_t pids[NCHILD];
    int i, failures = 0;

    for (i = 0; i < NCHILD; i++) {
        pid_t pid = fork();
        if (pid == 0)
            _exit(child_work(i) & 0xff);
        if (pid < 0) { printf("[FAIL] fork %d: errno %d\n", i, errno); failures++; }
        pids[i] = pid;
    }
    /* all children run CONCURRENTLY on 2 CPUs: reap out of order */
    for (i = 0; i < NCHILD; i++) {
        int st = 0;
        if (pids[i] > 0) {
            if (waitpid(pids[i], &st, 0) != pids[i]) {
                printf("[FAIL] waitpid %d\n", i); failures++;
            } else if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                printf("[FAIL] child %d st=%d\n", i, st); failures++;
            }
        }
    }
    if (failures == 0) { printf("ALL STRESS TESTS PASSED\n"); return 0; }
    printf("%d STRESS FAILURES\n", failures);
    return 1;
}
