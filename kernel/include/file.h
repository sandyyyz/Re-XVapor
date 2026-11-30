#ifndef __FILE_H
#define __FILE_H

#include "types.h"
#include "sleeplock.h"
#include "param.h"
#include "ext4.h"
#include "fcntl.h"

#define O_ACCMODE 03

// 低两位用于访问模式：00 只读，01 只写，10 读写，11 保留
#define IS_READABLE(flags)  (((flags) & O_ACCMODE) != O_WRONLY)
#define IS_WRITABLE(flags)  (((flags) & O_ACCMODE) != O_RDONLY)

// 设置为可读（保持原写标志）
#define SET_READABLE(flags) \
    do { \
        int mode = (flags) & O_ACCMODE; \
        if (mode == O_WRONLY) \
            (flags) = ((flags) & ~O_ACCMODE) | O_RDWR; \
        else if (mode == 0) \
            (flags) = ((flags) & ~O_ACCMODE) | O_RDONLY; \
    } while (0)

// 设置为可写（保持原读标志）
#define SET_WRITABLE(flags) \
    do { \
        int mode = (flags) & O_ACCMODE; \
        if (mode == O_RDONLY) \
            (flags) = ((flags) & ~O_ACCMODE) | O_RDWR; \
        else if (mode == 0) \
            (flags) = ((flags) & ~O_ACCMODE) | O_WRONLY; \
    } while (0)

// 清除可读（保留写标志）
#define UNSET_READABLE(flags) \
    do { \
        int mode = (flags) & O_ACCMODE; \
        if (mode == O_RDONLY) \
            (flags) = ((flags) & ~O_ACCMODE); /* 变成无访问权限 */ \
        else if (mode == O_RDWR) \
            (flags) = ((flags) & ~O_ACCMODE) | O_WRONLY; \
    } while (0)

// 清除可写（保留读标志）
#define UNSET_WRITABLE(flags) \
    do { \
        int mode = (flags) & O_ACCMODE; \
        if (mode == O_WRONLY) \
            (flags) = ((flags) & ~O_ACCMODE); /* 变成无访问权限 */ \
        else if (mode == O_RDWR) \
            (flags) = ((flags) & ~O_ACCMODE) | O_RDONLY; \
    } while (0)
    
struct file_info {
  char path[MAXPATH]; // full path of the file
  struct vfs_filesystem *fs; // file system
};

struct file {
  enum { FD_NONE, FD_PIPE, FD_INODE, FD_DEVICE, FD_SOFTLINK, FD_SOCKET, FD_DIR, FD_EPOLL} type;
  int ref; // reference count
  // char readable;  // char writable;
  int flags;
  struct pipe *pipe; // FD_PIPE
  short major;       // FD_DEVICE
  short minor;       // FD_DEVICE (the disk unit for block devices:
                     // major == BLOCKMAJOR, minor == virtio unit)

  // support vfs
  struct file_ops *fops; // file operations
  void *private_data; // filesystem-specific data; just used for ext4 right now. maybe a ext4_file or ext4_dir
  struct file_info info;
  uint64 fpos; // file position
  /* serializes the ext4 seek+read/write sequences below: they iterate
   * the shared private_data (struct ext4_file) position across I/O
   * sleeps, so two concurrent users of the same struct file (e.g.
   * parent and child faulting in pages of the same file-backed VMA,
   * or two threads using one fd) can interleave and read/write at
   * the other's file offset */
  struct sleeplock flock;
  ext4_dir dir; // directory entry. just used for ext4, and don't use a pointer because of lacking a small memory allocator in kernel right now
  
};

#define major(dev)  ((dev) >> 16 & 0xFFFF)
#define minor(dev)  ((dev) & 0xFFFF)

// in-memory copy of an inode



/* the per-process fd table, a refcounted object since b20: a
 * CLONE_FILES child shares it (its close/open lands in the parent's
 * table and vice versa); fork/clone without the flag get a copy
 * (every open fd dup'd). `cnt` is the open-fd accounting checked
 * against RLIMIT_NOFILE (and NOFILE) -- with a shared table the
 * limit applies to the table, like Linux's files_struct. */
struct fdtable {
  int cnt;                     // number of open fds
  int ref;                     // sharing refcount (CLONE_FILES)
  struct file *ofile[NOFILE];  // Open files
};

// map major device number to device functions.
struct devsw {
  int (*read)(int user_dst, uint64 dst, int n);
  int (*write)(int user_src, uint64 src, int n);
};

extern struct devsw devsw[];

#define DEVNULL 0
#define CONSOLE 1
#define DEVZERO 2

int is_exc_rcfile(struct proc *p);

#endif