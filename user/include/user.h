#ifndef __USER_H
#define __USER_H

#include "types.h"
#include "../../kernel/include/signal.h"
// just support 64 signals at most right now

struct stat;
struct tms;
struct utsname;
struct timespec;
// system calls
int fork(void);
int exit(int) __attribute__((noreturn));
#define WNOHANG 0x00000001
int wait(int*);
int pipe(int*);
int write(int, const void*, int);
int read(int, void*, int);
int close(int);
int kill(int pid, sig_t sig);
int execve(char *path, char **argv, char **envp);
int open(const char* path, int flags, int omode);
int unlink(const char*);
int fstat(int fd, struct stat*);
int link(const char*, const char*);
int mkdir(const char*, mode_t mode);
int chdir(const char*);
int dup(int);
int getpid(void);
char* sbrk(int);
char* brk(uint64);
int sleep(int);
int uptime(void);
int nanosleep(struct timespec *req, struct timespec *rem);
uint64 mmap(uint64 addr, uint64 length, uint64 prot, uint64 flags, uint64 fd, uint64 offset);
int munmap(uint64 addr, int len);
int dev(int, short, short);
// proc related
int wait4(pid_t pid, uint64 status, int options);

// other syscall
_clock_t times(struct tms *mytime);
int uname(struct utsname *uts);
int sched_yield(void);
int gettimeofday(struct timespec *ts, void *tz);
// ulib.c
int stat(const char*, struct stat*);
char* strcpy(char*, const char*);
void *memmove(void*, const void*, uint);
char* strchr(const char*, char c);
int strcmp(const char*, const char*);
void fprintf(int, const char*, ...);
void printf(const char*, ...);
char* gets(char*, int max);
int strlen(const char*);
void* memset(void*, int, uint);
void* malloc(uint);
void free(void*);
int atoi(const char*);
int memcmp(const void *, const void *, uint);
void *memcpy(void *, const void *, uint);

int openat(int dirfd, const char *pathname, int flags, int mode);
int readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsiz);
int fstatat(int dirfd, const char *pathname, struct stat *buf,int flags);
int mknod(const char *pathname, mode_t mode, dev_t dev);

int rt_sigprocmask(int how, const sigset_t *set, sigset_t *oldset, size_t sigsetsize);
int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact);
int reboot(int magic1, int magic2, int cmd);
#endif