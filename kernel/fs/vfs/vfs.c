#include "types.h"
#include "vfs.h"
#include "debug.h"
#include "defs.h"
#include "spinlock.h"
#include "param.h"
#include "proc.h"
#include "stat.h"
#include "list.h"
#include "ext4_errno.h"
#include "blockdev.h"
#include "ext4fs.h"

#define min(a, b) ((a) < (b) ? (a) : (b))




/*
 * This is te representation of mounted lists.
 * It is defferent from the vfssw, because it is mapping the mounted
 * on filesystem per (major, minor)
 */
struct {
    struct spinlock lock;
    struct list_head fs_list;
  } vfsmlist;
  
struct vfs *rootfs; // It is the golbal pointer to root fs entry

struct {
    struct spinlock lock;
    struct list_head fs_list;
  } vfssw;
  

struct vfs_filesystem *vfs_fs[VFS_MAXFS];

struct {
    struct spinlock lock;
    struct mount_point mount_points[MAX_MOUNTS];
} vfs_mount_table;

static struct {
  struct spinlock lock;
  struct vfs vfsentry[MAXVFSSIZE];
} vfspool;

struct vfs*
allocvfs()
{
  struct vfs *vfs;

  acquire(&vfspool.lock);
  for (vfs = &vfspool.vfsentry[0]; vfs < &vfspool.vfsentry[MAXVFSSIZE]; vfs++) {
    if (vfs->flag == VFS_FREE) {
      vfs->flag |= VFS_USED;
      release(&vfspool.lock);

      return vfs;
    }
  }
  release(&vfspool.lock);

  return 0;
}

void init_vfs_mtable() {
  memset(&vfs_mount_table, 0, sizeof(vfs_mount_table));
  initlock(&vfs_mount_table.lock, "vfs_mount_table");
  for (int i = 0; i < MAX_MOUNTS; i++) {
    vfs_mount_table.mount_points[i].mp = NULL;
    vfs_mount_table.mount_points[i].type = VFS_TYPE_UNKNOWN;
  }
}


// Add rootvfs on the list
void
install_rootfs(void)
{
  if ((rootfs = allocvfs()) == 0) {
    panic("Failed on rootfs allocation");
  }

  rootfs->major = BLOCKMAJOR;
  rootfs->minor = ROOTDEV;

  struct vfs_filesystem *fst = getfs(ROOTFSTYPE);
  // printf("fst = %s\n", fst->name);
  // printf("fst = %d\n", fst->type);
  if (fst == 0) {
    panic("The root fs type is not supported");
  }

  rootfs->fs_t = fst;

  acquire(&vfsmlist.lock);
  list_add_tail(&(rootfs->fs_next), &(vfsmlist.fs_list));
  release(&vfsmlist.lock);
  
  // mount the rootfs to the root directory
  if(vfs_mount(fst, "/") < 0) {
    panic("Failed to mount rootfs");
  }
  // add the rootfs to the vfs table
  if(addfs(fst) < 0) {
    panic("Failed to add rootfs to the vfs table");
  }
}

void
init_vfsmlist(void)
{
  initlock(&vfsmlist.lock, "vfsmlist");
  initlock(&vfspool.lock, "vfspol");
  INIT_LIST_HEAD(&(vfsmlist.fs_list));
}

struct vfs*
get_vfs_entry(int major, int minor)
{
  struct vfs *vfs;

  list_for_each_entry(vfs, &(vfsmlist.fs_list), fs_next) {
    if (vfs->major == major && vfs->minor == minor) {
      return vfs;
    }
  }

  return 0;
}

void
init_vfssw(void)
{
  initlock(&vfssw.lock, "vfssw");
  INIT_LIST_HEAD(&(vfssw.fs_list));
}

int
register_fs(struct vfs_filesystem *fs)
{
  acquire(&vfssw.lock);
  list_add(&(fs->fs_list), &(vfssw.fs_list));
  release(&vfssw.lock);

  return 0;
}

struct vfs_filesystem* getfs(const char *fs_name)
{
  struct vfs_filesystem *fs;

  list_for_each_entry(fs, &(vfssw.fs_list), fs_list) {
    if (strcmp(fs_name, fs->name) == 0) {
      return fs;
    }
  }
  return 0;
}
/**
 * @brief get fs by type
 * 
 * @param type fs_type
 * @return struct vfs_filesystem* pointer to the filesystem structure , null if not found
 */
struct vfs_filesystem *vfs_getfs_bytype(vfs_type_t type) {
  if(type == VFS_TYPE_UNKNOWN) {
    return NULL;
  }
    for (int i = 0; i < VFS_MAXFS; i++) {
        if (vfs_fs[i] && vfs_fs[i]->type == type) {
            return vfs_fs[i];
        }
    }
    return NULL;
}

/**
 * @brief Resolve the filesystem instance of a given path by longest mount point prefix match
 * 
 * @param path path to resolve
 * @return struct vfs_filesystem* pointer to the filesystem instance
 */
struct vfs_filesystem * vfs_resolve_fs(const char* path) {
  struct vfs_filesystem *selected_fs = NULL;
  int longest_match_len = -1;
  char abs_path[MAXPATH] = {0};

  if (get_absolute_path(path, "/", abs_path, sizeof(abs_path)) < 0)
    return NULL;
  // printf("vfs_resolve_fs: abs_path = %s\n", abs_path);

  acquire(&vfs_mount_table.lock);
  for (int i = 0; i < MAX_MOUNTS; i++) {
      const char* mp = vfs_mount_table.mount_points[i].mp;
      struct vfs_filesystem* fs = vfs_getfs_bytype(vfs_mount_table.mount_points[i].type);
      if (!mp || !fs) continue;

      int len = strlen(mp);

      /* a mount point must match up to a path-component boundary:
       * plain prefix matching made mount "/a" capture "/about".
       * The root mount "/" matches every absolute path. */
      if (substr_cmp(mp, abs_path) == 0 &&
          (len == 1 || abs_path[len] == '/' || abs_path[len] == '\0')) {
          if (len > longest_match_len) {
              longest_match_len = len;
              selected_fs = fs;
          }
      }
  }
  release(&vfs_mount_table.lock);

  return selected_fs;
}


/**
 * @brief Get the absolute path of a file
 * 
 * @param path path to the file
 * @param cwd current working directory
 * @param absolute_path pointer to the buffer to store the absolute path
 * @attention If path is NULL, it will return the current working directory.
 */
int get_absolute_path(const char *path, const char *cwd, char *absolute_path, size_t dstsz) {
    size_t n = 0;

    if (absolute_path == NULL || dstsz == 0 || cwd == NULL)
        return -1;

    /* join cwd and path into the buffer with bounds checking: the old
     * unbounded strcpy/strcat could write ~2*MAXPATH bytes into a
     * MAXPATH stack buffer (user-controlled: cwd + relative path),
     * smashing the kernel stack from any *at() syscall */
    if (path != NULL && path[0] == '/') {
        if (strlen(path) >= dstsz)
            return -1;
        strncpy(absolute_path, path, dstsz - 1);
        absolute_path[dstsz - 1] = '\0';
    } else {
        n = strlen(cwd);
        if (n >= dstsz)
            return -1;
        strncpy(absolute_path, cwd, dstsz - 1);
        absolute_path[dstsz - 1] = '\0';
        if (path != NULL) {
            if (n > 0 && absolute_path[n - 1] != '/') {
                if (n + 1 >= dstsz)
                    return -1;
                absolute_path[n] = '/';
                absolute_path[n + 1] = '\0';
                n++;
            }
            if (n + strlen(path) >= dstsz)
                return -1;
            strncpy(absolute_path + n, path, dstsz - n - 1);
            absolute_path[dstsz - 1] = '\0';
        }
    }

    /* normalize ./ and ../ components IN PLACE: every component move
     * only shortens the string, so no overflow is possible */
    char *p = absolute_path;
    while (*p != '\0') {
        if (*p == '.' && *(p + 1) == '/') {
            memmove(p, p + 2, strlen(p + 2) + 1);
        } else if (*p == '.' && *(p + 1) == '.' && *(p + 2) == '/') {
            char *q = (p > absolute_path) ? p - 2 : absolute_path;
            while (q > absolute_path && *q != '/') {
                q--;
            }
            if (q > absolute_path) {
                memmove(q + 1, p + 3, strlen(p + 3) + 1);
                p = q;
            } else {
                memmove(absolute_path, p + 3, strlen(p + 3) + 1);
                p = absolute_path;
            }
        } else {
            p++;
        }
    }

    /* strip trailing slashes / "./" / ".." */
    n = strlen(absolute_path);
    p = absolute_path + n;
    while (p > absolute_path + 1 && *(p - 1) == '/')
        p--;
    *p = '\0';

    n = strlen(absolute_path);
    if (n >= 2 && absolute_path[n - 1] == '.' && absolute_path[n - 2] == '.' &&
        (n == 2 || absolute_path[n - 3] == '/')) {
        /* ends with "..": drop the last component */
        char *q = absolute_path + n - 3;
        while (q > absolute_path && *q != '/')
            q--;
        if (q > absolute_path)
            *q = '\0';
        else
            absolute_path[1] = '\0';
    } else if (n >= 1 && absolute_path[n - 1] == '.') {
        /* ends with ".": drop it */
        absolute_path[n - 1] = '\0';
        n = strlen(absolute_path);
        if (n >= 1 && absolute_path[n - 1] == '/')
            absolute_path[n - 1] = '\0';
    }

    if (absolute_path[0] == '\0') {
        absolute_path[0] = '/';
        absolute_path[1] = '\0';
    }
    return 0;
}

int ext4_init();

void fsinit(int dev) {
  ext4_init();
}

  

  
  


int vfs_mount(struct vfs_filesystem *fs, char *path) {
  for(int i = 0; i < MAX_MOUNTS; i++) {
    if (vfs_mount_table.mount_points[i].mp == NULL) {
      vfs_mount_table.mount_points[i].mp = path;
      vfs_mount_table.mount_points[i].type = fs->type;
      return 0;
    }
  }
  return -1;
}

int addfs(struct vfs_filesystem *fs) {
  for (int i = 0; i < VFS_MAXFS; i++) {
    if (vfs_fs[i] == NULL) {
      vfs_fs[i] = fs;
      return 0;
    }
  }
  return -1;
}