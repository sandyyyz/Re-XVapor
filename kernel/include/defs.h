#ifndef __DEFS_H__
#define __DEFS_H__

#include "types.h"
#include "socket.h"

struct buf;
struct context;
struct pipe;
struct proc;
struct spinlock;
struct sleeplock;
struct stat;
struct tcb;
struct file;
struct timespec;

// bio.c
void            binit(void);
struct buf*     bread(uint, uint);
void            brelse(struct buf*);
int             bwrite(struct buf*);
void            bpin(struct buf*);
void            bunpin(struct buf*);
struct buf* bget(uint dev, uint blockno);

// console.c
void            consoleinit(void);
void            consoleintr(int);
void            consputc(int);

// exec.c
int execve(char *path, char **argv, char **envp);
// file.c
struct file*    filealloc(void);
void            fileclose(struct file*, int drop_ofile_cnt);
struct file*    filedup(struct file*);
/* fdtable / cwdinfo share targets (CLONE_FILES / CLONE_FS) */
struct fdtable* fdt_alloc(void);
struct fdtable* fdt_share(struct fdtable*);
void            fdt_copy(struct fdtable*, struct fdtable*);
void            fdt_put(struct fdtable*, int pid);
struct cwdinfo* fs_alloc(const char*);
struct cwdinfo* fs_share(struct cwdinfo*);
void            fs_put(struct cwdinfo*);
struct pipe; /* defined in pipe.c */
int             pipeready(struct pipe *pi, short events);
void            poll_wake(void);
void            ppollinit(void);
/* poll/epoll shared wait channel + readiness oracle (sysother.c,
 * epoll.c): every pipe/socket state change broadcasts poll_wake() on
 * ppoll_chan; sleepers poll their sets in one-tick slices */
extern struct spinlock ppoll_lock;
extern int ppoll_chan;
short           fd_revents(struct file *f, short events);
int             fdalloc(struct file *f);
void            epoll_close(struct file *f);
void            fileinit(void);
int fileread(struct file *f, int user_dst, uint64 addr, size_t n, int64_t off);
int filewrite(struct file *f, int user_src, uint64 addr, size_t n, int64_t off);

// fs.c
struct inode*   nameiparent(char*, char*);

// ramdisk.c
void            ramdiskinit(void);
void            ramdiskintr(void);
void            ramdiskrw(struct buf*);

// kalloc.c
void*           kalloc(void);
void            kfree(void *);
void            kinit(void);
void*           kzalloc(void);
void*           kmalloc(uint size);
void*           kcalloc(int n, uint size);
uint64          freemem_bytes(void);
uint64          totalram_bytes(void);
// log.c

// pipe.c
int             pipealloc(struct file**, struct file**);
struct pipe    *pipenew(void);
int             sockpairalloc(struct file**, struct file**);
int             sock_alloc(int type, struct file **fp);
int             sock_bind(struct file *f, struct ksockaddr_in *sa);
int             sock_listen(struct file *f, int backlog);
int             sock_accept(struct file *f, struct file **nfp, struct ksockaddr_in *peer);
int             sock_connect(struct file *f, struct ksockaddr_in *sa);
int             sock_getname(struct file *f, struct ksockaddr_in *sa);
int             sock_getpeer(struct file *f, struct ksockaddr_in *sa);
int             sock_sendto(struct file *f, int user_src, uint64 buf, int len, struct ksockaddr_in *to);
int             sock_recvfrom(struct file *f, int user_dst, uint64 buf, int len, struct ksockaddr_in *from);
int             sock_shutdown(struct file *f, int how);
void            sock_close(struct file *f);
int             sock_read(struct file *f, int user_dst, uint64 addr, int n);
int             sock_write(struct file *f, int user_src, uint64 addr, int n);
short           sock_ready(struct file *f, short events);
int             sock_type(struct file *f);
void            pipeclose(struct pipe*, int);
int piperead(struct pipe *pi, int user_dst, uint64 addr, int n);
int pipewrite(struct pipe *pi, int user_src, uint64 addr, int n);

// printf.c
void            printf(const char*, ...);
void            panic(const char*, ...) __attribute__((noreturn));
void            printfinit(void);

// proc.c
int             cpuid(void);
void            proc_exit(int);
int             fork(void);
int             growproc(int);
void            thread_mapstacks(pagetable_t);
pagetable_t     proc_pagetable(struct proc *);
void            proc_freepagetable(pagetable_t pagetable, uint64 sz, int unmmap_ttf);
int proc_kill(int pid, sig_t sig);
int             proc_killed(struct proc*);
void            proc_setkilled(struct proc*);
struct cpu*     mycpu(void);
struct cpu*     getmycpu(void);
struct proc*    myproc();
void            procinit(void);
int do_clone(int flags, uint64 stack, uint64 ptid, uint64 tls, uint64 ctid);
// void            scheduler(void) __attribute__((noreturn));
// void            sched(void);
void            thread_scheduler(void) __attribute__((noreturn));
void            thread_sched(void);
int thread_killed(struct tcb *t);

// void            sleep(void*, struct spinlock*);
void            userinit(void);
int             wait_one(uint64);
// void            wakeup(void*);
// void            yield(void);
int             either_copyout(int user_dst, uint64 dst, void *src, uint64 len);
int             either_copyin(void *dst, int user_src, uint64 src, uint64 len);
void            procdump(void);
int wait4(pid_t pid, uint64 pstatus, int options);
pid_t waitpid(pid_t pid, uint64 wstatus, int options);

void thread_sleep(void *chan, struct spinlock *lk, __nullable const struct timespec *timeout);
void thread_wakeup_chan(void *chan);
void thread_yield(void);

// swtch.S
// push a1, push a0
void            swtch(struct context*, struct context*);
void            fpu_save(struct context*);

// spinlock.c
void            acquire(struct spinlock*);
int             holding(struct spinlock*);
void            initlock(struct spinlock*, char*);
void            release(struct spinlock*);
void            push_off(void);
void            pop_off(void);

// sleeplock.c
void            acquiresleep(struct sleeplock*);
void            releasesleep(struct sleeplock*);
int             holdingsleep(struct sleeplock*);
void            initsleeplock(struct sleeplock*, char*);

// string.c
void* memcpy(void *dst, const void *src, uint n);
int             memcmp(const void*, const void*, uint);
void*           memmove(void*, const void*, uint);
void*           memset(void*, int, uint);
char*           safestrcpy(char*, const char*, int);
int             strlen(const char*);
int             strncmp(const char*, const char*, uint);
char*           strncpy(char*, const char*, int);
int strcmp(const char *p, const char *q);
char * strcpy(char *s, const char *t);
int substr_cmp(const char *p, const char *q);

// syscall.c
void            arglong(int, long*);
void argulong(int n, unsigned long *lip);
void            argint(int, int*);
int             argstr(int, char*, int);
void arguint32(int n, uint32 *lip);
void arguint64(int n, uint64 *lip);
void            argaddr(int, uint64 *);
int             fetchstr(uint64, char*, int);
int             fetchaddr(uint64, uint64*);
void            syscall();

int argfd(int n, int *pfd, struct file **pf);
// trap.c
extern uint     ticks;
void            trapinit(void);
void            trapinithart(void);
extern struct spinlock tickslock;
void            usertrapret(void);

// uart.c
void            uartinit(void);
void            uartintr(void);
void            uartputc(int);
void            uartputc_sync(int);
int             uartgetc(void);

// vm.c
void            kvminit(void);
void            kvminithart(void);
void            kvmmap(pagetable_t, uint64, uint64, uint64, int);
int mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm);
pagetable_t     uvmcreate(void);
void            uvmfirst(pagetable_t, uchar *, uint);
uint64          uvmalloc(pagetable_t, uint64, uint64, int);
uint64          uvmdealloc(pagetable_t, uint64, uint64);
int             uvmcopy(pagetable_t, pagetable_t, uint64);
void            uvmfree(pagetable_t, uint64);
void            uvmunmap(pagetable_t, uint64, uint64, int);
void            uvmclear(pagetable_t, uint64);
pte_t *         walk(pagetable_t, uint64, int);
uint64          walkaddr(pagetable_t, uint64);
int             resolve_user_fault(uint64 va, int cause);
int             copyout(pagetable_t, uint64, char *, uint64);
int             copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len);
int             copyinstr(pagetable_t, char *, uint64, uint64);
// plic.c
void            plicinit(void);
void            plicinithart(void);
int             plic_claim(void);
void            plic_complete(int);

// virtio_disk.c
void            virtio_disk_init(int unit);
int             virtio_unit_of_dev(uint dev);
int             virtio_disk_rw(struct buf *, int);
int             virtio_disk_rw_bufs(struct buf *bufs[], int n, int write);
void            virtio_disk_intr(void);

uint64 generic_open(char *path, int flags, int omode);

// number of elements in fixed-size array
#define NELEM(x) (sizeof(x)/sizeof((x)[0]))
#define ADDR2N(x) ((uint64)(x))

#endif // __DEFS_H__
int             randkernel(void);
