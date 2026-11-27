#include "types.h"
#include "defs.h"
#include "fcntl.h" 
#include "file.h"
#include "proc.h"
#include "debug.h"
#include "errno.h"
#include "signal.h"
#include "thread.h"
#include "param.h"
#include "timer.h"

int getfd(struct file *f) {
    int fd;
    struct proc *p = myproc();
    for (fd = 0; fd < NOFILE; fd++) {
        if (p->fdt->ofile[fd] == f) {
            return fd;
        }
    }
    return -1;
}
int setfd(struct file *f, int fd) {
    struct proc *p = myproc();
    if (fd < 0 || fd >= NOFILE) {
        return -1;
    }
    if (p->fdt->ofile[fd] != 0) {
        return -1;
    }
    p->fdt->ofile[fd] = f;
    return 0;
}

/**
 * @brief allocate a file descriptor larger than or equal to the dmd for a file
 * 
 * @param f file 
 * @param dmd demanded file descriptor
 * @return file descriptor, -1 if failed
 */
int fdalloc_lteq(struct file *f, int dmd) {
    int fd;
    struct proc *p = myproc();
    if(dmd < 0 || dmd >= NOFILE) {
        return -1;
    }
    if(is_exc_rcfile(p)) {
        Warn("fdalloc_lteq: too many open files, ofile_cnt %d, rlim %d", p->fdt->cnt, p->rlim[RLIMIT_NOFILE].rlim_cur);
        return -EMFILE; // Too many open files
    }
    for (fd = dmd; fd < NOFILE; fd++) {
        if (p->fdt->ofile[fd] == 0) {
            p->fdt->ofile[fd] = f;
            p->fdt->cnt++;
            return fd;
        }
    }
    return -1;
}

int do_fcntl(struct file *f, int cmd, uint64 arg) {
    int ret = 0;
    switch (cmd) {
        case F_DUPFD:
            if((ret = fdalloc_lteq(f, arg)) < 0)
                return ret;
            filedup(f);
            break;
        case F_GETFD:
            ret = getfd(f);
            break;
        case F_SETFD:
            if(setfd(f, arg) < 0) {
                ret = -1;
            }
            else {
                ret = 0;
            }
            break;
        case F_GETFL:
            ret = f->flags;
            break;
        case F_SETFL:
            f->flags = arg;
            break;
        case F_DUPFD_CLOEXEC:
            if((ret = fdalloc_lteq(f, arg)) < 0)
                return ret;
            filedup(f);
            // f->flags |= O_CLOEXEC; // set close on exec flag
            break;
        case F_GETLK:
        case F_SETLK:
        case F_SETLKW:
            return do_record_fcntl(f, cmd, arg);

        default:
            printf("do_fcntl: unknown command %d\n", cmd);
            ret = -1;
    }
    return ret;
}

/* ================= POSIX record locks =================
 * A registry of per-(pid, file) byte-range locks. The file's
 * identity is its full path (there is no inode object layer: two
 * open()s of the same path yield different struct file). Known
 * deviations from POSIX, all fine for a teaching kernel and the
 * lmbench lat_fcntl use:
 *   - locks do not split/merge: re-locking or unlocking a range
 *     removes every own lock that overlaps it
 *   - l_whence must be SEEK_SET (SEEK_CUR/SEEK_END need file size)
 *   - hard links to the same inode lock independently
 * Locks are dropped when the process closes any fd of the file
 * (sys_close) or exits (proc_exit's ofile loop). F_SETLKW sleeps
 * in one-tick slices (backstop: a signal wakes the waiter immediately). */

struct filelock {
    struct list_head list;
    pid_t pid;
    char path[MAXPATH];
    int type;               /* F_RDLCK / F_WRLCK */
    uint64 start, end;      /* byte range, end == (uint64)-1 = to EOF */
};

static struct spinlock fcntl_locks_lock;
static struct list_head fcntl_locks;
static int fcntl_locks_inited;

static void fcntl_locks_init(void)
{
    if (fcntl_locks_inited)
        return;
    initlock(&fcntl_locks_lock, "fcntl_locks");
    INIT_LIST_HEAD(&fcntl_locks);
    fcntl_locks_inited = 1;
}

static int range_overlap(uint64 s1, uint64 e1, uint64 s2, uint64 e2)
{
    return s1 < e2 && s2 < e1;
}

/* first lock of ANOTHER pid conflicting with [start, end); NULL if
 * none. Caller holds fcntl_locks_lock */
static struct filelock *
find_conflict(pid_t pid, const char *path, int type, uint64 start, uint64 end)
{
    struct filelock *l;
    list_for_each_entry(l, &fcntl_locks, list) {
        if (l->pid == pid)
            continue;
        if (strncmp(l->path, path, MAXPATH) != 0)
            continue;
        if (!range_overlap(l->start, l->end, start, end))
            continue;
        if (type == F_WRLCK || l->type == F_WRLCK)
            return l;
    }
    return 0;
}

/* POSIX interval surgery on the caller's own locks on path: carve
 * [start, end) out of every own overlapping lock, keeping up to two
 * residual pieces per lock (split). Returns 1 if any lock went away
 * (waiters might proceed). Caller holds fcntl_locks_lock */
static int carve_own_locks(pid_t pid, const char *path, uint64 start, uint64 end)
{
    struct filelock *l, *tmp;
    int dropped = 0;

    list_for_each_entry_safe(l, tmp, &fcntl_locks, list) {
        if (l->pid != pid || strncmp(l->path, path, MAXPATH) != 0)
            continue;
        if (!range_overlap(l->start, l->end, start, end))
            continue;
        /* residual pieces of l minus [start, end) */
        if (l->start < start) {          /* [l->start, start) */
            struct filelock *r = kmalloc(sizeof(*r));
            if (r) {
                *r = *l;
                r->end = start;
                list_add_tail(&r->list, &fcntl_locks);
            }
        }
        if (l->end > end) {              /* [end, l->end) */
            struct filelock *r = kmalloc(sizeof(*r));
            if (r) {
                *r = *l;
                r->start = end;
                list_add_tail(&r->list, &fcntl_locks);
            }
        }
        list_del_reinit(&l->list);
        kfree(l);
        dropped = 1;
    }
    return dropped;
}

/* coalesce [start, end) with the caller's adjacent own locks of the
 * same type on path (POSIX merge: byte-adjacent regions of one
 * process form a single lock). Overlap is impossible (carved away
 * first); end is exclusive and (uint64)-1 means to-EOF, which
 * compares as the largest value. Caller holds fcntl_locks_lock */
static void merge_own_locks(pid_t pid, const char *path, int type,
                            uint64 *start, uint64 *end)
{
    struct filelock *l, *tmp;

    list_for_each_entry_safe(l, tmp, &fcntl_locks, list) {
        if (l->pid != pid || l->type != type ||
            strncmp(l->path, path, MAXPATH) != 0)
            continue;
        if (l->end >= *start && l->start <= *end) {
            if (l->start < *start)
                *start = l->start;
            if (l->end > *end)
                *end = l->end;
            list_del_reinit(&l->list);
            kfree(l);
        }
    }
}

/* F_SETLK body. Returns 0, -EAGAIN (conflict), -EINVAL, -ENOMEM. */
static int set_record_lock(struct file *f, struct flock *fl, int wait)
{
    struct proc *p = myproc();
    struct tcb *t = mythread();
    struct filelock *l, *c;
    uint64 start, end;
    int r;

    /* resolve whence (SEEK_SET/CUR/END) and length (0 = to EOF,
     * negative = range [start+len, start)) to absolute [start, end) */
    {
        struct kstat ks;
        uint64 base;

        switch (fl->l_whence) {
        case SEEK_SET:
            base = 0;
            break;
        case SEEK_CUR:
            base = (uint64)f->fpos;
            break;
        case SEEK_END:
            if (f->type != FD_INODE || generic_fstat(f->info.path, &ks) != 0)
                return -EINVAL;
            base = (uint64)ks.st_size;
            break;
        default:
            return -EINVAL;
        }
        {
            int64_t abs = (int64_t)base + fl->l_start;
            if (abs < 0)
                return -EINVAL; /* before start of file */
            start = (uint64)abs;
            if (fl->l_len == 0) {
                end = (uint64)-1; /* to EOF */
            } else if (fl->l_len < 0) {
                int64_t lo = abs + fl->l_len;
                if (lo < 0)
                    return -EINVAL;
                start = (uint64)lo;
                end = (uint64)abs;
            } else {
                end = start + (uint64)fl->l_len;
                if (end < start)
                    end = (uint64)-1; /* overflow: to EOF */
            }
        }
    }

    if (fl->l_type == F_RDLCK && !IS_READABLE(f->flags))
        return -EBADF;
    if (fl->l_type == F_WRLCK && !IS_WRITABLE(f->flags))
        return -EBADF;
    if (fl->l_type != F_RDLCK && fl->l_type != F_WRLCK && fl->l_type != F_UNLCK)
        return -EINVAL;

    for (;;) {
        r = 0;
        acquire(&fcntl_locks_lock);
        if (fl->l_type == F_UNLCK) {
            if (carve_own_locks(p->pid, f->info.path, start, end)) {
                release(&fcntl_locks_lock);
                thread_wakeup_chan((void *)&fcntl_locks);
            } else {
                release(&fcntl_locks_lock);
            }
            break;
        }
        if ((c = find_conflict(p->pid, f->info.path, fl->l_type, start, end)) != 0) {
            release(&fcntl_locks_lock);
            if (!wait)
                return -EAGAIN;
            if (signal_intr_pending(t))
                return -EINTR;
            {
                struct timespec one_tick = {.tv_sec = 0, .tv_nsec = 1000000000 / TICKS_PER_SECOND};
                acquire(&fcntl_locks_lock);
                thread_sleep((void *)&fcntl_locks, &fcntl_locks_lock, &one_tick);
                release(&fcntl_locks_lock);
            }
            continue;
        }
        /* POSIX semantics: carve [start, end) out of our own locks
         * (split), coalesce with adjacent same-type locks (merge),
         * then add the resulting single lock */
        carve_own_locks(p->pid, f->info.path, start, end);
        merge_own_locks(p->pid, f->info.path, fl->l_type, &start, &end);
        if ((l = kmalloc(sizeof(*l))) == 0) {
            release(&fcntl_locks_lock);
            return -ENOMEM;
        }
        l->pid = p->pid;
        strncpy(l->path, f->info.path, MAXPATH - 1);
        l->path[MAXPATH - 1] = '\0';
        l->type = fl->l_type;
        l->start = start;
        l->end = end;
        list_add_tail(&l->list, &fcntl_locks);
        release(&fcntl_locks_lock);
        break;
    }
    return r;
}

/* POSIX: a process's locks on a file die when it closes ANY fd of
 * that file (also called from proc_exit's ofile loop). */
int fcntl_release_locks(pid_t pid, const char *path)
{
    int dropped;

    if (!fcntl_locks_inited)
        return 0;
    acquire(&fcntl_locks_lock);
    dropped = carve_own_locks(pid, path, 0, (uint64)-1);
    release(&fcntl_locks_lock);
    if (dropped)
        thread_wakeup_chan((void *)&fcntl_locks);
    return 0;
}

int do_record_fcntl(struct file *f, int cmd, uint64 arg)
{
    struct proc *p = myproc();
    struct flock fl, out;
    struct filelock *l;

    fcntl_locks_init();

    if (cmd == F_GETLK) {
        if (copyin(p->mm->pagetable, (char *)&fl, arg, sizeof(fl)) < 0)
            return -EFAULT;
        if (fl.l_type != F_RDLCK && fl.l_type != F_WRLCK)
            return -EINVAL;
        uint64 start, end;
        {
            struct kstat ks;
            uint64 base;

            switch (fl.l_whence) {
            case SEEK_SET:
                base = 0;
                break;
            case SEEK_CUR:
                base = (uint64)f->fpos;
                break;
            case SEEK_END:
                if (f->type != FD_INODE || generic_fstat(f->info.path, &ks) != 0)
                    return -EINVAL;
                base = (uint64)ks.st_size;
                break;
            default:
                return -EINVAL;
            }
            {
                int64_t abs = (int64_t)base + fl.l_start;
                if (abs < 0)
                    return -EINVAL;
                start = (uint64)abs;
                if (fl.l_len == 0) {
                    end = (uint64)-1;
                } else if (fl.l_len < 0) {
                    int64_t lo = abs + fl.l_len;
                    if (lo < 0)
                        return -EINVAL;
                    start = (uint64)lo;
                    end = (uint64)abs;
                } else {
                    end = start + (uint64)fl.l_len;
                    if (end < start)
                        end = (uint64)-1;
                }
            }
        }
        acquire(&fcntl_locks_lock);
        l = find_conflict(p->pid, f->info.path, fl.l_type, start, end);
        if (l) {
            out = fl;
            out.l_type = l->type;
            out.l_start = (int64_t)l->start;
            out.l_len = l->end == (uint64)-1 ? 0 : (int64_t)(l->end - l->start);
            out.l_pid = l->pid;
        } else {
            out = fl;
            out.l_type = F_UNLCK;
            out.l_pid = 0;
        }
        release(&fcntl_locks_lock);
        if (copyout(p->mm->pagetable, arg, (char *)&out, sizeof(out)) < 0)
            return -EFAULT;
        return 0;
    }

    /* F_SETLK / F_SETLKW */
    if (copyin(p->mm->pagetable, (char *)&fl, arg, sizeof(fl)) < 0)
        return -EFAULT;
    return set_record_lock(f, &fl, cmd == F_SETLKW);
}
