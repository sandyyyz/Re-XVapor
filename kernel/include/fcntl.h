#ifndef __FCNTL_H
#define __FCNTL_H

#include "types.h"
#include "file.h"

// faccess
#define F_OK 0 /* test existance */
#define R_OK 4 /* test readable */
#define W_OK 2 /* test writable */
#define X_OK 1 /* test executable */

#ifndef O_RDONLY
#define O_RDONLY  0x000
#endif

#ifndef O_WRONLY
#define O_WRONLY  0x001
#endif

#ifndef O_RDWR
#define O_RDWR    0x002
#endif

#ifndef O_TRUNC
#define O_TRUNC   0x400
#endif

#ifndef O_CREATE
#define O_CREATE  0x200
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 02000000 /* set close_on_exec */
#endif

#ifndef O_APPEND
#define O_APPEND 02000
#endif

// tmpfile support
#define __O_TMPFILE     040010000 /* Atomically create nameless file. */
#ifndef O_TMPFILE
#define O_TMPFILE __O_TMPFILE
#endif

// utimensat
#define AT_FDCWD -100
#define AT_REMOVEDIR 0x200
#define AT_SYMLINK_NOFOLLOW 0x100 /* Do not follow symbolic links.  */
#define AT_SYMLINK_FOLLOW 0x400 /* Follow symbolic links.  */


/* Values for the second argument to `fcntl'.  */
#define F_DUPFD		0	/* Duplicate file descriptor.  */
#define F_GETFD		1	/* Get file descriptor flags.  */
#define F_SETFD		2	/* Set file descriptor flags.  */
#define F_GETFL		3	/* Get file status flags.  */
#define F_SETFL		4	/* Set file status flags.  */

/*         F_DUPFD (int)
              Duplicate the file descriptor fd using the lowest-numbered
              available file descriptor greater than or equal to arg.
              This is different from dup2(2), which uses exactly the file
              descriptor specified.

              On success, the new file descriptor is returned.

              See dup(2) for further details.

       F_DUPFD_CLOEXEC (int; since Linux 2.6.24)
              As for F_DUPFD, but additionally set the close-on-exec flag
              for the duplicate file descriptor.  Specifying this flag
              permits a program to avoid an additional fcntl() F_SETFD
              operation to set the FD_CLOEXEC flag.  For an explanation
              of why this flag is useful, see the description of
              O_CLOEXEC in open(2).
 */
#define F_DUPFD_CLOEXEC 1030

/* record locks (asm-generic numbers, what riscv64/glibc uses) */
#define F_GETLK  5 /* Get record lock info.  */
#define F_SETLK  6 /* Set record lock (non-blocking).  */
#define F_SETLKW 7 /* Set record lock (blocking).  */

#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

/* struct flock ABI (asm-generic 64-bit: no 32-bit compat layout) */
struct flock {
  int16_t l_type;
  int16_t l_whence;
  int64_t l_start;
  int64_t l_len;
  int32_t l_pid;
  int32_t __pad;
};

int fcntl_release_locks(pid_t pid, const char *path);
int do_record_fcntl(struct file *f, int cmd, uint64 arg);
#include "stat.h"
uint64 generic_fstat(char *path, __kernel_space struct kstat *buf);

int do_fcntl(struct file *f, int cmd, uint64 arg);

#endif
