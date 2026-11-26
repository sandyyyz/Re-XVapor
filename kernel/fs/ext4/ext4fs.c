#include "types.h"
#include "arch.h"   /* arch_clock (b10-6: was riscv's rdtime) */
#include "vfs.h"
#include "ext4_errno.h"
#include "vfs.h"
#include "blockdev.h"
#include "ext4.h"
#include "proc.h"
#include "ext4fs.h"
#include "list.h"
#include "debug.h"
#include "ext4_inode.h"
#include "ext4_fs.h"
#include "ext4.h"
#include "dirent.h"
#include "stat.h"
#include "iovec.h"
#include "fcntl.h"
#include "timer.h"
#include "arch.h"
#include "ext4_super.h"

int ext4_vfopen(struct file *fp, const char *path, int flags);
int ext4_vmknod(const char *pathname, mode_t mode, dev_t dev);
int ext4_vcleansf(struct file *fp);
int ext4_vmkdir(const char *pathname, mode_t mode);
int ext4_vgetdents(struct file *fp, struct linux_dirent64 *dirp, int count);
int ext4_vstatfs(struct vfs_filesystem *fs, struct statfs *buf);

/* lwext4 is not thread-safe by itself: it expects the OS glue to provide
 * a per-mount-point lock (see EXT4_MP_LOCK in ext4.c). Without it, every
 * public lwext4 call runs unlocked and concurrent file operations corrupt
 * the block cache / journal state. The lock must be a sleeplock because it
 * is held across block I/O. */
static struct sleeplock ext4_mp_slock;

static void ext4_mp_lock_impl(void) {
    acquiresleep(&ext4_mp_slock);
}

static void ext4_mp_unlock_impl(void) {
    releasesleep(&ext4_mp_slock);
}

static const struct ext4_lock ext4_mp_locks = {
    .lock = ext4_mp_lock_impl,
    .unlock = ext4_mp_unlock_impl,
};

struct {
    struct ext4_mfile fpool[NFILE];
    spinlock_t lock;
} ext4_fpool;

struct file_ops ext4_file_ops = {
    .read = ext4_vfread,
    .write = ext4_vwrite,
    .open = ext4_vfopen,
    .close = ext4_vfclose,
    .cleansf = ext4_vcleansf,
    .getdents = ext4_vgetdents,
    .writev = ext4_vwritev,
    .lseek = ext4_vlseek,
};

struct fs_ops ext4_fs_ops = {
    .mknod = ext4_vmknod,
    .mkdir = ext4_vmkdir,
    .fstat = ext4_vstat,
    .isdir = ext4_visdir,
    .link = ext4_vlink,
    .unlink = ext4_vunlink,
    .faccess = ext4_vfaccess,
    .utimens = ext4_vutimens,
    .statfs = ext4_vstatfs,
    .rename = ext4_vfrename,
};

struct vfs_filesystem ext4_fs = {
    .type = VFS_TYPE_EXT4,
    .fops = &ext4_file_ops,
    .fsops = &ext4_fs_ops,
};


/* Read a symlink's target. lwext4's ext4_readlink() feeds the inode
 * through ext4_fread(), which walks the extent tree - but FAST
 * symlinks (target <= 60 bytes) store the target string inline in
 * i_block, which fread would misread as block pointers (observed:
 * the whole syscall hung). Handle fast symlinks directly and only
 * fall back to fread for slow (extent-based) symlinks. */
int ext4_vreadlink(const char *path, char *buf, size_t bufsize, size_t *rcnt) {
    struct ext4_inode inode;
    struct ext4_sblock *sb = NULL;
    uint32_t ino = 0;
    uint64_t sz;

    if(ext4_raw_inode_fill(path, &ino, &inode) != EOK)
        return EINVAL;
    if(ext4_get_sblock(path, &sb) != EOK)
        return EINVAL;

    sz = ext4_inode_get_size(sb, &inode);
    if (sz <= sizeof(inode.blocks) &&
        !(inode.flags & EXT4_INODE_FLAG_EXTENTS)) {
        /* fast symlink: target bytes live in inode.blocks */
        size_t n = sz < bufsize ? sz : bufsize;
        memmove(buf, inode.blocks, n);
        *rcnt = n;
        return EOK;
    }
    /* slow symlink: the target is in a data block, fread is safe */
    return ext4_readlink(path, buf, bufsize, rcnt);
}

/* The kernel stores device ids with the major in bits 16-31
 * (kernel/include/file.h major()/minor() macros), but userland uses
 * glibc's makedev encoding (minor in bits 0-7, major in bits 8-19).
 * Convert so stat().st_rdev decodes correctly in userland. */
static dev_t linux_encode_rdev(dev_t kdev) {
    unsigned kmajor = (kdev >> 16) & 0xFFFF;
    unsigned kminor = kdev & 0xFF;
    return (dev_t)((kmajor << 8) | (kminor & 0xFF));
}

/* Flush the ext4 cache and stop the journal before a machine reset.
 * Called on the reboot(2)/power-off path: without this, data written
 * since mount sat in the lwext4 cache and the sdcard image could be
 * left with a dirty journal (observed as an ext4 assertion on the
 * poweroff path).
 * NOTE: no manual ext4_mp_slock here -- ext4_cache_write_back takes
 * EXT4_MP_LOCK (which IS ext4_mp_slock) internally; taking it here
 * too deadlocks the non-reentrant sleeplock against itself. */
void ext4_shutdown_flush(void) {
    /* Sync the in-memory superblock (free inode/block counters are
     * updated there at runtime but lwext4 only writes the on-disk
     * copy at mount/umount) and mark the fs cleanly unmounted, so
     * e2fsck sees no differences after power-off. ext4_sb_sync takes
     * the mp lock internally. */
    ext4_sb_mark_clean("/");
    ext4_cache_write_back("/", false);
    ext4_journal_stop("/");
}

/* mount the ext4 filesystem living on disk `unit` at `mount_point`
 * (lwext4 routes paths by mount-point prefix). The boot path calls
 * this with unit 0 and "/"; sys_mount calls it for extra disks
 * (the vfs mount table is told separately -- vfs_mount). */
/* per-unit mount bookkeeping: a unit mounts once (repeat mount(2)
 * fails cleanly instead of re-registering the lwext4 device); the
 * names let umount find the unit and keep stray umounts away from
 * lwext4 internals (umounting an already-unmounted s_mp entry runs
 * ext4_fs_fini/bcache_fini a second time and corrupts state) */
static int mounted_units[BLOCKDEV_MAX_UNITS] = {0};
static char mounted_names[BLOCKDEV_MAX_UNITS][MAXPATH] = {{0}};

int ext4_mount_unit(int unit, const char *mount_point)
{
    int r;
    if(unit < 0 || unit >= BLOCKDEV_MAX_UNITS || mounted_units[unit])
        return -1;
    mounted_units[unit] = 1;

    struct ext4_blockdev *blockdev = ext4_blockdev_get(unit);
    if(!blockdev)
        goto fail;
    char devname[16] = "ext4_bd";
    /* append the unit as a decimal digit (units are 0..9 by the
     * blockdev/virtio caps; no snprintf in the kernel) */
    if(unit > 9)
        goto fail;
    devname[7] = '0' + unit;
    devname[8] = '\0';
    r = ext4_device_register(blockdev, devname);
    if (r != EOK && r != EEXIST)
    {
        printf("[ext4] device register error! r=%d\n", r);
        goto fail;
    }

    r = ext4_mount(devname, mount_point, false);
    if (r != EOK)
    {
        printf("[ext4] mount error! r=%d\n", r);
        goto fail;
    }

    /* install the mount-point lock: from now on every lwext4 API call is
     * serialized, making the whole ext4 stack safe against concurrent
     * access from multiple threads (all mount points share the one
     * mp lock -- the ext4 stack is globally serialized by design) */
    initsleeplock(&ext4_mp_slock, "ext4_mp");
    r = ext4_mount_setup_locks(mount_point, &ext4_mp_locks);
    if (r != EOK)
    {
        printf("[ext4] mount setup locks error! r=%d\n", r);
        goto fail;
    }

    r = ext4_recover(mount_point);
    if (r != EOK && r != ENOTSUP)
    {
        printf("[ext4] recover error! r=%d\n", r);
        goto fail;
    }

    r = ext4_journal_start(mount_point);
    if (r != EOK)
    {
        printf("[ext4] journal start error! r=%d\n", r);
        goto fail;
    }

    r = ext4_cache_write_back(mount_point, true);
    if (r != EOK)
    {
        printf("[ext4] cache write back error! r=%d\n", r);
        goto fail;
    }

    strncpy(mounted_names[unit], mount_point, MAXPATH - 1);
    return 0;

fail:
    mounted_units[unit] = 0;
    return -1;
}

/* umount the disk mounted at `mount_point` (the trailing-'/' form
 * sys_mount normalized); returns 0, -1 when nothing is mounted
 * there. This is the only sanctioned teardown path: it journals
 * down, flushes the cache and clears the unit's mount record. */
int ext4_umount_unit(const char *mount_point)
{
    int unit = -1;
    for(int i = 0; i < BLOCKDEV_MAX_UNITS; i++)
        if(mounted_units[i] && strncmp(mounted_names[i], mount_point, MAXPATH) == 0) {
            unit = i;
            break;
        }
    if(unit < 0)
        return -1;

    ext4_journal_stop(mount_point);
    ext4_cache_write_back(mount_point, false);
    int r = ext4_umount(mount_point);
    if(r != EOK) {
        printf("[ext4] umount error! r=%d\n", r);
        return -1;
    }
    mounted_units[unit] = 0;
    mounted_names[unit][0] = '\0';
    return 0;
}

int ext4_init()
{
    return ext4_mount_unit(0, "/");
}

int init_ext4fs() {
    return addfs(&ext4_fs);
}

struct ext4_file *ext4_falloc() {
    struct ext4_file *fp = NULL;
    acquire(&ext4_fpool.lock);
    for (int i = 0; i < NFILE; i++) {
        if (ext4_fpool.fpool[i].ref == 0) {
            ext4_fpool.fpool[i].ref++;
            fp = &ext4_fpool.fpool[i].ext4_fentry;
            break;
        }
    }
    release(&ext4_fpool.lock);
    return fp;
}

static inline struct ext4_mfile *parent_mfile(struct ext4_file *efp) {
    return container_of(efp, struct ext4_mfile, ext4_fentry);
}
/**
 * @brief recycle ext4 file. check null pointer inside
 * 
 * @attention manage references of ext4 file, meaning that will recycle the fp * only when ref == 0
 * 
 * if ref > 0, just set ref--, and don't recycle the fp
 * @param efp pointer to ext4 file
 * @return return 0 on success, -1 on error
 */
int recycle_efile(struct ext4_file *efp) {
    if(!efp) 
        return 0;
    acquire(&ext4_fpool.lock);
    struct ext4_mfile *fp = parent_mfile(efp);
    if (fp->ref > 0) {
        fp->ref--;
    }
    if (fp->ref == 0) {
        memset(fp, 0, sizeof(struct ext4_mfile));
    }
    release(&ext4_fpool.lock);
    return 0;
}

int ext4_vcleansf(struct file *fp) {
    struct ext4_file *efp = (ext4_file*) fp->private_data;
    return recycle_efile(efp);
}

/**
 * @brief read from a file
 * 
 * @param fp file pointer
 * @param user_dst is 1 if dst is in user space, 0 if dst is in kernel space
 * @param dst destination address in user space or kernel space
 * @param off offset in the file to read from. if you don't want to read from a specific offset, set it to fp->fpos
 * @param size size to read
 * @param rcnt count of bytes read
 * @attention rcnt shouldn't be NULL !!!!!, it will be set to the number of bytes read
 * @return int 
 */
int ext4_vfread(struct file *fp, int user_dst, uint64 dst, int64_t off, size_t size, size_t *rcnt) {
    int r = EOK;
    struct ext4_file *efp = fp->private_data;
    char *kbuf = NULL;
    if(!efp) {
        printf("[ext4] efp is NULL!\n");
        return EINVAL;
    }
    /* ext4_fseek+ext4_fread below walk the SHARED efp position
     * (efp->fpos) across I/O sleeps. Two users of the same struct
     * file running concurrently (parent and child faulting in pages
     * of the same file-backed VMA after fork, or two threads on one
     * fd) interleaved: one thread's finishing fread advanced
     * efp->fpos between the other's fseek and the position capture
     * at the top of ext4_fread, so a page got mapped with the file
     * contents of a different offset (observed as a fork child
     * executing a page of libc shifted by 0x1000). The per-file
     * lock makes each seek+read pair atomic. */
    acquiresleep(&fp->flock);
    if((r = ext4_fseek(efp, off, SEEK_SET)) != EOK) {
        printf("[ext4] ext4_fseek error! r=%d\n", r);
        goto out;
    }
    if(!user_dst) {
        /* kernel-space destination: hand the buffer straight to lwext4
         * (page-fault/exec reads, all well below a page in practice) */
        kbuf = (char *)dst;
        if((r = ext4_fread(efp, kbuf, (size_t)size, (size_t*) rcnt)) != EOK) {
            printf("[ext4] ext4_fread error! r=%d\n", r);
            goto out;
        }
        fp->fpos = efp->fpos;
        goto out;
    }
    /* user-space destination: kmalloc() tops out at one page, so
     * transfer in page-sized chunks (libc/benchmarks issue reads of
     * arbitrary length; the old single kmalloc(size) failed with
     * ENOMEM for anything above PGSIZE) */
    {
        size_t done = 0;
        while(done < size) {
            size_t chunk = size - done > PGSIZE ? PGSIZE : size - done;
            size_t n = 0;
            kbuf = (char *)kmalloc(chunk);
            if(!kbuf) {
                r = ENOMEM;
                goto out;
            }
            if((r = ext4_fread(efp, kbuf, chunk, &n)) != EOK) {
                printf("[ext4] ext4_fread error! r=%d\n", r);
                kfree(kbuf);
                goto out;
            }
            if(n > 0 && copyout(myproc()->mm->pagetable, dst + done, kbuf, n) != EOK) {
                printf("[ext4] copyout error! r=%d\n", r);
                kfree(kbuf);
                r = -1;
                goto out;
            }
            kfree(kbuf);
            kbuf = NULL;
            done += n;
            if(n < chunk)
                break; /* short read: EOF */
        }
        *rcnt = done;
        fp->fpos = efp->fpos;
    }
out:
    if(user_dst && kbuf) {
        kfree(kbuf);
    }
    releasesleep(&fp->flock);
    return r;

}
/**
 * @brief write to a file using iovec
 * 
 * @param fp file pointer
 * @param user_src if 1, address in iovec is in user space
 * @param iovec kernel space iovecs
 * @param iovcnt count of iovecs
 * @param wcnt write count
 * @attention iovec should in kernel space
 * @return 0 on success, -1 on error
 */
static int ext4_vwrite_nolock(struct file *fp, int user_src, uint64 src,
                              int64_t off, size_t size, size_t *wcnt);

int ext4_vwritev(struct file *fp, int user_src, __kernel_space uint64 iovec, int iovcnt, size_t *wcnt) {
    int r = EOK;
    struct ext4_file *efp = fp->private_data;
    char *kvecs = (char*) iovec;
    size_t wc = 0;
    if(!efp) {
        printf("[ext4] efp is NULL!\n");
        return EINVAL;
    }
    // if(user_src) {
    //     kvecs = (char *)kmalloc(iovcnt * sizeof(struct iovec));
    //     if(!kvecs) {
    //         printf("[ext4] kmalloc error!\n");
    //         return ENOMEM;
    //     }
    //     if((r = copyin(myproc()->mm->pagetable, kvecs, iovec, iovcnt * sizeof(struct iovec))) != EOK) {
    //         printf("[ext4] copyin error! r=%d\n", r);
    //         kfree(kvecs);
    //         return r;
    //     }
    // } else {
    //     kvecs = (char *)iovec;
    // }
    struct iovec *vecs = (struct iovec *)kvecs;
    /* whole writev under the file lock: see ext4_vfread. The unlocked
     * core is used so the lock is taken once, not per iovec. */
    acquiresleep(&fp->flock);
    for (int i = 0; i < iovcnt; i++) {
        if (vecs[i].iov_len == 0) {
            continue;
        }
        if ((r = ext4_vwrite_nolock(fp, user_src, (uint64)vecs[i].iov_base, fp->fpos, vecs[i].iov_len, &wc)) != EOK) {
            printf("[ext4] ext4_vwrite error! r=%d\n", r);
            /* kvecs belongs to the caller (generic_writev) and is
             * freed there: freeing it here was a double free */
            r = -1;
            goto out;
        }
        *wcnt += wc;
    }
out:
    releasesleep(&fp->flock);
    return r;
    
}
/* ext4_vwrite without the file lock - callers that already hold
 * fp->flock (ext4_vwritev) must use this to avoid self-deadlock. */
static int ext4_vwrite_nolock(struct file *fp, int user_src, uint64 src, int64_t off, size_t size, size_t *wcnt) {
    int r = EOK;
    struct ext4_file *efp = fp->private_data;
    char *kbuf = NULL;
    if(!efp) {
        printf("[ext4] efp is NULL!\n");
        return EINVAL;
    }
    if((r = ext4_fseek(efp, off, SEEK_SET)) != EOK) {
        printf("[ext4] ext4_fseek error! r=%d\n", r);
        return r;
    }
    if(!user_src) {
        /* kernel-space source: straight to lwext4 */
        kbuf = (char *)src;
        if((r = ext4_fwrite(efp, kbuf, size, (size_t*)wcnt)) != EOK) {
            printf("[ext4] ext4_fwrite error! r=%d\n", r);
            return r;
        }
        fp->fpos = efp->fpos;
        return r;
    }
    /* user-space source: kmalloc() tops out at one page, so transfer
     * in page-sized chunks (writes longer than PGSIZE used to fail
     * with ENOMEM) */
    {
        size_t done = 0;
        while(done < size) {
            size_t chunk = size - done > PGSIZE ? PGSIZE : size - done;
            size_t n = 0;
            kbuf = (char *)kmalloc(chunk);
            if(!kbuf)
                return ENOMEM;
            if((r = copyin(myproc()->mm->pagetable, kbuf, src + done, chunk)) != EOK) {
                printf("[ext4] copyin error! r=%d\n", r);
                kfree(kbuf);
                return r;
            }
            if((r = ext4_fwrite(efp, kbuf, chunk, &n)) != EOK) {
                printf("[ext4] ext4_fwrite error! r=%d\n", r);
                kfree(kbuf);
                return r;
            }
            kfree(kbuf);
            done += n;
            if(n < chunk)
                break; /* short write (storage full?) */
        }
        *wcnt = done;
        fp->fpos = efp->fpos;
    }
    return r;
}

int ext4_vwrite(struct file *fp, int user_src, uint64 src, int64_t off, size_t size, size_t *wcnt) {
    /* whole seek+write sequence under the file lock: see
     * ext4_vfread for the interleaving this prevents. */
    acquiresleep(&fp->flock);
    int r = ext4_vwrite_nolock(fp, user_src, src, off, size, wcnt);
    releasesleep(&fp->flock);
    return r;
}

int ext4_vfopen(struct file *fp, const char *path, int flags) {
    int r = EOK;
    struct ext4_file *efp = fp->private_data;
    struct ext4_inode inode;
    struct ext4_sblock *sb = NULL;
    uint32_t ino = 0;
    int eftype = 0;
    if((r = ext4_dir_open(&fp->dir, path)) == EOK) {
        goto isdir;
    }
    if(efp) {
        printf("[ext4] efp is not NULL!\n");
        return -EINVAL;
    }
    if((efp = ext4_falloc()) == NULL) {
        printf("[ext4] ext4_falloc error!\n");
        return -ENOMEM;
    }
    /* EXT4_DE_UNKNOWN: the inode type is validated below from the raw
     * inode; demanding REG_FILE here made every device node
     * (/dev/null, /dev/console) fail open with ENOENT */
    if((r = ext4_fopen2_type(efp, path, flags, EXT4_DE_UNKNOWN)) != EOK) {
        // printf("[ext4] ext4_fopen2 error! r=%d\n", r);
        recycle_efile(efp);
        return -r;
    }
    fp->private_data = efp;
    fp->fpos = efp->fpos;
isdir:
    /* From here on the file layer owns efp via fp->private_data and
     * will run ext4_vfclose on failure. Recycling it here as well
     * memset the object and the later ext4_fclose tripped
     * assert(file->mp). */
    if(ext4_raw_inode_fill(path, &ino, &inode) != EOK) {
        printf("[ext4] ext4_raw_inode_fill error!\n");
        return -EINVAL;
    }

    if(ext4_get_sblock(path, &sb) != EOK) {
        printf("[ext4] ext4_get_sblock error!\n");
        return -EINVAL;
    }
    eftype = ext4_inode_type(sb, &inode);
    /*
    #define EXT4_INODE_MODE_FIFO 0x1000
    #define EXT4_INODE_MODE_CHARDEV 0x2000
    #define EXT4_INODE_MODE_DIRECTORY 0x4000
    #define EXT4_INODE_MODE_BLOCKDEV 0x6000
    #define EXT4_INODE_MODE_FILE 0x8000
    #define EXT4_INODE_MODE_SOFTLINK 0xA000
    #define EXT4_INODE_MODE_SOCKET 0xC000
    #define EXT4_INODE_MODE_TYPE_MASK 0xF000
    */
    switch(eftype) {
        case EXT4_INODE_MODE_FIFO:
            fp->type = FD_PIPE;
            break;
        case EXT4_INODE_MODE_CHARDEV:
            fp->type = FD_DEVICE;
            fp->major = ext4_inode_get_dev(&inode);
            break;
        case EXT4_INODE_MODE_DIRECTORY:
            fp->type = FD_DIR;
            break;
        case EXT4_INODE_MODE_BLOCKDEV:
            fp->type = FD_DEVICE;
            break;
        case EXT4_INODE_MODE_FILE:
            fp->type = FD_INODE;
            break;
        case EXT4_INODE_MODE_SOFTLINK:
            fp->type = FD_SOFTLINK;
            break;
        case EXT4_INODE_MODE_SOCKET:
            fp->type = FD_SOCKET;
            break;
        default:
            /* Corrupt/orphan inode: do NOT recycle efp here. The file
             * layer still holds fp->private_data == efp and will run
             * ext4_vfclose on the failure path; recycling here memset
             * the object and the later ext4_fclose tripped its
             * assert(file->mp). Recycling is vfclose's job. */
            printf("[ext4] unknown file type! eftype=%d\n", eftype);
            return -EINVAL;
    }
    if(fp->type == FD_DEVICE) {
        dev_t dev = ext4_inode_get_dev(&inode);
        fp->major = major(dev);
        fp->minor = minor(dev);
    }
        
    return r;
}

int ext4_vfclose(struct file *fp) {
    int r = EOK;
    struct ext4_file *efp = fp->private_data;
    if(!efp) {
        printf("[ext4] efp is NULL!\n");
        return EINVAL;
    }
    if((r = ext4_fclose(efp)) != EOK) {
        printf("[ext4] ext4_fclose error! r=%d\n", r);
        return r;
    }
    recycle_efile(efp);
    fp->private_data = NULL;
    return r;
}

int ext4_vstat(char *path, struct kstat *st) {
    int r;
    char *stat_path;
    struct ext4_inode inode;
    uint32_t ino = 0;

    stat_path = path;

    /* Don't open file or dir, just get info from inode */
    r = ext4_raw_inode_fill(stat_path, &ino, &inode);
    if (r != EOK) {
        return r;
    }

    struct ext4_sblock *sb = NULL;
    r = ext4_get_sblock(stat_path, &sb);
    if (r != EOK) {
        return r;
    }

    st->st_dev = 0; /* single block device hosts the whole fs */
    st->st_ino = ino;
    st->st_mode = ext4_inode_get_mode(sb, &inode);
    st->st_nlink = ext4_inode_get_links_cnt(&inode);
    st->st_uid = ext4_inode_get_uid(&inode);
    st->st_gid = ext4_inode_get_gid(&inode);
    /* rdev only carries a device id for char/block special files.
     * The stored value uses the kernel-internal encoding (major in
     * bits 16-31, kernel/include/file.h); userland expects glibc's
     * makedev encoding (minor in bits 0-7, major in bits 8-19), so
     * convert before handing it out. */
    st->st_rdev = ((st->st_mode & S_IFMT) == S_IFCHR ||
                   (st->st_mode & S_IFMT) == S_IFBLK)
                      ? linux_encode_rdev(ext4_inode_get_dev(&inode))
                      : 0;
    st->st_size = (off_t) inode.size_lo;
    /* an empty file has blocks_count_lo == 0: the division used to
     * raise an integer divide exception inside the kernel (user-
     * triggerable panic on stat of any empty file) */
    st->st_blksize = inode.blocks_count_lo
                         ? (inode.size_lo / inode.blocks_count_lo) : 512;
    st->st_blocks = (blkcnt_t) inode.blocks_count_lo;
    st->st_atime_sec = 0;
    st->st_atime_nsec = 0;
    st->st_mtime_sec = 0;
    st->st_mtime_nsec = 0;
    st->st_ctime_sec = 0;
    st->st_ctime_nsec = 0;

    if (r == 0) {
        struct ext4_mount_stats s;
        r = ext4_mount_point_stats(stat_path, &s);
        if (r == 0) {
            st->st_blksize = s.block_size;
            st->st_blocks = (st->st_size + s.block_size) / s.block_size;
        }
    }

    return r;
}

/**
 * @brief Convert mode to ext4 type.
 * 
 * @param mode given mode
 * @return ext4 filetype
 * @note  *  ext4 Directory entry types.
 *  enum { EXT4_DE_UNKNOWN = 0, 
 *  EXT4_DE_REG_FILE,
 *  EXT4_DE_DIR,
 *  EXT4_DE_CHRDEV,
 *  EXT4_DE_BLKDEV,
 *  EXT4_DE_FIFO,
 *  EXT4_DE_SOCK,
 *  EXT4_DE_SYMLINK };
 */
static int mode2ext4type(mode_t mode) {

    int filetype = EXT4_DE_UNKNOWN;
    if (S_ISREG(mode)) {
        filetype = EXT4_DE_REG_FILE;
    } else if (S_ISDIR(mode)) {
        filetype = EXT4_DE_DIR;
    } else if (S_ISCHR(mode)) {
        filetype = EXT4_DE_CHRDEV;
    } else if (S_ISBLK(mode)) {
        filetype = EXT4_DE_BLKDEV;
    } else if (S_ISFIFO(mode)) {
        filetype = EXT4_DE_FIFO;
    } else if (S_ISSOCK(mode)) {
        filetype = EXT4_DE_SOCK;
    } else if (S_ISLNK(mode)) {
        filetype = EXT4_DE_SYMLINK;
    }
    return filetype;
}

/**
 * @brief Create a file with the given mode and device.
 * 
 * @param pathname path to the file
 * @param mode file mode
 * @param dev device id
 * @return int 0 on success, error code on error
 */
int ext4_vmknod(const char *pathname, mode_t mode, dev_t dev) {
    int filetype;
    filetype = mode2ext4type(mode);
    if(filetype == EXT4_DE_UNKNOWN) {
        printf("[ext4] ext4_vmknod error! filetype=%d\n", filetype);
        return -EINVAL;
    }
    if(ext4_mknod(pathname, filetype, dev) != EOK) {
        printf("[ext4] ext4_mknod error!\n");
        return -EINVAL;
    }
    /* ext4_mknod creates the node but never applies the permission
     * bits: without this the node lands with mode 0 (ls: ?---------).
     * ext4_mode_set REPLACES the whole mode, so pass the caller's
     * full mode: the S_IFMT type bits are the same values lwext4 uses
     * (EXT4_INODE_MODE_* == Linux S_IF*). */
    if(ext4_mode_set(pathname, mode) != EOK) {
        printf("[ext4] ext4_mode_set error!\n");
        return -EINVAL;
    }
    return EOK;
}

int ext4_vmkdir(const char *pathname, mode_t mode) {
    int r = ext4_dir_mk(pathname);
    if (r != EOK) {
        printf("[ext4] ext4_vmkdir error! r=%d\n", r);
        return r;
    }
    r = ext4_mode_set(pathname, mode);
    if (r != EOK) {
        printf("[ext4] ext4_mode_set error! r=%d\n", r);
        return r;
    }
    return r;
}


/**
 * @brief get directory entries
 * 
 * @param fp file pointer
 * @param dirp buffer to store directory entries
 * @param count buffer size
 * @return number of bytes read on success, -1 on error
 */
int ext4_vgetdents(struct file *fp, __kernel_space struct linux_dirent64 *dirp, int count) {
    struct linux_dirent64 *d;
    const ext4_direntry *de;
    int totlen = 0;
    if(count <= 0) {
        printf("[ext4] count <= 0!\n");
        return -1;
    }
    if(dirp == NULL) {
        printf("[ext4] dirp is NULL!\n");
        return -1;
    }

    /* Iterate fp->dir IN PLACE (the old code iterated a local copy:
     * the stored offset never advanced, so repeated calls returned the
     * same entries while entries consumed near a batch boundary were
     * silently lost). */
    d = dirp;
    while(1) {
        uint64_t entry_off = fp->dir.next_off; /* start of next entry */
        de = ext4_dir_entry_next(&fp->dir);
        /* the NULL check used to come AFTER the dereference, and
         * inode==0 entries spun forever without advancing */
        if(de == NULL) {
            break;
        }
        if(de->inode == 0) {
            continue;
        }
        if(de->entry_length <= 0) {
            printf("[ext4] de->rec_len <= 0!\n");
            return -1;
        }
        /* Linux requires d_reclen to be a multiple of 8: libc walks
         * the record chain with it and unaligned steps misread the
         * following d_type/d_name fields */
        int reclen = (sizeof(struct linux_dirent64) + de->name_length + 1 + 7) & ~7;
        if(totlen + reclen > count) {
            /* buffer full: roll the iterator back so this entry is
             * the first one returned by the next call */
            fp->dir.next_off = entry_off;
            break;
        }
        strncpy(d->d_name, (const char*)de->name, de->name_length);
        d->d_name[de->name_length] = '\0';
        d->d_reclen = reclen;
        d->d_ino = de->inode;
        d->d_off = entry_off;
        switch(de->inode_type) {
            case EXT4_DE_REG_FILE:
                d->d_type = T_REG;
                break;
            case EXT4_DE_DIR:
                d->d_type = T_DIR;
                break;
            case EXT4_DE_CHRDEV:
                d->d_type = T_CHR;
                break;
            case EXT4_DE_BLKDEV:
                d->d_type = T_BLK;
                break;
            case EXT4_DE_FIFO:
                d->d_type = T_FIFO;
                break;
            case EXT4_DE_SOCK:
                d->d_type = T_SOCK;
                break;
            case EXT4_DE_SYMLINK:
                d->d_type = T_LNK;
                break;
            default:
                d->d_type = T_UNKNOWN;
                break;
        }
        totlen += reclen;
        d = (struct linux_dirent64 *)((char *)d + reclen);
    }
    return totlen;
}

/**
 * @brief if the path is a directory?
 * 
 * @param path given path
 * @return 1 if it is a directory, 0 if not
 */
int ext4_visdir(const char *path) {
    struct ext4_dir dir;
    int r = EOK;

    if((r = ext4_dir_open(&dir, path)) != EOK) {
        printf("[ext4] ext4_visdir error! r=%d\n", r);
        return 0;
    }
    if((r = ext4_dir_close(&dir)) != EOK) {
        printf("[ext4] ext4_dir_close error! r=%d\n", r);
        return 0;
    }
    return 1;
}

/**
 * @brief create a link to an existing file
 * 
 * @param oldpath old path of the file to link
 * @param newpath new path of the link to create
 * @param flags flags for link operation, currently not used
 * @return 0 on success, -1 on error
 */
int ext4_vlink(const char *oldpath, const char *newpath, int flags) {
    int r = EOK;

    if((r = ext4_flink(oldpath, newpath)) != EOK) {
        printf("[ext4] ext4_vlink error! r=%d\n", r);
        return -1;
    }
    return r;
}

/**
 * @brief unlink a file or directory
 
 * 
 * @param path path to the file or directory to unlink
 * @param flags flags for unlink operation, currently not used
 * @return 0 on success, -1 on error
 */
int ext4_vunlink(const char *path, int flags) {
    ext4_dir dir;
    
    if(ext4_dir_open(&dir, path) != EOK) {
        // path is not a directory, try to unlink the file
        if(ext4_fremove(path) != EOK) {
            printf("[ext4] ext4_vunlink error! r=%d\n", -EINVAL);
            return -1;
        }
        return EOK;
    } else {
        // path is a directory, try to remove the directory
        if(ext4_dir_open(&dir, path) != EOK) {
            printf("[ext4] ext4_vunlink error! r=%d\n", -EINVAL);
            return -1;
        }
        if(ext4_dir_rm(path) != EOK) {
            printf("[ext4] ext4_vunlink error! r=%d\n", -EINVAL);
            return -1;
        }
        return EOK;
    }
    return -1;
}

int ext4_vfaccess(char *path, int amode, int flags) {

    struct ext4_inode inode;
    struct ext4_sblock *sb = NULL;
    uint32_t ino = 0;
    int inode_amode = 0;

    if(ext4_raw_inode_fill(path, &ino, &inode) != EOK) {
        // printf("[ext4_vfaccess] ext4_raw_inode_fill error!, path %s\n", path);
        return -1;
    }
    if(ext4_get_sblock(path, &sb) != EOK) {
        printf("[ext4_vfaccess] ext4_get_sblock error!\n");
        return -1;
    }
    inode_amode = ext4_inode_get_mode(sb, &inode);


    if(amode & R_OK) {
        if(!(inode_amode & S_IRUSR)) {
            printf("[ext4] read access denied for %s\n", path);
            return -1;
        }
    }
    if(amode & W_OK) {
        if(!(inode_amode & S_IWUSR)) {
            printf("[ext4] write access denied for %s\n", path);
            return -1;
        }
    }
    if(amode & X_OK) {
        if(!(inode_amode & S_IXUSR)) {
            printf("[ext4] execute access denied for %s\n", path);
            return -1;
        }
    }
    // TODO
    return 0;
}

int ext4_vutimens(const char *path, __nullable const struct timespec *ts) {
    struct timespec atime, mtime, nowtime;
    int seta = 1, setm = 1;
    int r = 0;
    nowtime = TIME2TIMESPEC(arch_clock());

    if(ts == NULL) {
        atime = nowtime;
        mtime = nowtime;
    } else {
        if(ts[0].tv_nsec == UTIME_OMIT) {
            seta = 0;
        } else if(ts[0].tv_nsec == UTIME_NOW) {
            atime = nowtime;
        } else {
            atime = ts[0];
        }

        if(ts[1].tv_nsec == UTIME_OMIT) {
            setm = 0;
        } else if(ts[1].tv_nsec == UTIME_NOW) {
            mtime = nowtime;
        } else {
            mtime = ts[1];
        }
    }
    if(seta == 0 && setm == 0) {
        // no need to set time
        return EOK;
    }
    if(seta) {
        if((r = ext4_atime_set(path, atime.tv_sec)) != EOK) {
            printf("[ext4] ext4_atime_set error!\n");
            return -r;
        }
    }
    if(setm) {
        if((r = ext4_mtime_set(path, mtime.tv_sec)) != EOK) {
            printf("[ext4] ext4_mtime_set error!\n");
            return -r;
        }
    }
    return EOK;
}

off_t ext4_vlseek(struct file *fp, off_t offset, int whence) {
    /* Directories keep their iterator in fp->dir (not private_data):
     * SEEK_SET 0 is rewinddir(). A nonzero directory offset is a
     * valid d_off from a previous getdents64. */
    if(fp->type == FD_DIR) {
        if(whence != SEEK_SET)
            return -EINVAL;
        if(offset < 0)
            return -EINVAL;
        fp->dir.next_off = offset;
        return offset;
    }
    struct ext4_file *efp = fp->private_data;
    if(!efp) {
        printf("[ext4] efp is NULL!\n");
        return -1;
    }
    if(offset > efp->fsize) {
        // TODO: and fp->fpos??
        return offset; // no need to seek, just return the offset
    }
    if(whence == SEEK_END && offset < 0) {
        offset = -offset;
    }
    /* under the file lock: a lseek racing a seek+read/write pair on
     * the shared efp position corrupts the other's file offset */
    acquiresleep(&fp->flock);
    off_t r = ext4_fseek(efp, offset, whence);
    if(r != EOK) {
        printf("[ext4] ext4_fseek error! r=%d\n", r);
        printf("[ext4] whence = %d, offset = %d\n", whence, offset);
        releasesleep(&fp->flock);
        return -r;
    }
    fp->fpos = efp->fpos;
    releasesleep(&fp->flock);
    return fp->fpos;
}

int ext4_vstatfs(struct vfs_filesystem *fs, struct statfs *buf) {
    struct ext4_sblock *sb = NULL;
    int err = EOK;

    /* the root fs is mounted on "/" - vfs_mount_table is the mount
     * point source of truth */
    err = ext4_get_sblock("/", &sb);
    if (err != EOK) {
        return err;
    }

    buf->f_bsize = ext4_sb_get_block_size(sb);
    buf->f_blocks = ext4_sb_get_blocks_cnt(sb);
    buf->f_bfree = ext4_sb_get_free_blocks_cnt(sb);
    buf->f_bavail = ext4_sb_get_free_blocks_cnt(sb);
    buf->f_type = sb->magic;
    buf->f_files = sb->inodes_count;
    buf->f_ffree = sb->free_inodes_count;
    buf->f_frsize = ext4_sb_get_block_size(sb);
    buf->f_bavail = sb->free_inodes_count;
    buf->f_fsid.val[0] = 2; /* why 2? */
    buf->f_flags = 0;
    buf->f_namelen = 32;
    return err;
}

int ext4_vfrename(const char *oldpath, const char *newpath) {
    int r = ext4_frename(oldpath, newpath);
    if (r != EOK) {
        return -r;
    }
    return r;
}