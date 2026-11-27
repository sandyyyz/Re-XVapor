//
// fdtable / cwdinfo -- the CLONE_FILES and CLONE_FS share targets.
//
// Both are refcounted heap objects owned by struct proc:
//   - fdtable: the open-fd array. CLONE_FILES shares the object;
//     the last user's fdt_put closes everything (record locks die
//     with the table, keyed by the last sharer's pid).
//   - cwdinfo: the cwd path. CLONE_FS shares it, so chdir in one
//     process moves every sharer.
// fork/clone without the flags get copies, exactly like the old
// embedded-array behaviour.
//
// The refcount drops are atomic (freeproc/proc_exit elect exactly
// one teardown, like the mm refcnt in b18). The fd slots themselves
// stay lock-free, exactly as the embedded p->ofile[] was: in-process
// CLONE_THREAD already shared them lock-free before b20.
//

#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "file.h"
#include "vfs.h"
#include "defs.h"
#include "proc.h"

struct fdtable *
fdt_alloc(void)
{
  struct fdtable *ft;

  if((ft = kmalloc(sizeof(struct fdtable))) == 0)
    return 0;
  memset(ft, 0, sizeof(struct fdtable));
  ft->ref = 1;
  return ft;
}

/* share the caller's table: one atomic bump, no fd work at all */
struct fdtable *
fdt_share(struct fdtable *ft)
{
  __sync_fetch_and_add(&ft->ref, 1);
  return ft;
}

/* copy every open fd into a FRESH table (fork semantics): each open
 * file description survives in both tables with its own reference */
void
fdt_copy(struct fdtable *dst, struct fdtable *src)
{
  int fd;

  for(fd = 0; fd < NOFILE; fd++)
    if(src->ofile[fd]) {
      dst->ofile[fd] = filedup(src->ofile[fd]);
      dst->cnt++;
    }
}

/* drop one reference. The last one closes the whole table: record
 * locks die with it (keyed by `pid`, the last sharer's), then every
 * open file. fileclose(f, 0): the cnt accounting belongs to the
 * dying table, not to myproc's. */
void
fdt_put(struct fdtable *ft, int pid)
{
  int fd;

  if(ft == 0)
    return;
  if(__sync_sub_and_fetch(&ft->ref, 1) != 0)
    return;

  for(fd = 0; fd < NOFILE; fd++){
    if(ft->ofile[fd]){
      struct file *f = ft->ofile[fd];
      /* the table's record locks die with its open files */
      fcntl_release_locks(pid, f->info.path);
      if(f->ref > 0)
        fileclose(f, 0);
      ft->ofile[fd] = 0;
    }
  }
  kfree(ft);
}

struct cwdinfo *
fs_alloc(const char *path)
{
  struct cwdinfo *ci;

  if((ci = kmalloc(sizeof(struct cwdinfo))) == 0)
    return 0;
  memset(ci, 0, sizeof(struct cwdinfo));
  ci->ref = 1;
  safestrcpy(ci->path, path, MAXPATH);
  return ci;
}

/* share the caller's cwd: chdir through any sharer moves them all */
struct cwdinfo *
fs_share(struct cwdinfo *ci)
{
  __sync_fetch_and_add(&ci->ref, 1);
  return ci;
}

void
fs_put(struct cwdinfo *ci)
{
  if(ci == 0)
    return;
  if(__sync_sub_and_fetch(&ci->ref, 1) == 0)
    kfree(ci);
}
