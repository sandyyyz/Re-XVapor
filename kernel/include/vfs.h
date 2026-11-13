#ifndef __VFS_H
#define __VFS_H

#include "types.h"
#include "sleeplock.h"
#include "file.h"
#include "buf.h"
#include "stat.h"
#include "param.h"
#include "list.h"
#include "types.h"
#include "dirent.h"

#ifndef VFS_MAXFS
#define VFS_MAXFS 4
#endif

#define MAX_MOUNTS 4


#define SB_LOADED 1

struct cwdinfo {
    char path[MAXPATH]; // current working directory
    struct vfs_filesystem *fs;
};


typedef enum vfs_type {
    VFS_TYPE_UNKNOWN = 0,
    VFS_TYPE_EXT4,
} vfs_type_t;

/*
 * This is struct is the map block device and its filesystem.
 * Its main job is return the filesystem type of current (major, minor)
 * mounted device. It is used when it is not possible retrive the
 * vfs_filesystem from the inode.
 */
struct vfs {
    int major;
    int minor;
    int flag;
    struct vfs_filesystem *fs_t;
    struct list_head fs_next; // Next mounted on vfs
  };
#define VFS_FREE 0
#define VFS_USED 1

  
struct mount_point {
    char *mp; // Mount point 
    vfs_type_t type; // Filesystem type
};

struct  vfs_filesystem {
    int dev; // Device number
    char *name; // Filesystem name
    vfs_type_t type; // Filesystem type

    struct file_ops *fops; // File operations
    struct fs_ops *fsops; // Filesystem operations

    struct list_head fs_list; // List of mounted filesystems
    char path[MAXPATH]; // Mount point path
};

  

struct file_ops {

    int             (*open)(struct file *f, const char *path, int flags);
    int             (*close)(struct file *f);
    int             (*read)(struct file *fp, int user_dst, uint64 dst, int64_t off, size_t size, size_t *rcnt);
    int             (*write)(struct file *fp, int user_src, uint64 src, int64_t off, size_t size, size_t *wcnt);
    int             (*cleansf)(struct file* f);
    int (*getdents)(struct file *fp, struct linux_dirent64 *dirp, int count);
    int (*writev)(struct file *fp, int user_src, __kernel_space uint64 iovec, int iovcnt, size_t *wcnt);
    off_t (*lseek)(struct file *fp, off_t offset, int whence);
};

struct fs_ops {
    int             (*fs_init) (void);
    uint            (*balloc)(uint dev);
    void            (*bzero)(int dev, int bno);
    void            (*bfree)(int dev, uint b);
    void            (*brelse)(struct buf *b);
    int             (*bwrite)(struct buf *b);
    struct buf*     (*bread)(uint dev, uint blockno);
    int             (*namecmp)(const char *s, const char *t);
    int             (*mknod)(const char *pathname, mode_t mode, dev_t dev);
    int             (*mkdir)(const char *pathname, mode_t mode);
    int (*fstat)(char *path, struct kstat *kst);
    int (*isdir)(const char *path);
    int (*link) (const char *oldpath, const char *newpath, int flags);
    int (*unlink)(const char *path, int flags);
    int (*faccess)(char *path, int amode, int flags);
    int (*utimens)(const char *path, const struct timespec times[2]);
    int (*statfs)(struct vfs_filesystem *fs, struct statfs *buf);
    int (*rename)(const char *oldpath, const char *newpath);
};

struct vfs_filesystem *vfs_getfs_bytype(vfs_type_t type);
struct vfs_filesystem * vfs_resolve_fs(const char* path);

struct vfs_filesystem* getfs(const char *fs_name);
int register_fs(struct vfs_filesystem *fs);
void fsinit(int dev);
void install_rootfs(void);
void init_vfssw(void);
void init_vfsmlist(void);

int get_absolute_path(const char *path, const char *cwd, char *absolute_path, size_t dstsz);
void init_vfs_mtable();
int vfs_mount(struct vfs_filesystem *fs, char *path);
int addfs(struct vfs_filesystem *fs);

#endif