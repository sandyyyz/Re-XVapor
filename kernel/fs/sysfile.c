//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "types.h"
#include "arch.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"
#include "debug.h"
#include "vm.h"
#include "ext4fs.h"
#include "vfs.h"
#include "ioctl.h"
#include "ext4_errno.h"
#include "debug.h"
#include "iovec.h"
#include "errno.h"
#include "socket.h"

static void set_omode(struct file *f, int omode);

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
int argfd(int n, int *pfd, struct file **pf)
{
  int fd;
  struct file *f;

   argint(n, &fd);
  if(fd < 0 || fd >= NOFILE || (f=myproc()->fdt->ofile[fd]) == 0)
    return -1;
  if(pfd)
    *pfd = fd;
  if(pf)
    *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
// (not static: epoll_create1 assigns its fd the same way, b32)
int
fdalloc(struct file *f)
{
  int fd;
  struct proc *p = myproc();
  if(is_exc_rcfile(p)) {
    // Warn("fdalloc: too many open files, ofile_cnt %d, rlim %d", p->fdt->cnt, p->rlim[RLIMIT_NOFILE].rlim_cur);
    return -EMFILE; // Too many open files
  }
  for(fd = 0; fd < NOFILE; fd++){
    if(p->fdt->ofile[fd] == 0){
      p->fdt->ofile[fd] = f;
      p->fdt->cnt++;
      // Log("++ofile_cnt %d", p->fdt->cnt);
      return fd;
    }
  }
  return -EMFILE;
}

static int fdalloc_spec(struct file *f, int spec_fd) {
  struct proc *p = myproc();
  if (spec_fd < 0 || spec_fd >= NOFILE) {
    return -1;
  }
  // we have at least one fd to use, so don't check
  // if(is_exc_rcfile(p)) {
  //   Warn("fdalloc_spec: too many open files, ofile_cnt %d, rlim %d", p->fdt->cnt, p->rlim[RLIMIT_NOFILE].rlim_cur);
  //   return -EMFILE; // Too many open files
  // }
  if(p->fdt->ofile[spec_fd] != 0) {
    fileclose(p->fdt->ofile[spec_fd], 1);
    p->fdt->ofile[spec_fd] = 0;
  }
  p->fdt->ofile[spec_fd] = f;
  p->fdt->cnt++;
  return spec_fd;
}

/**
 * @brief resolve a path relative to a dirfd into abs_path.
 * @return 0 on success, -1 on a bad dirfd or overlong path.
 * @details dirfd used to index p->fdt->ofile[] unchecked: any negative or
 *          out-of-range value read kernel memory out of bounds, and an
 *          empty slot was a NULL deref.
 */
static int get_abpath_from_dirfd(__nullable const char* path, int dirfd, char* abs_path) {
  struct proc *p = myproc();
  struct file *f;
  const char *dirpath;

  if (dirfd == AT_FDCWD) {
    dirpath = p->cinfo->path;
  } else {
    if (dirfd < 0 || dirfd >= NOFILE)
      return -1;
    f = p->fdt->ofile[dirfd];
    if (f == NULL || f->info.path[0] == '\0')
      return -1;
    dirpath = f->info.path;
  }
  return get_absolute_path(path, dirpath, abs_path, MAXPATH);
}

uint64
sys_dup(void)
{
  struct file *f;
  int fd;

  if(argfd(0, 0, &f) < 0)
    return -1;
  if((fd = fdalloc(f)) < 0)
    return fd;
  filedup(f);
  return fd;
}

/**
 * @brief dup3() duplicates the file descriptor oldfd to newfd, closing newfd first if it was open.
       If flags is specified, it is used to set the close-on-exec flag for newfd.
 * 
 * @property int dup3(int oldfd, int newfd, int flags);
 * @return uint64 
 */
uint64 sys_dup3(void) {
  int oldfd, newfd, flags, ret;
  struct file *f;
  if(argfd(0, &oldfd, &f) < 0)
    return -1;
  argint(1, &newfd);
  argint(2, &flags);
  if(oldfd < 0 || oldfd >= NOFILE || newfd < 0 || newfd >= NOFILE)
    return -1;
  if(newfd == oldfd) {
    return -EINVAL;
  }
  if((ret = fdalloc_spec(f, newfd)) < 0)
    return ret;
  if (flags & O_CLOEXEC) {
    f->flags |= O_CLOEXEC; // set the close-on-exec flag
  } else {
    f->flags &= ~O_CLOEXEC; // clear the close-on-exec flag
  }
  filedup(f);
  return newfd;
}
/**
 * @brief ssize_t read(int fd, void buf[.count], size_t count);  
 * 
 * read() attempts to read up to count bytes from file descriptor fd
       into the buffer starting at buf.
 * 
 * @return  On success, the number of bytes read is returned (zero indicates
       end of file), and the file position is advanced by this number.
       It is not an error if this number is smaller than the number of
       bytes requested; this may happen for example because fewer bytes
       are actually available right now (maybe because we were close to
       end-of-file, or because we are reading from a pipe, or from a
       terminal), or because read() was interrupted by a signal.  See
       also NOTES.

       On error, -1 is returned, and errno is set to indicate the error.
       In this case, it is left unspecified whether the file position (if
       any) changes.
 */
uint64 sys_read(void)
{
  struct file *f;
  int n;
  uint64 p;
  int fd;
  argaddr(1, &p);
  argint(2, &n);
  if(argfd(0, &fd, &f) < 0)
    return -1;
  return fileread(f, 1, p, n, f->fpos);
}

int generic_readv(struct file *f, uint64 iov, int iovcnt) {
  int rcnt = 0;
  char *kvecs = NULL;
  if((kvecs = kmalloc(sizeof(struct iovec) * iovcnt)) == NULL) {
    printf("generic_readv: kmalloc failed\n");
    return -1;
  }
  if(either_copyin(kvecs, 1, iov, sizeof(struct iovec) * iovcnt) < 0) {
    printf("generic_readv: either_copyin failed\n");
    kfree(kvecs);
    return -1;
  }
  struct iovec *kvec = (struct iovec *)kvecs;
  int rc = 0;
  for(int i = 0; i < iovcnt; i++) {
    if(kvec[i].iov_len <= 0 || kvec[i].iov_base == 0) {
      continue;
    }
    if((rc = fileread(f, 1, (uint64) kvec[i].iov_base, kvec[i].iov_len, f->fpos)) < 0) {
      printf("generic_readv: fileread failed\n");
      goto bad;
    }
    rcnt += rc;
  }


  if(kvecs)
    kfree(kvecs);
  return rcnt;
bad:
  if(kvecs)
    kfree(kvecs);
  return -1;
}
/**
 * @brief  The readv() system call reads iovcnt buffers from the file
       associated with the file descriptor fd into the buffers described
       by iov ("scatter input").
 * @property ssize_t readv(int fd, const struct iovec *iov, int iovcnt);
 * @return on success, return the number of bytes read. -1 on error.
 */
uint64 sys_readv(void) {
  struct file *f;
  int fd, iovcnt;
  uint64 iov;
  int r = 0;

  argaddr(1, &iov);
  argint(2, &iovcnt);
  if(argfd(0, &fd, &f) < 0)
    return -1;
  if((r = generic_readv(f, iov, iovcnt)) < 0) {
    printf("sys_readv: generic_readv failed\n");
    return -1;
  }
  return r;
}

uint64
sys_write(void)
{
  struct file *f;
  int n;
  uint64 p;
  int fd;
  argaddr(1, &p);
  argint(2, &n);
  if(argfd(0, &fd, &f) < 0)
    return -1;
  return filewrite(f, 1, p, n, f->fpos);
}

uint64
sys_close(void)
{
  int fd;
  struct file *f;

  if(argfd(0, &fd, &f) < 0)
    return -1;
  /* POSIX: closing any fd of the file drops the caller's record
   * locks on it (before fileclose: f->info.path stays valid) */
  fcntl_release_locks(myproc()->pid, f->info.path);
  myproc()->fdt->ofile[fd] = 0;
  fileclose(f, 1);
  return 0;
}

static int generic_link(char *oldpath, char *newpath, int flags) {
  struct vfs_filesystem *fs = vfs_resolve_fs(oldpath);
  if (fs == NULL) {
    printf("sys_link: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->link == NULL) {
    printf("sys_link: fsops->link is NULL\n");
    return -1;
  }
  if (fs->fsops->link(oldpath, newpath, flags) < 0) {
    printf("sys_link: fsops->link failed\n");
    return -1;
  }
  return 0;
}

/**
 * @brief link() creates a new link (also known as a hard link) to an
       existing file.

       If newpath exists, it will not be overwritten.

       This new name may be used exactly as the old one for any
       operation; both names refer to the same file (and so have the same
       permissions and ownership) and it is impossible to tell which name
       was the "original".
 * 
  * @property int link(const char *oldpath, const char *newpath);
 * @return  On success, zero is returned.  On error, -1 is returned, and errno
       is set to indicate the error.
 */
uint64 sys_link(void)
{
  char oldpath[MAXPATH], newpath[MAXPATH];
  char oldpath_abs[MAXPATH], newpath_abs[MAXPATH];

  if(argstr(0, oldpath, MAXPATH) < 0)
    return -EFAULT;
  if(argstr(1, newpath, MAXPATH) < 0)
    return -EFAULT;

  if (get_abpath_from_dirfd(oldpath, AT_FDCWD, oldpath_abs) < 0)
    return -1;
  if (get_abpath_from_dirfd(newpath, AT_FDCWD, newpath_abs) < 0)
    return -1;

  return generic_link(oldpath_abs, newpath_abs, 0);
}

uint64 sys_linkat(void) {
  int olddirfd, newdirfd;
  char oldpath[MAXPATH], newpath[MAXPATH];
  char abs_oldpath[MAXPATH], abs_newpath[MAXPATH];
  int flags;

  argint(0, &olddirfd);
  if(argstr(1, oldpath, MAXPATH) < 0)
    return -EFAULT;
  argint(2, &newdirfd);
  if(argstr(3, newpath, MAXPATH) < 0)
    return -EFAULT;
  argint(4, &flags);

  if (get_abpath_from_dirfd(oldpath, olddirfd, abs_oldpath) < 0)
    return -1;
  if (get_abpath_from_dirfd(newpath, newdirfd, abs_newpath) < 0)
    return -1;

  return generic_link(abs_oldpath, abs_newpath, flags);
}


static int generic_unlink(char *path, int flags) {
  struct vfs_filesystem *fs = vfs_resolve_fs(path);
  if (fs == NULL) {
    printf("sys_unlink: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->unlink == NULL) {
    printf("sys_unlink: fsops->unlink is NULL\n");
    return -1;
  }
  if (fs->fsops->unlink(path, flags) < 0) {
    printf("sys_unlink: fsops->unlink failed\n");
    return -1;
  }
  return 0;
}

/**
 * @brief delete a name and possibly the file it refers
 * 
 * @property int unlink(const char *pathname);
 * @return On success, zero is returned.  On error, -1 is returned
 */
uint64 sys_unlink(void)
{
  char path[MAXPATH];
  char abs_path[MAXPATH];

  if(argstr(0, path, MAXPATH) < 0) {
    printf("sys_unlink: argstr failed\n");
    return -1;
  }
  if (get_abpath_from_dirfd(path, AT_FDCWD, abs_path) < 0)
    return -1;

  return generic_unlink(abs_path, 0);
}

/**
 * @brief delete a name and possibly the file it refers to.
       
 * @property int unlinkat(int dirfd, const char *pathname, int flags);
 * @return uint64 
 */
uint64 sys_unlinkat(void) {
  int dirfd;
  char path[MAXPATH];
  char abs_path[MAXPATH];
  int flags;

  argint(0, &dirfd);
  if(argstr(1, path, MAXPATH) < 0) {
    printf("sys_unlinkat: argstr failed\n");
    return -1;
  }
  argint(2, &flags);
  
  if (get_abpath_from_dirfd(path, dirfd, abs_path) < 0)
    return -1;
  
  return generic_unlink(abs_path, flags);
}

static int generic_mkdir(char *path, mode_t mode) {
  struct vfs_filesystem *fs = vfs_resolve_fs(path);
  if (fs == NULL) {
    printf("sys_mkdir: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->mkdir == NULL) {
    printf("sys_mkdir: fsops->mkdir is NULL\n");
    return -1;
  }
  if (fs->fsops->mkdir(path, mode) != 0) {
    printf("sys_mkdir: fsops->mkdir failed\n");
    return -1;
  }
  return 0;
}
/**
 * @brief make a directory. The argument mode specifies the mode for the new directory (see
       inode(7)).  It is modified by the process's umask in the usual
       way: in the absence of a default ACL, the mode of the created
       directory is (mode & ~umask & 0777)
  
  @property int mkdir(const char *pathname, mode_t mode);
 * 
 * @return return 0 on success, -1 on error
 */
uint64 sys_mkdir(void)
{
  char path[MAXPATH];
  mode_t mode;

  if(argstr(0, path, MAXPATH) < 0) {
    printf("sys_mkdir: argstr failed\n");
    return -1;
  }
  arguint32(1, &mode);
  return generic_mkdir(path, mode);
}

/**
 * @brief create a directory
 * 
 * @property int mkdirat(int dirfd, const char *pathname, mode_t mode);
 * @return return 0 on success, -1 on error
 */
uint64 sys_mkdirat(void) {
  char path[MAXPATH];
  char abs_path[MAXPATH];
  int dirfd;
  mode_t mode;

  if(argstr(1, path, MAXPATH) < 0) {
    printf("sys_mkdirat: argstr failed\n");
    return -1;
  }
  argint(0, &dirfd);
  arguint32(2, &mode);
  if (get_abpath_from_dirfd(path, dirfd, abs_path) < 0)
    return -1;
  return generic_mkdir(abs_path, mode);
}


/**
 * @brief generic_mknod - create a filesystem node
 * 
 * @param path absolute path to the file to be created
 * @param mode the file type and permissions
 * @param dev device number, including major and minor numbers
 * @return 0 on success, -1 on error
 */
static uint64 generic_mknod(char *path, mode_t mode, dev_t dev) {
  struct vfs_filesystem *fs = vfs_resolve_fs(path);
  if (fs == NULL) {
    printf("sys_mknod: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->mknod == NULL) {
    printf("sys_mknod: fsops->mknod is NULL\n");
    return -1;
  }
  /* userland hands us glibc's makedev encoding (minor in bits 0-7,
   * major in bits 8-19); the kernel-internal form (and with it the
   * inode's stored dev, ext4_vfopen's major()/minor() decode and
   * fstat's linux_encode_rdev) is major in bits 16-31. Normalize
   * here so the whole chain round-trips makedev(major, minor) */
  unsigned umajor = (dev >> 8) & 0xfff;
  unsigned uminor = dev & 0xff;
  dev = ((dev_t)umajor << 16) | uminor;
  if (fs->fsops->mknod(path, mode, dev) < 0) {
    printf("sys_mknod: fsops->mknod failed\n");
    return -1;
  }
  return 0;
}
/**
 * @brief  The system call mknod() creates a filesystem node (file, device
       special file, or named pipe) named pathname, with attributes
       specified by mode and dev.
 * 
 * @property int mknod(const char *pathname, mode_t mode, dev_t dev);
 * @param pathname the path to the file to be created
 * @param mode the file type and permissions
 * @param dev the device number, including major and minor numbers
 * @return mknod() and mknodat() return zero on success.  On error, -1 is
       returned and errno is set to indicate the error.
 */
uint64 sys_mknod(void)
{

  mode_t mode;
  dev_t dev;
  char path[MAXPATH];
  arguint32(1, &mode);
  arguint32(2, &dev);
  if(argstr(0, path, MAXPATH) < 0) {
    printf("sys_mknod: argstr failed\n");
    return -1;
  }
  return generic_mknod(path, mode, dev);
}

/**
 * @brief create a filesystem node
 * 
 * @property int mknodat(int dirfd, const char *pathname, mode_t mode, dev_t dev);
 * @return return 0 on success, -1 on error
 */
uint64 sys_mknodat(void) {
  int dirfd;
  char path[MAXPATH];
  mode_t mode;
  dev_t dev;
  char abs_path[MAXPATH];

  argint(0, &dirfd);
  arguint32(2, &mode);
  arguint32(3, &dev);
  if(argstr(1, path, MAXPATH) < 0) {
    printf("sys_mknodat: argstr failed\n");
    return -1;
  }
  if (get_abpath_from_dirfd(path, dirfd, abs_path) < 0)
    return -1;
  printf("sys_mknodat: abs_path = %s\n", abs_path);

  return generic_mknod(abs_path, mode, dev);
}

/**
 * @brief chdir() changes the current working directory of the calling
       process to the directory specified in path.

 * @property int chdir(const char *path);
 * @return  On success, zero is returned.  On error, -1 is returned, and errno
       is set to indicate the error.
 */
uint64 sys_chdir(void)
{
  char path[MAXPATH];
  struct proc *p = myproc();
  char *cwd = p->cinfo->path;
  char abs_path[MAXPATH];
  struct vfs_filesystem *fs = NULL;
  if(argstr(0, path, MAXPATH) < 0)
    return -1;
  /* the join is bounds-checked now; the old strlen() check ran after
   * the buffer had already been overrun */
  if (get_absolute_path(path, cwd, abs_path, sizeof(abs_path)) < 0) {
    printf("sys_chdir: path too long\n");
    return -1;
  }
  fs = vfs_resolve_fs(abs_path);

  if(strlen(abs_path) >= MAXPATH) {
    printf("sys_chdir: path too long\n");
    return -1;
  }
  if (fs == NULL) {
    printf("sys_chdir: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->isdir == NULL) {
    printf("sys_chdir: fsops->isdir is NULL\n");
    return -1;
  }
  if (!fs->fsops->isdir(abs_path)) {
    printf("sys_chdir: fsops->isdir failed\n");
    return -1;
  }

  // check over
  strncpy(cwd, abs_path, MAXPATH);
  return 0;

}
uint64 sys_execve(void){
// come in like:
// # execve(path, argv, envp)
// where path is stored in a0, argv in a1 and envp in a2
  char path[MAXPATH], *argv[MAXARG], *envp[MAXENV];
  int i;
  int retbad = -EFAULT; /* set to -E2BIG when argv/env overflows */
  uint64 uargv, uarg, uenvp, uenv = 0;

  // copy path and argv from user space to kernel space
  argaddr(1, &uargv);
  if(argstr(0, path, MAXPATH) < 0) {
    return -1;
  }
  argaddr(2, &uenvp);

  memset(envp, 0, sizeof(envp));
  for(i=0;; i++){
    if(i >= NELEM(envp)){
      retbad = -E2BIG;
      goto badenv;
    }
    if(uenvp) {
      if(fetchaddr(uenvp+sizeof(uint64)*i, (uint64*)&uenv) < 0){
        goto badenv;
      }
    }

    if(uenv == 0){
      envp[i] = 0;
      break;
    }
    envp[i] = kalloc();
    if(envp[i] == 0)
      goto badenv;
    if(fetchstr(uenv, envp[i], PGSIZE) < 0)
      goto badenv;
  }

  memset(argv, 0, sizeof(argv));

  for(i=0;; i++){
    if(i >= NELEM(argv)){
      retbad = -E2BIG;
      goto bad;
    }
    if(fetchaddr(uargv+sizeof(uint64)*i, (uint64*)&uarg) < 0){
      goto bad;
    }
    if(uarg == 0){
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if(argv[i] == 0)
      goto bad;
    if(fetchstr(uarg, argv[i], PGSIZE) < 0) 
      goto bad;
}

// now path and argv holds the user's args
int ret = execve(path, argv, envp);

// free the temporary memory then return
for(i = 0; i < NELEM(argv) && argv[i] != 0; i++) {
  kfree(argv[i]);
}

for(i = 0; i < NELEM(envp) && envp[i] != 0; i++) {
  kfree(envp[i]);
}

return ret;

bad:
for(i = 0; i < NELEM(argv) && argv[i] != 0; i++)
  kfree(argv[i]);
return retbad;
badenv:
for(i = 0; i < NELEM(envp) && envp[i] != 0; i++)
  kfree(envp[i]);
return retbad;
}

uint64
sys_pipe(void)
{
  uint64 fdarray; // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc *p = myproc();

  argaddr(0, &fdarray);
  if(pipealloc(&rf, &wf) < 0)
    return -1;
  fd0 = -1;
  if((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0){
    // the fd0 may have been put in the ofile array when fd1 not, so we need to clean it up
    if(fd0 >= 0)
      p->fdt->ofile[fd0] = 0;
    fileclose(rf, fd0 < 0 ? 0 : 1);
    fileclose(wf, fd1 < 0 ? 0 : 1);
    return -1;
  }
  if(copyout(p->mm->pagetable, fdarray, (char*)&fd0, sizeof(fd0)) < 0 ||
     copyout(p->mm->pagetable, fdarray+sizeof(fd0), (char *)&fd1, sizeof(fd1)) < 0){
    p->fdt->ofile[fd0] = 0;
    p->fdt->ofile[fd1] = 0;
    fileclose(rf, 1);
    fileclose(wf, 1);
    return -1;
  }
#ifdef __SYS_PIPE
  Log("sys_pipe: rf_fd=%d, wf_fd=%d", fd0, fd1);
#endif
  return 0;
}

/* socketpair(2): AF_UNIX/SOCK_STREAM only -- a pair of
 * cross-connected pipes (sockpairalloc in pipe.c). Full duplex:
 * reads on one end return what the peer wrote on the other. */
uint64
sys_socketpair(void)
{
  int domain, type, protocol;
  uint64 sv;
  struct file *f0, *f1;
  int fd0, fd1;
  struct proc *p = myproc();

  argint(0, &domain);
  argint(1, &type);
  argint(2, &protocol);
  argaddr(3, &sv);
  if(sv == 0)
    return -EINVAL;
  if(domain != AF_UNIX || type != SOCK_STREAM || protocol != 0)
    return -ENOTSUP;
  if(sockpairalloc(&f0, &f1) < 0)
    return -1;
  fd0 = -1;
  if((fd0 = fdalloc(f0)) < 0 || (fd1 = fdalloc(f1)) < 0){
    // the fd0 may have been put in the ofile array when fd1 not, so we need to clean it up
    if(fd0 >= 0)
      p->fdt->ofile[fd0] = 0;
    fileclose(f0, fd0 < 0 ? 0 : 1);
    fileclose(f1, fd1 < 0 ? 0 : 1);
    return -1;
  }
  if(copyout(p->mm->pagetable, sv, (char*)&fd0, sizeof(fd0)) < 0 ||
     copyout(p->mm->pagetable, sv + sizeof(fd1), (char*)&fd1, sizeof(fd1)) < 0){
    p->fdt->ofile[fd0] = 0;
    p->fdt->ofile[fd1] = 0;
    fileclose(f0, 1);
    fileclose(f1, 1);
    return -1;
  }
  return 0;
}

/* ---- AF_INET loopback sockets (kernel/ipc/socket.c) --------------- */

static int
sockaddr_in_copyin(struct proc *p, uint64 uaddr, int len,
                   struct ksockaddr_in *sa)
{
  if(uaddr == 0)
    return -EFAULT;
  if(len < (int)sizeof(*sa))
    return -EINVAL;
  if(copyin(p->mm->pagetable, (char *)sa, uaddr, sizeof(*sa)) < 0)
    return -EFAULT;
  return 0;
}

/* socket(2): AF_INET SOCK_STREAM/SOCK_DGRAM (loopback only) */
uint64
sys_socket(void)
{
  int domain, type, protocol;
  struct file *f;
  int fd;

  argint(0, &domain);
  argint(1, &type);
  argint(2, &protocol);
  if(domain != AF_INET)
    return -EAFNOSUPPORT;
  type &= 0xf; /* SOCK_CLOEXEC/SOCK_NONBLOCK ignored: no exec, no async */
  if(type == SOCK_STREAM && protocol != 0 && protocol != IPPROTO_TCP)
    return -EPROTONOSUPPORT;
  if(type == SOCK_DGRAM && protocol != 0 && protocol != IPPROTO_UDP)
    return -EPROTONOSUPPORT;
  if(sock_alloc(type, &f) < 0)
    return -EPROTONOSUPPORT;
  if((fd = fdalloc(f)) < 0)
    return -EMFILE;
  return fd;
}

/* bind(2) */
uint64
sys_bind(void)
{
  struct proc *p = myproc();
  struct file *f;
  uint64 uaddr;
  int len;
  struct ksockaddr_in sa;

  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(1, &uaddr);
  argint(2, &len);
  {
    int r = sockaddr_in_copyin(p, uaddr, len, &sa);
    if(r < 0)
      return r;
  }
  return sock_bind(f, &sa);
}

/* listen(2) */
uint64
sys_listen(void)
{
  struct file *f;
  int fd, backlog;

  argint(0, &fd);
  argint(1, &backlog);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  return sock_listen(f, backlog);
}

/* accept(2)/accept4(2): is4 gates the extra flags argument */
static uint64
do_accept(int is4)
{
  struct proc *p = myproc();
  struct file *f, *nf;
  uint64 uaddr, ulen;
  int fd, flags = 0;
  struct ksockaddr_in peer;
  int r;

  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(1, &uaddr);
  argaddr(2, &ulen);
  if(is4)
    argint(3, &flags);
  if((r = sock_accept(f, &nf, &peer)) < 0)
    return r;
  if((fd = fdalloc(nf)) < 0) {
    fileclose(nf, 0);
    return -EMFILE;
  }
  if(uaddr && ulen) {
    if(copyout(p->mm->pagetable, uaddr, (char *)&peer, sizeof(peer)) < 0) {
      p->fdt->ofile[fd] = 0;
      fileclose(nf, 1);
      return -EFAULT;
    }
    if(copyout(p->mm->pagetable, ulen, (char *)&(int){sizeof(peer)}, sizeof(int)) < 0) {
      p->fdt->ofile[fd] = 0;
      fileclose(nf, 1);
      return -EFAULT;
    }
  }
  return fd;
}

uint64
sys_accept(void)
{
  return do_accept(0);
}

uint64
sys_accept4(void)
{
  return do_accept(1);
}

/* connect(2) */
uint64
sys_connect(void)
{
  struct proc *p = myproc();
  struct file *f;
  uint64 uaddr;
  int fd, len;
  struct ksockaddr_in sa;

  argint(0, &fd);
  argint(2, &len);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(1, &uaddr);
  {
    int r = sockaddr_in_copyin(p, uaddr, len, &sa);
    if(r < 0)
      return r;
  }
  return sock_connect(f, &sa);
}

/* getsockname(2)/getpeername(2) */
static uint64
do_sockname(int peer)
{
  struct proc *p = myproc();
  struct file *f;
  uint64 uaddr, ulen;
  struct ksockaddr_in sa;
  int r;

  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(1, &uaddr);
  argaddr(2, &ulen);
  if(uaddr == 0 || ulen == 0)
    return -EFAULT;
  r = peer ? sock_getpeer(f, &sa) : sock_getname(f, &sa);
  if(r < 0)
    return r;
  if(copyout(p->mm->pagetable, uaddr, (char *)&sa, sizeof(sa)) < 0)
    return -EFAULT;
  if(copyout(p->mm->pagetable, ulen, (char *)&(int){sizeof(sa)}, sizeof(int)) < 0)
    return -EFAULT;
  return 0;
}

uint64
sys_getsockname(void)
{
  return do_sockname(0);
}

uint64
sys_getpeername(void)
{
  return do_sockname(1);
}

/* sendto(2) (send(2) is glibc sendto with a NULL address) */
uint64
sys_sendto(void)
{
  struct proc *p = myproc();
  struct file *f;
  uint64 buf, uaddr;
  int fd, len, flags, addrlen;
  struct ksockaddr_in sa, *sap = 0;

  argint(0, &fd);
  argint(2, &len);
  argint(3, &flags);
  argint(5, &addrlen);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(1, &buf);
  argaddr(4, &uaddr);
  if(flags & ~0x40) /* allow MSG_DONTWAIT, reject the rest */
    return -EOPNOTSUPP;
  if(uaddr) {
    int r = sockaddr_in_copyin(p, uaddr, addrlen, &sa);
    if(r < 0)
      return r;
    sap = &sa;
  }
  return sock_sendto(f, 1, buf, len, sap);
}

/* recvfrom(2) (recv(2) is glibc recvfrom with NULL addresses) */
uint64
sys_recvfrom(void)
{
  struct proc *p = myproc();
  struct file *f;
  uint64 buf, uaddr, ulen;
  int fd, len, flags;
  struct ksockaddr_in from, *fromp = 0;
  int r;

  argint(0, &fd);
  argint(2, &len);
  argint(3, &flags);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(1, &buf);
  argaddr(4, &uaddr);
  argaddr(5, &ulen);
  if(flags & ~0x40)
    return -EOPNOTSUPP;
  if(uaddr)
    fromp = &from;
  r = sock_recvfrom(f, 1, buf, len, fromp);
  if(r < 0)
    return r;
  if(uaddr && ulen) {
    if(copyout(p->mm->pagetable, uaddr, (char *)&from, sizeof(from)) < 0)
      return -EFAULT;
    if(copyout(p->mm->pagetable, ulen, (char *)&(int){sizeof(from)}, sizeof(int)) < 0)
      return -EFAULT;
  }
  return r;
}

/* setsockopt(2): accept the common options, store nothing (there is
 * no Nagle algorithm, no buffers to resize and no address reuse
 * policy on this stack) */
uint64
sys_setsockopt(void)
{
  struct file *f;
  int fd, level, optname;
  uint64 optval;
  int optlen;

  argint(0, &fd);
  argint(1, &level);
  argint(2, &optname);
  argint(4, &optlen);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(3, &optval);
  if(f->type != FD_SOCKET)
    return -ENOTSOCK;
  if((level == SOL_SOCKET &&
      (optname == SO_REUSEADDR || optname == SO_RCVBUF ||
       optname == SO_SNDBUF || optname == SO_KEEPALIVE)) ||
     (level == IPPROTO_TCP && optname == TCP_NODELAY))
    return 0;
  return -ENOPROTOOPT;
}

/* getsockopt(2): SO_TYPE and SO_ERROR are answerable */
uint64
sys_getsockopt(void)
{
  struct proc *p = myproc();
  struct file *f;
  int fd, level, optname, val;
  uint64 optval, optlen;

  argint(0, &fd);
  argint(1, &level);
  argint(2, &optname);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  argaddr(3, &optval);
  argaddr(4, &optlen);
  if(f->type != FD_SOCKET)
    return -ENOTSOCK;
  if(level == SOL_SOCKET && optname == SO_TYPE) {
    val = sock_type(f);
  } else if(level == SOL_SOCKET && optname == SO_ERROR) {
    val = 0;
  } else {
    return -ENOPROTOOPT;
  }
  if(optval == 0 || optlen == 0)
    return -EFAULT;
  if(copyout(p->mm->pagetable, optval, (char *)&val, sizeof(val)) < 0 ||
     copyout(p->mm->pagetable, optlen, (char *)&(int){sizeof(val)}, sizeof(int)) < 0)
    return -EFAULT;
  return 0;
}

/* shutdown(2) */
uint64
sys_shutdown(void)
{
  struct file *f;
  int fd, how;

  argint(0, &fd);
  argint(1, &how);
  if(argfd(0, 0, &f) < 0)
    return -EBADF;
  return sock_shutdown(f, how);
}


/* mount(2) (the mount batch): mount the ext4 filesystem living on
 * the block device named by `source` at directory `target`. Only
 * ext4 on the extra virtio disks is supported:
 *   - the source must be a block special file whose rdev decodes
 *     to major BLOCKMAJOR (blockdev.c) -- the unit (disk) is its
 *     minor number; mknod the node first (makedev(1, N), N >= 1)
 *   - the target directory must live on an already-mounted fs
 *     (lwext4 routes paths by mount-point prefix, so nested mounts
 *     work; the root's "/" is unit 0 and not remountable)
 * The flags/data args are ignored (MS_RDONLY et al. unsupported). */
uint64 sys_mount() {
  char src[MAXPATH], dir[MAXPATH], fstype[16];
  int flags;
  uint64 data;

  if(argstr(0, src, MAXPATH) < 0)
    return -EFAULT;
  if(argstr(1, dir, MAXPATH) < 0)
    return -EFAULT;
  if(argstr(2, fstype, sizeof(fstype)) < 0)
    return -EFAULT;
  argint(3, &flags);
  argaddr(4, &data);
  (void)flags; (void)data;

  if(fstype[0] != '\0' && strncmp(fstype, "ext4", sizeof(fstype)) != 0)
    return -ENODEV;

  /* resolve the source to a disk unit via its inode: the rdev
   * round-trips mknod's makedev(major, minor) (generic_mknod
   * normalizes the encoding on the way in, generic_fstat's
   * linux_encode_rdev restores it on the way out) */
  char abs_path[MAXPATH] = {0};
  struct kstat kbuf;
  if(get_abpath_from_dirfd(src, AT_FDCWD, abs_path) < 0)
    return -EINVAL;
  int r;
  if((r = generic_fstat(abs_path, &kbuf)) != 0)
    return -r;
  if((kbuf.st_mode & S_IFMT) != S_IFBLK)
    return -ENOTBLK;
  unsigned bmajor = (kbuf.st_rdev >> 8) & 0xfff;
  unsigned bminor = kbuf.st_rdev & 0xff;
  if(bmajor != BLOCKMAJOR)
    return -ENOTBLK;
  int unit = bminor;
  if(unit < 1)
    return -EINVAL;   /* unit 0 is the root disk, already mounted */

  /* the target must be a directory on a mounted filesystem (the
   * mount table below needs a live fs type to resolve paths) */
  struct vfs_filesystem *fs = vfs_resolve_fs(dir);
  if(fs == 0)
    return -ENOENT;

  /* lwext4 keys its mount points by a path with a trailing '/'
   * (ext4.c rejects anything else with ENOTSUP); normalize here and
   * hand the vfs table the user's original form */
  char lw_dir[MAXPATH];
  strncpy(lw_dir, dir, MAXPATH - 1);
  lw_dir[MAXPATH - 1] = '\0';
  int dlen = strlen(lw_dir);
  if(dlen + 1 >= MAXPATH)
    return -EINVAL;
  if(lw_dir[dlen - 1] != '/') {
    lw_dir[dlen] = '/';
    lw_dir[dlen + 1] = '\0';
  }

  /* bring the disk's driver + transport up, mount ext4, record the
   * mount point (vfs_resolve_fs routes paths by longest prefix) */
  virtio_disk_init(unit);
  if(ext4_mount_unit(unit, lw_dir) < 0)
    return -EBUSY;
  if(vfs_mount(fs, dir) < 0)
    return -ENOMEM;
  return 0;
}

/* umount2(2): flush + tear down the ext4 mount at `target` and
 * drop its mount-table record (MS_* flags ignored) */
uint64 sys_umount2() {
  char dir[MAXPATH];
  int flags;

  if(argstr(0, dir, MAXPATH) < 0)
    return -EFAULT;
  argint(1, &flags);
  (void)flags;

  /* only real mount points, never the root */
  if(strncmp(dir, "/", MAXPATH) == 0)
    return -EINVAL;
  if(vfs_resolve_fs(dir) == 0)
    return -ENOENT;

  /* same trailing-'/' normalization as sys_mount: lwext4 stored
   * the mount point with the slash, ext4_umount matches on it */
  char lw_dir[MAXPATH];
  strncpy(lw_dir, dir, MAXPATH - 1);
  lw_dir[MAXPATH - 1] = '\0';
  int dlen = strlen(lw_dir);
  if(dlen + 1 >= MAXPATH)
    return -EINVAL;
  if(lw_dir[dlen - 1] != '/') {
    lw_dir[dlen] = '/';
    lw_dir[dlen + 1] = '\0';
  }

  /* ext4_umount_unit guards the teardown: a umount of an
   * already-unmounted point must fail here, not reach lwext4 (the
   * raw ext4_umount matches unmounted s_mp entries by name alone
   * and re-runs ext4_fs_fini/bcache_fini on torn-down state) */
  if(ext4_umount_unit(lw_dir) < 0)
    return -ENOENT;
  if(vfs_unmount(dir) < 0)
    return -EINVAL;
  return 0;
}

static void set_omode(struct file *f, int omode) {
  if(!(omode & O_WRONLY) )
  SET_READABLE(f->flags);
  if((omode & O_WRONLY) || (omode & O_RDWR))
  SET_WRITABLE(f->flags);
};

// To open console device.
uint64
sys_dev(void)
{
    int fd, omode;
    int major, minor;
    struct file *f;

    argint(0, &omode);
    argint(1, &major);
    argint(2, &minor);

    if (major < 0 || major >= NDEV)
        return -1;

    if ((f = filealloc()) == NULL)
        return -ENFILE; /* system file table full */
    if ((fd = fdalloc(f)) < 0)
    {
        fileclose(f, 0);
        return fd;
    }

    f->type = FD_DEVICE;
    f->major = major;
    set_omode(f, omode);
    myproc()->fdt->ofile[fd] = f;
    return fd;
}


// static int fileread_com(struct file *f, int user_dst, uint64 addr, uint off, uint n, int *rcnt)
// {
//   int r = 0;

//   if(!IS_READABLE(f->flags))
//     return -1;

//   if(f->type == FD_PIPE){
//     r = piperead(f->pipe, user_dst, addr, n);
//   } else if(f->type == FD_DEVICE){
//     if(f->major < 0 || f->major >= NDEV || !devsw[f->major].read)
//       return -1;
//     r = devsw[f->major].read(1, addr, n);
//   } else if(f->type == FD_INODE){
//     f->fops->read(f, user_dst, addr, off, n, &r);
//   } else {
//     Log("file %p type = %d", f, f->type);
//     panic("fileread");
//   }

//   return 0;
// }

/**
 * @brief generic_open - open a file in the filesystem
 * 
 * @param path absolute path to the file to be opened
 * @param flags flags for opening the file
 * @param omode open mode
 * @return file descriptor on success, -1 on error
 */
uint64 generic_open(char *path, int flags, int omode) {
  struct vfs_filesystem *fs = vfs_resolve_fs(path);
  struct file *f;
  int fd;
  int r = -1;
  if((f = filealloc()) == NULL) {
    return -ENFILE; /* system file table full */
  }
  if((fd = fdalloc(f)) < 0) {
    fileclose(f, 0);
    return fd;
  }
  // if(strcmp(path, "/usr/lib/riscv64-linux-gnu/gconv/gconv-modules.cache") == 0) {
  //   Warn("generic_open: trying to open /usr/lib/riscv64-linux-gnu/gconv/gconv-modules.cache, this is not supported yet");
  //   path = "/dev/null";
  //   // f->major = 0;
  //   // f->type = FD_DEVICE;
  //   // f->fops->read = fileread_com;
  //   // return fd;
  // }
  if (fs == NULL) {
    printf("FS type not found\n");
    return -1;
  }
  if(fs->fops->open == NULL) {
    printf("fsops->open is NULL\n");
    return -1;
  }
  
  f->flags |= flags;
  f->fops = fs->fops;
  set_omode(f, omode);
  if(strcmp(path, "/musl/dlopen_dso.so") == 0) {
    path = "musl/lib//musl/dlopen_dso.so";
  }
  strcpy(f->info.path, path);
  if ((r = fs->fops->open(f, path, flags)) < 0) {
    fileclose(f, 1);
    myproc()->fdt->ofile[fd] = 0;
    // printf("fsops->open failed, path %s\n", path);
    return r;
  }

  return fd;
}
uint64 sys_openat(void) {
// int openat(int dirfd, const char *pathname, int flags, mode_t mode);
  char path[MAXPATH];
  char abs_path[MAXPATH];
  int dirfd, flags, omode;
  int r = 0;
  argint(0, &dirfd);
  if(argstr(1, path, MAXPATH) < 0)
    return -1;
  argint(2, &flags);
  argint(3, &omode);

  // printf("[sys_openat] dirfd = %d, path = %s, flags = %d, omode = %d\n", dirfd, path, flags, omode);
  if (get_abpath_from_dirfd(path, dirfd, abs_path) < 0)
    return -1;
  if((r = generic_open(abs_path, flags, omode)) < 0) {
    return r;
  }

  return r;
}

uint64
sys_open(void)
{
  char path[MAXPATH];
  int flags, omode;
  int r;

  if(argstr(0, path, MAXPATH) < 0)
    return -1;
  argint(1, &flags);
  argint(2, &omode);
  // printf("[sys_open] path = %s, flags = %d, omode = %d\n", path, flags, omode);
  if((r = generic_open(path, flags, omode)) < 0) {
    return -1;
  }
  return r;
}


/**
 * 
 * @brief  places the contents of the symbolic link path in the buffer buf, which has size bufsiz. TODO!!
 * 
 * @return On success, it returns the number of bytes placed in buf. On error, -1 is returned and errno is set to indicate the error.
 */
uint64 sys_readlinkat() {
// int readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsiz);
  char path[MAXPATH];
  char abs_path[MAXPATH];
  int dirfd;
  uint64 ubuf;
  uint64 bufsiz;
  char kbuf[MAXPATH];
  size_t rcnt = 0;

  argint(0, &dirfd);
  if(argstr(1, path, MAXPATH) < 0)
    return -1;
  argaddr(2, &ubuf);
  arguint64(3, &bufsiz);
  if(ubuf == 0 || bufsiz == 0)
    return -1;
  if(get_abpath_from_dirfd(path, dirfd, abs_path) < 0)
    return -1;
  /* was an empty stub returning 0 ("success", empty target) */
  int r = ext4_vreadlink(abs_path, kbuf, bufsiz < MAXPATH ? bufsiz : MAXPATH,
                         &rcnt);
  if(r != EOK)
    return -r; /* real errno (ENOENT/EINVAL), was a bare -1 (EPERM) */
  if(rcnt == 0)
    return -1; /* not a symlink / no target */
  if(copyout(myproc()->mm->pagetable, ubuf, kbuf, rcnt) < 0)
    return -1;
  return rcnt;
}


uint64 generic_fstat(char *path, __kernel_space struct kstat *buf) {
  struct vfs_filesystem *fs = vfs_resolve_fs(path);
  int r = 0;
  if (fs == NULL) {
      printf("FS type not found\n");
      return EINVAL;
  }
  if(fs->fsops->fstat == NULL) {
      printf("fsops->fstat is NULL\n");
      return EINVAL;
  }
  if ((r = fs->fsops->fstat(path, buf)) != EOK) {
      // printf("fsops->fstat failed, r = %d\n", r);
      return r;
  }
  return r;
}
/**
 * @brief These functions return information about a file.
 * @param dirfd The file descriptor of the directory in which the file is located.
 * @param pathname The name of the file.
 * @param buf A pointer to a stat structure where the information will be stored.
 * @param flags The flags that control the behavior of the function. The only flag that is currently defined is AT_SYMLINK_NOFOLLOW, which prevents following symbolic links.
 * @attention If the pathname given in pathname is relative, then it is interpreted relative to the directory referred to by the file descriptor dirfd (rather than relative to the current working directory of the calling process
 * 
 * 
 * @return On success, fstatat() returns 0. On error, -1 is returned and errno is set to indicate the error. 
 */
uint64 sys_fstatat() {
  // int fstatat(int dirfd, const char *pathname, struct stat *buf, int flags);

  char pathname[MAXPATH];
  int dirfd, flags, r;
  uint64 statbuf;
  char abs_path[MAXPATH] = {0};

  argint(0, &dirfd);
  if (argstr(1, pathname, MAXPATH) < 0) {
      return -1;
  }
  argaddr(2, &statbuf);
  argint(3, &flags);

  if (get_abpath_from_dirfd(pathname, dirfd, abs_path) < 0)
    return -1;
  struct kstat kbuf;
  if((r = generic_fstat(abs_path, &kbuf)) != EOK) {
      // printf("[sys_fstatat] generic_fstat failed\n");
      return -r;
  }
  if (copyout(myproc()->mm->pagetable, statbuf, (char *)&kbuf, sizeof(kbuf)) < 0) {
      printf("[sys_fstatat] copyout failed\n");
      return -ENOMEM;
  }
  return 0;
}

uint64
sys_fstat(void)
{
  struct file *f;
  uint64 st; // user pointer to struct stat
  struct kstat kbuf;
  argaddr(1, &st);
  if(argfd(0, 0, &f) < 0)
    return -1;
  if(f->type == FD_DEVICE) {
    /* Device files have no on-disk path: routing them through
     * generic_fstat(f->info.path) printed a failure on every fstat of
     * stdin/stdout (every static-glibc program does this at startup)
     * and returned -1. Synthesize a character-device kstat instead. */
    memset(&kbuf, 0, sizeof(kbuf));
    kbuf.st_mode = S_IFCHR | 0666;
    kbuf.st_rdev = f->major;
    kbuf.st_nlink = 1;
    kbuf.st_blksize = PGSIZE;
  } else if(generic_fstat(f->info.path, &kbuf) != 0) {
    printf("[sys_fstat] generic_fstat failed\n");
    return -1;
  }
  if (copyout(myproc()->mm->pagetable, st, (char *)&kbuf, sizeof(kbuf)) < 0) {
    printf("[sys_fstat] copyout failed\n");
    return -1;
  }
  return 0;
}

/**
 * @brief getcwd - get current working directory
 * 
 * @return        On success, these functions return a pointer to a string
       containing the pathname of the current working directory.  In the
       case of getcwd() and getwd() this is the same value as buf.

       On failure, these functions return NULL, and errno is set to
       indicate the error.  The contents of the array pointed to by buf
       are undefined on error.
 */
/* statx(2) (b11): glibc-loongarch routes stat/lstat/fstatat (and
 * fstat via AT_EMPTY_PATH -- the shell's PATH search, ls, every
 * libc) through statx: the arch has no legacy stat syscall numbers,
 * so ENOSYS here made every bare command fail with
 * "Function not implemented". Semantics: dirfd-relative lookup like
 * sys_fstatat, an empty pathname with AT_EMPTY_PATH stats the fd
 * like sys_fstat (glibc's fstat), and the requested mask is
 * ignored -- the whole kstat is reported with STATX_BASIC_STATS.
 * Device ids are reported through the statx major/minor pair;
 * our kstat dev numbers are small, so they ride the minor field. */
uint64 sys_statx() {
  int dirfd, flags;
  char pathname[MAXPATH];
  uint64 statxbuf;
  struct kstat kbuf;
  struct statx xbuf;

  argint(0, &dirfd);
  if (argstr(1, pathname, MAXPATH) < 0)
    return -EFAULT;
  argint(2, &flags);
  /* arg 3: mask, ignored (see above) */
  argaddr(4, &statxbuf);

  if (pathname[0] == '\0' && (flags & 0x1000 /* AT_EMPTY_PATH */)) {
    struct file *f;
    if (argfd(0, 0, &f) < 0)
      return -EBADF;
    if (f->type == FD_DEVICE) {
      /* same character-device synthesis as sys_fstat: there is no
       * on-disk path for the console devices */
      memset(&kbuf, 0, sizeof(kbuf));
      kbuf.st_mode = S_IFCHR | 0666;
      kbuf.st_rdev = f->major;
      kbuf.st_nlink = 1;
      kbuf.st_blksize = PGSIZE;
    } else if (generic_fstat(f->info.path, &kbuf) != 0) {
      return -ENOENT;
    }
  } else {
    char abs_path[MAXPATH] = {0};
    if (get_abpath_from_dirfd(pathname, dirfd, abs_path) < 0)
      return -EINVAL;
    int r;
    if ((r = generic_fstat(abs_path, &kbuf)) != 0)
      return -r;
  }

  memset(&xbuf, 0, sizeof(xbuf));
  xbuf.stx_mask = STATX_BASIC_STATS;
  xbuf.stx_blksize = kbuf.st_blksize ? kbuf.st_blksize : PGSIZE;
  xbuf.stx_nlink = kbuf.st_nlink;
  xbuf.stx_uid = kbuf.st_uid;
  xbuf.stx_gid = kbuf.st_gid;
  xbuf.stx_mode = kbuf.st_mode;
  xbuf.stx_ino = kbuf.st_ino;
  xbuf.stx_size = kbuf.st_size;
  xbuf.stx_blocks = kbuf.st_blocks;
  xbuf.stx_atime.tv_sec = kbuf.st_atime_sec;
  xbuf.stx_atime.tv_nsec = kbuf.st_atime_nsec;
  xbuf.stx_ctime.tv_sec = kbuf.st_ctime_sec;
  xbuf.stx_ctime.tv_nsec = kbuf.st_ctime_nsec;
  xbuf.stx_mtime.tv_sec = kbuf.st_mtime_sec;
  xbuf.stx_mtime.tv_nsec = kbuf.st_mtime_nsec;
  xbuf.stx_rdev_major = kbuf.st_rdev >> 8;
  xbuf.stx_rdev_minor = kbuf.st_rdev & 0xff;
  xbuf.stx_dev_major = kbuf.st_dev >> 8;
  xbuf.stx_dev_minor = kbuf.st_dev & 0xff;

  if (copyout(myproc()->mm->pagetable, statxbuf, (char *)&xbuf, sizeof(xbuf)) < 0)
    return -EFAULT;
  return 0;
}

uint64 sys_getcwd() {
  // char *getcwd(char *buf, size_t size);
  uint64 addr;
  int size, len;
  argaddr(0, &addr);
  argint(1, &size);
  if(size < 0)
    return -EINVAL;
  /* Linux semantics: return the number of bytes written (path +
   * NUL), -ERANGE when the caller's buffer cannot hold the path.
   * The old code rejected size > MAXPATH outright -- a perfectly
   * legal big caller buffer made the syscall fail (return 0), and
   * glibc then fell back to its userspace walk-up algorithm, which
   * produced garbage paths on this kernel. Copy ONLY len+1 bytes:
   * copying `size` bytes over-read the MAXPATH-sized path array. */
  len = strlen(myproc()->cinfo->path);
  if(len + 1 > size)
    return -ERANGE;
  if (copyout(myproc()->mm->pagetable, addr, myproc()->cinfo->path, len + 1) < 0) {
    return -EFAULT;
  }
  return len + 1;
}

/**
 * @brief    The ioctl() system call manipulates the underlying device
       parameters of special files.  In particular, many operating
       characteristics of character special files (e.g., terminals) may
       be controlled with ioctl() operations.  The argument fd must be an
       open file descriptor.

       The second argument is a device-dependent operation code.  The
       third argument is an untyped pointer to memory.  It's
       traditionally char *argp (from the days before void * was valid
       C), and will be so named for this discussion.

       An ioctl() op has encoded in it whether the argument is an in
       parameter or out parameter, and the size of the argument argp in
       bytes.  Macros and defines used in specifying an ioctl() op are
       located in the file <sys/ioctl.h>. 
 * 
 * @return  Usually, on success zero is returned.  A few ioctl() operations
       use the return value as an output parameter and return a
       nonnegative value on success.  On error, -1 is returned, and errno
       is set to indicate the error.
 */
uint64 sys_ioctl(void) {
  // int ioctl(int fd, unsigned long op, ...);  /* glibc, BSD */
  // int ioctl(int fd, int op, ...);            /* musl, other UNIX */
  struct file *f;
  int fd;
  unsigned long op;
  uint64 arg;
  if (argfd(0, &fd, &f) < 0) {
      return -1;
  }
  argulong(1, &op);
  arguint64(2, &arg);
  // printf("[sys_ioctl] fd = %d, op = 0x%x, arg = 0x%x\n", fd, op, arg);
  return do_ioctl(f, op, arg);
  // return -1;
}

uint64 sys_fcntl(void) {
  // int fcntl(int fd, int cmd, ... /* arg */ );
  struct file *f;
  int fd;
  int cmd;
  uint64 arg;
  if (argfd(0, &fd, &f) < 0) {
      return -1;
  }
  argint(1, &cmd);
  arguint64(2, &arg);
  return do_fcntl(f, cmd, arg);
}

/**
 * @brief getdents - read several directory entries from a directory
 * 
 * @property int getdents(unsigned int fd, struct linux_dirent *dirp,unsigned int count);
 * @return 
 *     On success, the number of bytes read is returned (zero indicates
       end of file), and the file position is advanced by this number.
       It is not an error if this number is smaller than the number of
       bytes requested; this may happen for example because fewer bytes
       are actually available right now (maybe because we were close to
       end-of-file, or because we are reading from a pipe, or from a
       terminal), or because read() was interrupted by a signal.  See
       also NOTES.

       On success, the number of bytes read is returned. On end of directory, 0 is returned. On error, -1 is returned, and errno is set appropriately.
       On error, -1 is returned, and errno is set to indicate the error.
 */
uint64 sys_getdents64(void) {
  // int getdents(unsigned int fd, struct linux_dirent *dirp,unsigned int count);
  struct file *f;
  uint64 ubuf;
  uint64 count;
  char *kbuf;
  int r;

  argaddr(1, &ubuf);
  arguint64(2, &count);
  if(argfd(0, 0, &f) < 0)
    return -1;
  if(f->type != FD_DIR) {
    printf("sys_getdents64: not a directory fd\n");
    return -1;
  }
  if(f->fops == NULL || f->fops->getdents == NULL) {
    printf("sys_getdents64: fops->getdents is NULL\n");
    return -1;
  }

  /* One page of kernel scratch is enough: the VFS layer iterates the
   * directory in place and stops at the batch boundary, so any user
   * buffer size works (clamped to the page). This replaces the old
   * 'temporary' scheme that needed a kmalloc(count) larger than a
   * page and failed with ENOMEM for large buffers. */
  if(count > PGSIZE)
    count = PGSIZE;
  if((kbuf = kalloc()) == NULL) {
    printf("sys_getdents64: kalloc failed\n");
    return -1;
  }
  if((r = f->fops->getdents(f, (struct linux_dirent64 *)kbuf, count)) < 0) {
    kfree(kbuf);
    printf("sys_getdents64: fops->getdents failed\n");
    return -1;
  }
  if(r > 0 && copyout(myproc()->mm->pagetable, ubuf, kbuf, r) < 0) {
    kfree(kbuf);
    printf("sys_getdents64: copyout failed\n");
    return -1;
  }
  kfree(kbuf);
  return r;
}

int generic_writev(struct file *f, uint64 iov, int iovcnt) {
  size_t wcnt = 0;
  char *kvecs = NULL;
  if((kvecs = kmalloc(iovcnt * sizeof(struct iovec))) == NULL) {
    printf("generic_writev: kmalloc failed\n");
    return -1;
  }
  if(either_copyin(kvecs, 1, iov, iovcnt * sizeof(struct iovec)) < 0) {
    printf("generic_writev: either_copyin failed\n");
    goto bad;
  }
  if(f->type == FD_DIR) {
    printf("generic_writev: f->type is T_DIR\n");
    goto bad;
  } else if(f->type == FD_DEVICE || f->type == FD_PIPE) {
    struct iovec *kvec = (struct iovec *)kvecs;
    int wc = 0;
    for(int i = 0; i < iovcnt; i++)  {
      if(kvec[i].iov_len <= 0 || kvec[i].iov_base == 0) {
        continue;
      }
      if((wc = filewrite(f, 1, (uint64)kvec[i].iov_base, kvec[i].iov_len, f->fpos)) < 0) {
        printf("generic_writev: filewrite failed\n");
        goto bad;
      }
      wcnt += wc;
    }
  goto out;
  }

  // TODO:
  // path below maybe is duplicated
  // see generic_readv

  // inode-file writev
  if(f->fops == NULL) {
    printf("generic_writev: fops is NULL\n");
    goto bad;
  }
  if(f->fops->writev == NULL) {
    printf("generic_writev: fops->writev is NULL\n");
    goto bad;
  }
  if(f->fops->writev(f, 1, (uint64)kvecs, iovcnt, &wcnt) != EOK) {
    printf("generic_writev: fops->writev failed\n");
    goto bad;
  }
  if(wcnt < 0) {
    printf("generic_writev: wcnt < 0\n");
    goto bad;
  }
out:
  kfree(kvecs);
  return wcnt;
bad:
  kfree(kvecs);
  return -1;
}
/**
 * @brief The writev() system call writes iovcnt buffers of data described by iov to the file associated with the file descriptor fd ("gather output").
 * 
 * 
 * @return On success, writev() and pwritev() return the number of bytes written. On error, -1 is returned, and errno is set appropriately. 
 */
uint64 sys_writev(void) {
  // ssize_t writev(int fd, const struct iovec *iov, int iovcnt);
  struct file *f;
  uint64 iov;
  int iovcnt;
  int r = 0;
  int fd;
  argaddr(1, &iov);
  argint(2, &iovcnt);
  if(argfd(0, &fd, &f) < 0)
    return -1;
  if((r = generic_writev(f, iov, iovcnt)) < 0) {
    printf("sys_writev: generic_writev failed\n");
    return -1;
  }
  return r;
}


/**
 * @brief        faccessat — determine accessibility of a file relative to
       directory file descriptor
 * @property int faccessat(int fd, const char *path, int amode, int flag);
 * @return    Upon successful completion, these functions shall return 0.
       Otherwise, these functions shall return -1 and set errno to
       indicate the error.
 */
uint64 sys_faccessat(void) {
  int dirfd;
  int amode, flag;
  char path[MAXPATH], abs_path[MAXPATH];
  struct vfs_filesystem *fs = NULL;
  argint(0, &dirfd);
  if(argstr(1, path, MAXPATH) < 0) {
    printf("sys_faccessat: argstr failed\n");
    return -1;
  }
  argint(2, &amode);
  argint(3, &flag);
  if (get_abpath_from_dirfd(path, dirfd, abs_path) < 0)
    return -1;
  fs = vfs_resolve_fs(abs_path);
  if (fs == NULL) {
    printf("sys_faccessat: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->faccess == NULL) {
    printf("sys_faccessat: fsops->faccessat is NULL\n");
    return -1;
  }
  if (fs->fsops->faccess(abs_path, amode, flag) < 0) {
    // printf("sys_faccessat: fsops->faccessat failed\n");
    return -1;
  }
  return 0;
}

// static int file_exist(const char *path) {
//   struct vfs_filesystem *fs = vfs_resolve_fs(path);
//   if (fs == NULL) {
//     printf("file_exsit: vfs_resolve_fs failed\n");
//     return 0;
//   }
//   if(fs->fsops->file_exist == NULL) {
//     printf("file_exsit: fsops->file_exsit is NULL\n");
//     return 0;
//   }
//   return fs->fsops->file_exist(path);
// }

int generic_utimensat(int dirfd, __nullable char *pathname, __nullable struct timespec *times, int flags) {
  char abs_path[MAXPATH];
  struct vfs_filesystem *fs = NULL;
  int r = 0;

  if(flags & ~AT_SYMLINK_NOFOLLOW) {
    printf("generic_utimensat: flags & ~AT_SYMLINK_NOFOLLOW is not supported\n");
    return -1;
  }
  if (get_abpath_from_dirfd(pathname, dirfd, abs_path) < 0)
    return -1;
  
  // if(!file_exist(abs_path)) {
  //   // printf("generic_utimensat: file %s does not exist\n", abs_path);
  //   // return -1;

  //   // or create a new file if it does not exist?
  //   int flags = O_CREAT | O_RDWR;
  //   int omode = 0644; // default mode
  //   int fd = generic_open(abs_path, flags, omode);
  //   if(fd < 0) {
  //     printf("generic_utimensat: generic_open failed, abs_path = %s\n", abs_path);
  //     return -1;
  //   }
  //   // close the file descriptor
  //   struct file *f = myproc()->fdt->ofile[fd];
  //   fileclose(f, 1);
  //   myproc()->fdt->ofile[fd] = NULL; // clear the file descriptor
  //   // now we can set the timestamps
  // }

  fs = vfs_resolve_fs(abs_path);
  if (fs == NULL) {
    printf("generic_utimensat: vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->utimens == NULL) {
    printf("generic_utimensat: fsops->utimensat is NULL\n");
    return -1;
  }
  if ((r = fs->fsops->utimens(abs_path, times))< 0) {
    printf("generic_utimensat: fsops->utimensat failed, r = %d\n", r);
    return r;
  }
  return 0;
}
/**
 * @brief  utimensat() and futimens() update the timestamps of a file with
       nanosecond precision.
    *
       times: times[0] specifies the new "last access time" (atime);
       times[1] specifies the new "last modification time" (mtime). 
    *
    If the tv_nsec field of one of the timespec structures has the
       special value UTIME_NOW, then the corresponding file timestamp is
       set to the current time.  If the tv_nsec field of one of the
       timespec structures has the special value UTIME_OMIT, then the
       corresponding file timestamp is left unchanged.  In both of these
       cases, the value of the corresponding tv_sec field is ignored.

       The flags argument is a bit mask created by ORing together zero or
       more of the following values defined in <fcntl.h>:

       AT_EMPTY_PATH (since Linux 5.8)
              If pathname is an empty string, operate on the file
              referred to by dirfd (which may have been obtained using
              the open(2) O_PATH flag).  In this case, dirfd can refer to
              any type of file, not just a directory.  If dirfd is
              AT_FDCWD, the call operates on the current working
              directory.  This flag is Linux-specific; define _GNU_SOURCE
              to obtain its definition.

       AT_SYMLINK_NOFOLLOW
              If pathname specifies a symbolic link, then update the
              timestamps of the link, rather than the file to which it
              refers.
 * 
 * 
 * @property        int utimensat(int dirfd, const char *pathname,
                     const struct timespec times[_Nullable 2], int flags);
 * @return  On success, utimensat() and futimens() return 0.  On error, -1 is
       returned and errno is set to indicate the error.
 */
uint64 sys_utimensat(void) {
  int dirfd;
  char path[MAXPATH];
  uint64 path_addr;
  uint64 times_addr;
  struct timespec times[2];
  int flags;

  argint(0, &dirfd);
  argaddr(1, &path_addr);
  if(path_addr == 0 || argstr(1, path, MAXPATH) < 0) {
      path[0] = '\0'; // empty path
  }
  argaddr(2, &times_addr);
  argint(3, &flags);
  
  if(times_addr) {
    if(copyin(myproc()->mm->pagetable, (char *)&times, times_addr, sizeof(times)) < 0) {
      printf("sys_utimensat: copyin failed\n");
      return -1;
    }
    if(times[0].tv_nsec == UTIME_OMIT && times[1].tv_nsec == UTIME_OMIT) {
      // both times are omitted, so we don't need to update the timestamps
      return 0;
    }
  }
  return generic_utimensat(dirfd, path[0] ? path : NULL , times_addr ? times : NULL, flags);
}

/**
 * @brief read count bytes from in_f at offset into kbuf, and write them to out_f.
 * 
 * @param out_f which file to write to
 * @param in_f which file to read from
 * @param kbuf kernel buffer, just PGSIZE bytes
 * @param offset offset in the in_f file to read from
 * @param count count of bytes to read from in_f and write to out_f
 * @return On success, the number of bytes written to out_f is returned.
 */
static int rw_sharp(struct file *out_f, struct file *in_f, void *kbuf, off_t offset, uint64 count) {
  int r = 0, n = 0, rcnt = 0, wcnt = 0;

  for(int i = 0; i < count; i += PGSIZE) {
    if(count - i > PGSIZE) {
      n = PGSIZE;
    } else {
      n = count - i;
    }
    if((rcnt = fileread(in_f, 0, (uint64)kbuf, n, offset + i)) < 0) {
      printf("rw_sharp: fileread failed, rcnt = %d\n", rcnt);
      return -1;
    }
    if(rcnt == 0) {
      // no more data to read
      break;
    }
    if((wcnt = filewrite(out_f, 0, (uint64)kbuf, rcnt, out_f->fpos)) < 0) {
      printf("rw_sharp: filewrite failed, wcnt = %d\n", wcnt);
      return -1;
    }
    if(wcnt != rcnt) {
      printf("rw_sharp: wcnt != rcnt, wcnt = %d, rcnt = %d\n", wcnt, rcnt);
      return -1;
    }
    r += wcnt; // accumulate the number of bytes written
    if(wcnt < n) {
      // we have reached the end of the file
      break;
    }
  }
  return r; // return the number of bytes written
}

int do_sendfile(struct file *out_f, struct file *in_f, off_t *offset_addr, uint64 count) {
  
  ssize_t nread = 0;
  ssize_t nwritten = 0;
  off_t offset = 0;
  // off_t original_offset = 0;
  void *kbuf = NULL;

  if(offset_addr) {
    if(copyin(myproc()->mm->pagetable, (char *)&offset, (uint64)offset_addr, sizeof(off_t)) < 0) {
      printf("do_sendfile: copyin failed\n");
      return -1;
    }
  } else {
    offset = in_f->fpos;
  }
  // original_offset = in_f->fpos; // save the original file position

  if((kbuf = kalloc()) == NULL) {
    Warn("do_sendfile: kalloc failed");
    goto bad;
  }
// in fact, the ext4_fread will check if the count larger than the file size, so the path is used for avoiding reading data larger than PGSIZE to kbuf
  if(count > PGSIZE) {
    nwritten = rw_sharp(out_f, in_f, kbuf, offset, count);
    offset += nwritten; // update the offset
    goto finished; // rw_sharp will handle the read and write operations
  }
  if((nread = fileread(in_f, 0, (uint64)kbuf, count, in_f->fpos)) < 0) {
    Warn("do_sendfile: fileread failed, nread = %d", nread);
    goto bad;
  }

  offset += nread;
  if(offset != in_f->fpos) { // for debug, the f->pos should have been updated by fileread
    printf("do_sendfile: offset != in_f->fpos, offset = %d, in_f->fpos = %d\n", offset, in_f->fpos);
    goto bad;
  }
  if((nwritten = filewrite(out_f, 0, (uint64)kbuf, nread, out_f->fpos)) < 0) {
    Warn("do_sendfile: filewrite failed, nwritten = %d", nwritten);
    goto bad;
  }
  if(nwritten != nread) {
    Warn("do_sendfile: nwritten != nread, nwritten = %d, nread = %d", nwritten, nread);
    goto bad;
  }

finished:
  // offset = in_f->fpos; // update the file position of in_f
  if(offset_addr) {
    if(copyout(myproc()->mm->pagetable, (uint64) offset_addr, (char *)&offset, sizeof(off_t)) < 0) {
      Warn("do_sendfile: copyout failed");
      goto bad;
    }
    // in_f->fpos = original_offset;
    in_f->fpos = offset; // update the file position of in_f
  } else {
    in_f->fpos = offset; // update the file position
  }
  kfree(kbuf);
  return nwritten; // return the number of bytes written

bad:
  if(kbuf)
    kfree(kbuf);
  return -1;
}

/**
 * @brief  sendfile() copies data between one file descriptor and another.
       Because this copying is done within the kernel, sendfile() is more
       efficient than the combination of read(2) and write(2), which
       would require transferring data to and from user space.


       If offset is not NULL, then it points to a variable holding the
       file offset from which sendfile() will start reading data from
       in_fd.  When sendfile() returns, this variable will be set to the
       offset of the byte following the last byte that was read.  If
       offset is not NULL, then sendfile() does not modify the file
       offset of in_fd; otherwise the file offset is adjusted to reflect
       the number of bytes read from in_fd.

       If offset is NULL, then data will be read from in_fd starting at
       the file offset, and the file offset will be updated by the call.

       count is the number of bytes to copy between the file descriptors.
 * 
 * @property ssize_t sendfile(int out_fd, int in_fd, off_t *_Nullable offset,
                        size_t count);
 * @return If the transfer was successful, the number of bytes written to
       out_fd is returned.  Note that a successful call to sendfile() may
       write fewer bytes than requested; the caller should be prepared to
       retry the call if there were unsent bytes.  See also NOTES.

       On error, -1 is returned, and errno is set to indicate the error.
 */
uint64 sys_sendfile(void) {
  int out_fd, in_fd;
  struct file *out_f = NULL , *in_f = NULL;
  off_t *offset_addr;
  uint64 count;

  /**
   *    in_fd should be a file descriptor opened for reading and out_fd
        should be a descriptor opened for writing.
   */

  if(argfd(0, &out_fd, &out_f) < 0) {
    Warn("[sys_sendfile] argfd(0, 0, &out_f) failed");
    return -1;
  }
  if(argfd(1, &in_fd, &in_f) < 0) {
    Warn("[sys_sendfile] argfd(1, 0, &in_f) failed");
    return -1;
  }
  argaddr(2, (uint64 *)&offset_addr);
  arguint64(3, &count);

  if(out_f == NULL || in_f == NULL) {
    Warn("[sys_sendfile] out_f or in_f is NULL\n");
    return -1;
  }
  
  return do_sendfile(out_f, in_f, offset_addr, count);
  // return -1;
}

/**
 * @brief     lseek() repositions the file offset of the open file description
       associated with the file descriptor fd to the argument offset
       according to the directive whence as follows:

       SEEK_SET
              The file offset is set to offset bytes.

       SEEK_CUR
              The file offset is set to its current location plus offset
              bytes.

       SEEK_END
              The file offset is set to the size of the file plus offset
              bytes.

 * @property off_t lseek(int fd, off_t offset, int whence);
 * @return   Upon successful completion, lseek() returns the resulting offset
       location as measured in bytes from the beginning of the file.  On
       error, the value (off_t) -1 is returned and errno is set to
       indicate the error.
 */
uint64 sys_lseek(void) {
  struct file *f;
  int fd;
  off_t offset;
  int whence;

  if(argfd(0, &fd, &f) < 0) {
    printf("[sys_lseek] argfd failed\n");
    return -1;
  }
  arglong(1, &offset);
  argint(2, &whence);
  if(f == NULL) {
    printf("[sys_lseek] f is NULL\n");
    return -1;
  }
  if(f->type != FD_INODE && f->type != FD_DIR) {
    // printf("[sys_lseek] f->type is not FD_INODE, f->type = %d\n", f->type);
    return -1;
  }
  if(f->fops == NULL) {
    printf("[sys_lseek] f->fops is NULL\n");
    return -1;
  }
  if(f->fops->lseek == NULL) {
    printf("[sys_lseek] f->fops->lseek is NULL\n");
    return -1;
  }
  
  off_t r = f->fops->lseek(f, offset, whence);
  if(r < 0) {
    // printf("[sys_lseek] f->fops->lseek failed, r = %d\n", r);
    return r;
  }
  return r; // return the new file position
}

/**
 * @brief The statfs() system call returns information about a mounted
       filesystem.
 * @property int statfs(const char *path, struct statfs *buf);
 * @return   On success, zero is returned.  On error, -1 is returned, and errno
       is set to indicate the error.
 */
uint64 sys_statfs(void) {
  uint64 ubuf_addr;
  char path[MAXPATH];
  struct vfs_filesystem *fs = NULL;
  int ret;
  if(argstr(0, path, MAXPATH) < 0) {
    printf("[sys_statfs] argstr failed\n");
    return -1;
  }
  argaddr(1, &ubuf_addr);
  fs = vfs_resolve_fs(path);
  if (fs == NULL) {
    printf("[sys_statfs] vfs_resolve_fs failed\n");
    return -1;
  }
  if(fs->fsops->statfs == NULL) {
    printf("[sys_statfs] fsops->statfs is NULL\n");
    return -1;
  }
  struct statfs kbuf;
  if((ret = fs->fsops->statfs(fs, &kbuf)) < 0) {
    printf("[sys_statfs] fsops->statfs failed\n");
    return ret;
  }
  if(copyout(myproc()->mm->pagetable, ubuf_addr, (char *)&kbuf, sizeof(struct statfs)) < 0) {
    printf("[sys_statfs] copyout failed\n");
    return -1;
  }
  return 0; // success
}

/**
 * @brief rename a file, moving it from oldpath to newpath.
 * @property int renameat2(int olddirfd, const char *oldpath,
                    int newdirfd, const char *newpath, unsigned int flags);
 * @return On success, zero is returned.  On error, -1 is returned, and errno
       is set to indicate the error.
 */
uint64 sys_renameat2() {
  int olddirfd, newdirfd;
  char oldpath[MAXPATH], newpath[MAXPATH];
  char oldpath_abs[MAXPATH], newpath_abs[MAXPATH];
  int flags;
  struct vfs_filesystem *fs = NULL;

  argint(0, &olddirfd);
  if(argstr(1, oldpath, MAXPATH) < 0) {
    printf("[sys_renameat2] argstr(1, oldpath, MAXPATH) failed\n");
    return -1;
  }
  argint(2, &newdirfd);
  if(argstr(3, newpath, MAXPATH) < 0) {
    printf("[sys_renameat2] argstr(3, newpath, MAXPATH) failed\n");
    return -1;
  }
  argint(4, &flags);

  if (get_abpath_from_dirfd(oldpath, olddirfd, oldpath_abs) < 0)
    return -1;
  if (get_abpath_from_dirfd(newpath, newdirfd, newpath_abs) < 0)
    return -1;

  fs = vfs_resolve_fs(oldpath_abs);
  /* resolve_fs / fsops->rename were used unchecked: an unresolvable
   * path NULL-deref'd the kernel */
  if (fs == NULL || fs->fsops == NULL || fs->fsops->rename == NULL) {
    printf("[sys_renameat2] cannot resolve %s\n", oldpath_abs);
    return -1;
  }

  int r = fs->fsops->rename(oldpath_abs, newpath_abs);
  return r;
}