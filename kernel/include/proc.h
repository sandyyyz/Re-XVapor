#ifndef __PROC_H
#define __PROC_H

#include "spinlock.h"
#include "list.h"
#include "param.h"
#include "mm.h"
#include "thread.h"
#include "vfs.h"
#include "ext4.h"
#include "rc.h"
#include "file.h"

struct thread_group;
struct tcb;

// Per-CPU state.
struct cpu {
  // struct proc *proc;          // The process running on this cpu, or null.
  struct context context;     // swtch() here to enter scheduler().
  int noff;                   // Depth of push_off() nesting.
  int intena;                 // Were interrupts enabled before push_off()?
  volatile int online;        /* set once this cpu's bringup finished
                               * (trap vector + IPI unmask): the TLB
                               * shootdown only IPIs online cpus; a
                               * not-yet-online cpu's first usertrapret
                               * gen check covers it instead (b24) */

  struct tcb *thread;       // The thread running on this cpu, or null.
};

extern struct cpu cpus[NCPU];


// --> UNUSED, USED, ZOMBIE
enum procstate {UNUSED, USED, ZOMBIE, PROC_STATEMAX };

// Per-process state
struct proc {
  struct spinlock lock;

  struct spinlock lth_exitlock; // last thread exit lock, only use in racing between freeproc() and thread_exit()
  // p->lock must be held when using these:
  enum procstate state;        // Process state
  // void *chan;                  // If non-zero, sleeping on chan
  int killed;                  // If non-zero, have been killed
  int xstate;                  // Exit status to be returned to parent's wait
  int pid;                     // Process ID
  int pgid;                   // Process group ID
  /* pid_hash_lock links this proc into the pid lookup table; valid
   * whenever the slot is live (pid assigned, not yet reclaimed) */
  struct list_head pid_hash;

  // these are private to the process, so p->lock need not be held.
  /* sz moved into mm_struct (b23): CLONE_VM sharers share the break */
  // pagetable_t pagetable;       // User page table(put in mm_struct now)

  /* the fd table and the cwd are separate refcounted objects: a
   * CLONE_FILES child shares the table (close/open in one is seen
   * by the other), a CLONE_FS child shares the cwd (chdir in one
   * moves the other). Without the flags, fork/clone get copies. */
  struct fdtable *fdt;         // Open file descriptors
  struct cwdinfo *cinfo;       // Current working directory

  char name[16];               // Process name (debugging)

  // used for sys_times
  _clock_t ktime;               // kernel time
  _clock_t utime;              //  user time

  /* interval timers: ITIMER_REAL deadline in absolute ticks (0 =
   * disarmed), expired by clockintr; ITIMER_VIRTUAL/PROF in
   * accounted CPU-time ticks (utime/ktime), expired by the trap
   * path's itimer_cpu_tick. Each sends its signal to the group
   * leader and rearms by the interval. */
  struct spinlock itimer_lock;
  uint it_real_deadline;
  uint it_real_interval;
  uint it_virt_left, it_virt_iv;
  uint it_prof_left, it_prof_iv;

  list_head_t state_list;

  // proc children and siblings
  // wait_lock must be held when using this:
  struct proc *parent;         // Parent process

  struct proc *first_child;      // its first child
  struct list_head sibling_list; // its sibling  
// thread group
  struct thread_group tg;
  /* the mm is a separate object (CLONE_VM sharers point at the
   * SAME mm; own allocproc-created mms are freed in freeproc) */
  struct mm_struct *mm;

  struct rlimit rlim[RLIM_NLIMITS];

};


// ======================= process family tree =====================
#define nochildren(p) (p->first_child == NULL)
#define nosibling(p) (list_empty(&p->sibling_list))
#define firstchild(p) (p->first_child)
#define nextsibling(p) (list_first_entry(&(p->sibling_list), struct proc, sibling_list))

void freeproc(struct proc *p);
struct proc* myproc(void);
int procs_cnt(void);
void proc_sendsignal_all_thread(struct proc *p, sig_t signo, int opt);
void itimer_tick(uint now);
void itimer_cpu_tick(struct proc *p, int in_user);

/* proc.c: the process-reaping lock -- held across a parent's
 * child-state/exit-condition change and its sleeper wakeup (waitpid,
 * and the vfork parent suspended in do_clone, b29), and across the
 * child's exec-detach (exec.c) */
extern struct spinlock wait_lock;

#endif