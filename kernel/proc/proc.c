#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "arch.h"
#include "arch_thread.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "sched.h"
#include "trap.h"
#include "debug.h"
#include "thread.h"
#include "list.h"
#include "queue.h"
#include "wait.h"
#include "mmap.h"
#include "vfs.h"
#include "../include/sched.h"

void thread_forkret(void);

extern queue_t unused_p_q, used_p_q, zombie_p_q;
extern queue_t *g_pcb_queues[PROC_STATEMAX];
extern char trampoline[], uservec[], userret[], __user_rt_sigreturn[];

atomic_t nextpid;

/* PID bitmap allocator with delayed reuse. PIDs are handed out in
 * increasing order; a freed pid only becomes reusable after the
 * counter wraps past NPROCID (Linux-style wrap-around reuse), so a
 * pid cannot be recycled while stale references (zombie waiters,
 * /proc readers) may still exist. The old allocator was a bare
 * atomic counter: pids were never reused and the pid space silently
 * exhausted after NPROCID process creations. */static struct spinlock pid_bm_lock;
static uint8_t pid_bitmap[NPROCID / 8];
static pid_t pid_hint = 1; /* next candidate to try */

static pid_t
allocpid(void)
{
  acquire(&pid_bm_lock);
  for (uint32_t tries = 0; tries < NPROCID; tries++) {
    pid_t pid = pid_hint;
    if (pid >= NPROCID)
      pid = 1; /* wrap: only here do freed pids get reused */
    if (!(pid_bitmap[pid / 8] & (1 << (pid % 8)))) {
      pid_bitmap[pid / 8] |= 1 << (pid % 8);
      pid_hint = pid + 1;
      release(&pid_bm_lock);
      return pid;
    }
    pid_hint = pid + 1;
  }
  release(&pid_bm_lock);
  return -1; /* pid space exhausted */
}

/* Called when the process slot (and its pid) is finally reclaimed. */
static void
freepid(pid_t pid)
{
  if (pid <= 0 || pid >= NPROCID)
    return;
  acquire(&pid_bm_lock);
  pid_bitmap[pid / 8] &= ~(1 << (pid % 8));
  release(&pid_bm_lock);
}

/* pid -> proc lookup table: kill(pid, ...) used to walk the whole
 * proc table taking every slot's lock -- ~55us per call under TCG,
 * and lmbench's signal benchmarks (do_send/do_catch) hammer it.
 * Hash chains keyed on the pid; inserted in allocproc (p->lock
 * held), removed in freeproc (p->lock held), looked up lock-briefly
 * in proc_kill with a re-verify under p->lock. */
#define PID_HASH_N (NPROC * 2)
#define pid_hash_bucket(pid) ((uint)(pid) & (PID_HASH_N - 1))
static struct spinlock pid_hash_lock;
static struct list_head pid_hash[PID_HASH_N];

/* Caller holds p->lock (slot is live, pid just assigned). */
static void
pid_hash_insert(struct proc *p)
{
  acquire(&pid_hash_lock);
  list_add(&p->pid_hash, &pid_hash[pid_hash_bucket(p->pid)]);
  release(&pid_hash_lock);
}

/* Caller holds p->lock (slot is being reclaimed). */
static void
pid_hash_remove(struct proc *p)
{
  acquire(&pid_hash_lock);
  list_del_reinit(&p->pid_hash);
  release(&pid_hash_lock);
}

/* Find the live proc for `pid`, or NULL. Never takes a slot lock:
 * the returned pointer is only stable because pid reuse is delayed
 * by the bitmap allocator (a freed pid is not handed out again
 * until the 16-bit pid space wraps). Callers that need the slot's
 * state must acquire p->lock and re-check p->pid. */
static struct proc *
pid_hash_find(pid_t pid)
{
  struct proc *p;
  acquire(&pid_hash_lock);
  list_for_each_entry(p, &pid_hash[pid_hash_bucket(pid)], pid_hash) {
    if (p->pid == pid) {
      release(&pid_hash_lock);
      return p;
    }
  }
  release(&pid_hash_lock);
  return NULL;
}



// cpu table
struct cpu cpus[NCPU];

// process table
struct proc proc[NPROC];
/* monotonically unique mm incarnations (see mm.h) */
uint64 mm_next_id = 1;

/* hardware ASID allocator: monotonic until the hardware pool is
 * exhausted, then RECLAIM it (b25): park every other cpu inside
 * the shootdown IPI handler with all TLBs flushed (the world
 * stops -- see mm_tlb_stop_world), renumber every live mm into a
 * fresh unique 1..N range and bump each one's tlb_gen, then
 * resume. The generation bump is the safety net: each cpu's
 * usertrapret compares (mmid, tlb_gen) against its cached pair,
 * so a renumbered mm is flushed-and-reloaded before any of its
 * threads run user code again -- mandatory on loongarch, whose
 * different-mm switch path SKIPS the flush when the target's asid
 * is real, trusting asid uniqueness to keep the old mm's cached
 * entries from matching.
 *
 * ASID 0 stays RESERVED for degraded mms: real allocations start
 * at 1. The hardware width is read from the ASID CSR (riscv
 * satp: 9 bits; loongarch CSR ASID: ASIDBITS) -- cached after the
 * first call. */
static uint64 asid_pool_size;
static uint64 next_asid = 1;
static struct spinlock asid_lock;   /* serializes the reclaim */

/* the reclaim itself: world stopped, renumber, resume. Returns 0
 * with the pool reset (next_asid just past the live set), or -1
 * if the world could not be stopped (nothing was changed). */
static int
mm_reclaim_asids(void)
{
  /* the scan workspace: with the world parked there is no
   * concurrency at all, so a static array needs no locking */
  static struct mm_struct *live[NPROC];
  int n = 0;

  if(mm_tlb_stop_world() < 0)
    return -1;

  /* every other cpu is parked in the IPI handler and this cpu has
   * interrupts off: the proc table and every mm are frozen -- the
   * scan runs with no locks at all. CLONE_VM sharers point at one
   * mm; dedupe by pointer. */
  for(int i = 0; i < NPROC; i++) {
    struct mm_struct *m;
    int j;

    if(proc[i].state == UNUSED)
      continue;
    m = proc[i].mm;
    if(m == 0)
      continue;
    for(j = 0; j < n; j++)
      if(live[j] == m)
        break;
    if(j == n)
      live[n++] = m;
  }

  /* renumber every live mm uniquely (and bump each generation, so
   * no running satp/CSR.ASID can meet a recycled asid before its
   * cpu re-flushed). Degraded (asid 0) mms get rescued into the
   * real range here too. */
  for(int i = 0; i < n; i++) {
    live[i]->asid = i + 1;
    __sync_synchronize();
    live[i]->tlb_gen++;
  }

  mm_tlb_resume_world();

  next_asid = n + 1;
  /* the pool cannot hold the live set (degenerate hardware only:
   * NPROC real asids need width >= log2(NPROC+1)); stay exhausted
   * so allocations degrade to 0 rather than re-stop the world on
   * every mm creation */
  if(next_asid >= asid_pool_size)
    next_asid = asid_pool_size;
  return 0;
}

uint64
mm_alloc_asid(void)
{
  if(asid_pool_size == 0) {
    extern int arch_asid_bits(void);
    asid_pool_size = 1UL << arch_asid_bits();
    if(asid_pool_size < 4)   /* degenerate hardware: never track */
      asid_pool_size = 0;
  }
  if(asid_pool_size == 0)
    return 0;
  uint64 a = __sync_fetch_and_add(&next_asid, 1);
  if(a >= asid_pool_size) {
    /* exhausted: reclaim (renumber the live set) under asid_lock
     * and take from the reset pool. Another waiter's reclaim may
     * have already reset it -- recheck inside the lock. */
    acquire(&asid_lock);
    if((volatile uint64)next_asid >= asid_pool_size) {
      if(mm_reclaim_asids() < 0) {
        /* the world would not stop: degrade to asid 0 for THIS
         * mm (flush on every switch, the pre-b25 behavior); the
         * next exhaustion tries again */
        release(&asid_lock);
        return 0;
      }
    }
    a = __sync_fetch_and_add(&next_asid, 1);
    release(&asid_lock);
    if(a >= asid_pool_size)  /* degenerate pool clamped to full */
      return 0;
  }
  return a;
}

/* ITIMER_REAL expiry, called from clockintr once per tick (after the
 * tick counter advanced). Sends SIGALRM to each expired process's
 * group leader and rearms by the interval. The scan is O(NPROC) at
 * 10Hz, i.e. trivial. A process is only signalled while its slot is
 * live with a leader: proc_exit sets ZOMBIE before the leader's TCB
 * is freed, so the state check under itimer_lock (set before the
 * scan's release of the same lock) is what makes the leader capture
 * safe enough here. */
void
itimer_tick(uint now)
{
  struct proc *p;
  for(p = proc; p < &proc[NPROC]; p++) {
    struct tcb *leader = 0;
    uint fire = 0;
    acquire(&p->itimer_lock);
    if(p->it_real_deadline && now >= p->it_real_deadline &&
       p->state != UNUSED && p->state != ZOMBIE) {
      fire = 1;
      if(p->it_real_interval) {
        uint d = p->it_real_deadline + p->it_real_interval;
        while(d <= now)
          d += p->it_real_interval;
        p->it_real_deadline = d;
      } else {
        p->it_real_deadline = 0;
      }
      leader = p->tg.group_leader;
    }
    release(&p->itimer_lock);
    if(fire && leader) {
      siginfo_t info;
      signal_info_init(SIGALRM, &info, 1);
      /* b22 deadlock fix: NOT under leader->lock. signal_send takes
       * the target's sig_pending.siglock; a target blocked in
       * sigsuspend/sigtimedwait holds that siglock and is itself
       * acquiring t->lock inside thread_sleep -- holding t->lock here
       * is the exact AB-BA (both harts spin in acquire, interrupts
       * off, ticks frozen) that hung sigwake_test's blocking cases
       * on SMP builds. The send needs no t->lock at all (the
       * siglock serializes the queue; see thread_send_signal). */
      thread_send_signal(leader, &info);
      thread_try_wakeup(leader);
    }
  }
}

/* ITIMER_VIRTUAL/PROF expiry, called from the trap path on every
 * accounted CPU-time tick of p (usertrap with in_user=1 after
 * p->utime++, kerneltrap with in_user=0 after ktime++). VIRTUAL
 * counts only user-mode ticks and raises SIGVTALRM; PROF counts any
 * tick while running and raises SIGPROF. At most one of them fires
 * per tick (VIRTUAL wins; PROF's countdown waits for the next tick).
 * Same leader-capture pattern as itimer_tick above. */
void
itimer_cpu_tick(struct proc *p, int in_user)
{
  struct tcb *leader = 0;
  int sig = 0;

  if(p == 0)
    return;
  acquire(&p->itimer_lock);
  if(p->state != UNUSED && p->state != ZOMBIE) {
    if(in_user && p->it_virt_left && --p->it_virt_left == 0) {
      sig = SIGVTALRM;
      p->it_virt_left = p->it_virt_iv; /* rearm; 0 disarms */
      leader = p->tg.group_leader;
    }
    if(!sig && p->it_prof_left && --p->it_prof_left == 0) {
      sig = SIGPROF;
      p->it_prof_left = p->it_prof_iv;
      leader = p->tg.group_leader;
    }
  }
  release(&p->itimer_lock);
  if(sig && leader) {
    siginfo_t info;
    signal_info_init(sig, &info, 1);
    /* NOT under leader->lock -- see itimer_tick's deadlock note */
    thread_send_signal(leader, &info);
    thread_try_wakeup(leader);
  }
}

extern tcb_t tcb_pool[NTHREADS];

struct proc *initproc;

// struct spinlock pid_lock;

extern void forkret(void);
void freeproc(struct proc *p);

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

// initialize the proc table.
// static void mm_init(struct mm_struct *mm) {
//     mm->max_vma = MMAP_MAX_ADDR_START;
//     INIT_LIST_HEAD(&mm->vma_list);
//     initlock(&mm->lock, "mm_lock");
//     mm->pagetable = 0;
// }
void
procinit(void)
{
  struct proc *p;
  PCB_Q_ALL_INIT();
  atomic_set(&nextpid, 1);
  initlock(&pid_bm_lock, "pid_bm");
  memset(pid_bitmap, 0, sizeof(pid_bitmap));
  pid_hint = 1;
  initlock(&wait_lock, "wait_lock");
  initlock(&asid_lock, "asid_lock");
  initlock(&pid_hash_lock, "pid_hash");
  for (int i = 0; i < PID_HASH_N; i++)
    INIT_LIST_HEAD(&pid_hash[i]);


  for(p = proc; p < &proc[NPROC]; p++) {
      initlock(&p->lock, "proc");
      initlock(&p->lth_exitlock, "lth_exitlock");
      initlock(&p->itimer_lock, "itimer");
      p->ktime = 0;
      p->utime = 0;
      p->it_real_deadline = 0;
      p->it_real_interval = 0;
      p->it_virt_left = 0;
      p->it_virt_iv = 0;
      p->it_prof_left = 0;
      p->it_prof_iv = 0;
      p->state = UNUSED;
      INIT_LIST_HEAD(&p->state_list);
      INIT_LIST_HEAD(&p->sibling_list);
      
      queue_push_back_atomic(&unused_p_q, p);

      // mm_init(&p->mm);
  }


  // Info("========= Information of proc table and tcb table ==========\n");
  // Info("number of proc : %d\n", NPROC);
  // Info("proc table init [ok]\n");
  
  return;
}

/// @brief add child process to parent's child list
/// @param parent parent process
/// @param child child process
/// @attention remember to hold the parent's lock
void append_child(struct proc *parent, struct proc *child) {
    if (nochildren(parent)) {
        parent->first_child = child;
    } else {
        list_add_tail(&child->sibling_list, &(firstchild(parent)->sibling_list));
    }
}

/* thread_mapstacks (mapping the static KSTACK window into the
 * kernel page table) moved to arch/riscv/vm.c in b10-6: only
 * kvmmake calls it */


// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.  
int
cpuid()
{
  int id = arch_cpu_id();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu*
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc*
myproc(void)
{

  push_off();
  struct cpu *c = mycpu();
  // if(!(c->thread)) panic("cpu's thread = null!!\n");
  struct proc *p = c->thread->p;
  pop_off();
  return p;
}

static void init_rlimit(struct rlimit *rlim) {
    rlim->rlim_cur = RLIM_INFINITY;
    rlim->rlim_max = RLIM_INFINITY;
}

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
/// @brief allocate a proccess , without a thread join to it
/// @brief the state has changed to used
/// @attention the pgtbl of the proc only contain TRAMPOLINE right now 
static struct proc*
allocproc(void)
{
  struct proc *p;

  if((p = (struct proc*)queue_pop_atomic(&unused_p_q, 1)) == NULL)
    return NULL;

  acquire(&p->lock);

// found:
  p->pid = allocpid();
  pid_hash_insert(p); /* p->lock held: slot is live */
  p->pgid = p->pid; // process group id, equals to pid
  pcb_q_change_state(p, USED);
  // process family tree
  p->first_child = NULL;
  INIT_LIST_HEAD(&p->sibling_list);

  // thread group
  tginit(&p->tg);

  // timer
  p->utime = 0;
  p->ktime = 0;

  /* fd table + cwd: separate refcounted objects (CLONE_FILES /
   * CLONE_FS sharers may point at the same ones -- see do_clone;
   * dropped by the last user in freeproc / proc_exit) */
  if((p->cinfo = fs_alloc("/")) == 0 ||
     (p->fdt = fdt_alloc()) == 0) {
    if(p->cinfo){
      fs_put(p->cinfo);
      p->cinfo = 0;
    }
    release(&p->lock);
    return 0;
  }
  // state
  // mm_struct: a separate object (CLONE_VM sharers may point at
  // the SAME mm -- see do_clone; freed by the last user in freeproc)
  if((p->mm = kmalloc(sizeof(struct mm_struct))) == 0) {
    fs_put(p->cinfo);
    p->cinfo = 0;
    fdt_put(p->fdt, 0);
    p->fdt = 0;
    release(&p->lock);
    return 0;
  }
  memset(p->mm, 0, sizeof(struct mm_struct));
  p->mm->refcnt = 1;
  initlock(&p->mm->lock, "mm_lock");
  p->mm->pagetable = proc_pagetable(p);
  p->mm->mmid = __sync_fetch_and_add(&mm_next_id, 1);
  p->mm->asid = mm_alloc_asid();
  INIT_LIST_HEAD(&p->mm->vma_list);
  p->mm->max_vma = MMAP_MAX_ADDR_START;

  memset(p->rlim, 0, sizeof(p->rlim));
  for (int i = 0; i < RLIM_NLIMITS; i++) {
      init_rlimit(&p->rlim[i]);
  }

  return p;
}

/// @brief create a process with a group leader thread joined 
/// @return return the process pointer if success, NULL if failed
/// @attention return with the process'lock held, but the thread's lock is released!!
struct proc *create_proc() {
    struct tcb *t = NULL;
    struct proc *p = NULL;

    if ((p = allocproc()) == 0) {
        return 0;
    }

    if ((t = alloc_thread(thread_forkret)) == 0) {
        freeproc(p);
        /* allocproc returned with p->lock held and freeproc does not
         * drop it (its contract: caller releases): without this the
         * failed fork leaked the lock across the syscall return, the
         * caller's noff stayed 2 forever and its next thread_exit hit
         * "sched t locks" (noff=2 into thread_sched) */
        release(&p->lock);
        return 0;
    }

    proc_join_thread(p, t, NULL);

    release(&t->lock);

    return p;
}




/**
 * @brief free the given process and all it's threads
 * 
 * @param p process
 * @attention must hold the p->lock.make sure all children process have exit before call this function
 */
void freeproc(struct proc *p)
{

// no trapframe anymore in a process
  // if(p->trapframe)
  //   kfree((void*)p->trapframe);
  // p->trapframe = 0;



  /**
   * Free any threads still linked in p's group (e.g. the fork failure
   * path, or a multi-threaded process whose threads never ran
   * thread_exit). Everything below must operate on p itself -- an
   * earlier version used myproc() here, which decremented the CALLER's
   * thread count and locked the CALLER's thread group whenever p was
   * not the current process (fork failure), leaving the parent unable
   * to ever become a zombie afterwards.
   */
  acquire(&p->lth_exitlock);
  struct tcb *t, *tt;
  acquire(&p->tg.lock);

  list_for_each_entry_safe(t, tt, &(p->tg.threads), threads) {
    list_del_reinit(&t->threads);
    /* atomic_fetch_dec yields the OLD value: 0 means the count was
     * already zero before this drop (underflow) */
    if (atomic_fetch_dec(&p->tg.thread_cnt) == 0)
      panic("freeproc: thread count underflow\n");
    acquire(&t->lock);
    free_thread(t);
    release(&t->lock);
  }
  release(&p->tg.lock);

  /* release any VMA descriptors still attached (fork failure paths,
   * or a process that never ran proc_exit): writes back file pages and
   * drops the file references the VMAs held */
  /* b18: the mm's LAST user tears it down. refcnt counts the
   * processes that still owe a freeproc for this mm (a live or
   * zombie owner plus every CLONE_VM sharer): the atomic
   * decrement elects exactly one freeproc to do the teardown --
   * fork-failure paths (exclusive mm, count 1) included. Earlier is
   * not possible: the per-thread trapframe pages are only unmapped
   * by free_thread above (tearing the table down at proc_exit
   * left their leaves in it and panicked freewalk). Shared mms
   * stay fully alive for the survivors; file-page writeback runs
   * once, with the last one. */
  if(p->mm && __sync_sub_and_fetch(&p->mm->refcnt, 1) == 0) {
    freeprocvm(p);
    // have unmmaped threads' trapframe in free_thread
    // so needn't free them again
    if(p->mm->pagetable)
      proc_freepagetable(p->mm->pagetable, p->mm->sz, 0);
    kfree(p->mm);
  }
  p->mm = 0;
  p->tg.group_leader = NULL;
  /* p->sz is gone (b23): the break lives in the mm */
  /* drop the fd table and the cwd. proc_exit normally dropped the
   * table already (a zombie keeps no open files, so pipe readers
   * see EOF the moment the last holder exits, not when reaped);
   * freeproc still handles the never-ran fork/clone failure paths,
   * whose fresh tables are empty. The cwd is harmless to hold
   * through the zombie, so it is dropped here alone. */
  if(p->fdt){
    fdt_put(p->fdt, p->pid);
    p->fdt = 0;
  }
  if(p->cinfo){
    fs_put(p->cinfo);
    p->cinfo = 0;
  }
  /* release the pid only now, when the process slot is finally
   * reclaimed (after the zombie was reaped): while a process is a
   * zombie its pid must stay reserved for wait() */
  pid_hash_remove(p); /* p->lock held: slot is dying */
  freepid(p->pid);
  p->pid = 0;
  p->pgid = 0; // process group id, equals to pid
  
  p->parent = 0;
  p->name[0] = 0;
  // p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->utime = 0;
  p->ktime = 0;
  p->it_real_deadline = 0;
  p->it_real_interval = 0;
  p->it_virt_left = 0;
  p->it_virt_iv = 0;
  p->it_prof_left = 0;
  p->it_prof_iv = 0;
  memset(p->rlim, 0, sizeof(p->rlim));
  // p->state = UNUSED;
  // change to UNUSED state
  pcb_q_change_state(p, UNUSED);
  release(&p->lth_exitlock);
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
// update : the process do not have a trapframe anymore. so needn't to map the trapframe page
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if(pagetable == 0)
  return 0;

  /* the arch maps its regions (riscv: TRAMPOLINE + SIGRETURN) */
  if(arch_proc_pt_map(p, pagetable) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz, int unmmap_ttf)
{
  /* the arch unmaps its regions (riscv: TRAMPOLINE/SIGRETURN and,
   * when unmmap_ttf, every still-mapped per-thread trapframe --
   * see arch/riscv/thread_arch.c for the presence-scan rationale) */
  arch_proc_pt_unmap(pagetable, unmmap_ttf);
  uvmfree(pagetable, sz);
}

/* the first-process blob as link symbols: arch/riscv/initcode.S and
 * arch/loongarch/vectors.S .incbin it (replaced the generated
 * include/initcode.h, b10-6) */
extern unsigned char initcode[];
extern unsigned long initcode_len;

// Set up first user process.
void
userinit(void)
{
  struct proc *p;
  struct tcb *t;
  p = create_proc(); // with a group leader thread
  t = p->tg.group_leader;

  if(p == 0)
    panic("userinit: create_proc failed");
  
  initproc = p;
  // struct tcb* t = p->tg.group_leader;

  // allocate one user page and copy initcode's instructions
  // and data into it.
  uint64 sz = PGROUNDUP(initcode_len);
  uvmfirst(p->mm->pagetable, initcode, initcode_len);

  uint64 sz1;
  if((sz1 = uvmalloc(p->mm->pagetable, sz, sz + 8 * PGSIZE, PTE_W)) == 0) {
    panic("userinit: uvmalloc failed");
  }
  sz = sz1;
  uvmclear(p->mm->pagetable, sz - 8 * PGSIZE); // clear the stack guard page  

  p->mm->sz = sz;


  // prepare for the very first "return" from kernel to user.

  t->trapframe->epc = 0;      // user program counter
  t->trapframe->sp = sz;  // user stack pointer
  // Log("userinit trapframe: %p", t->trapframe);
  safestrcpy(p->name, "initcode", sizeof(p->name));
  safestrcpy(p->tg.group_leader->name, "/init-0", 10);
  sighandinit(t); // init the signal handler
  // p->state = RUNNABLE; 
  tcb_q_change_state(t, TCB_RUNNABLE);

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  /* the break is shared mm state since b23: CLONE_VM sharers
   * brk() through the SAME mm->sz -- serialize the read-modify-
   * write (nothing under the lock sleeps: uvmalloc/uvmdealloc
   * only kalloc/kfree and walk the table) */
  acquire(&p->mm->lock);
  sz = p->mm->sz;
  if(n > 0){
    if((sz = uvmalloc(p->mm->pagetable, sz, sz + n, PTE_W)) == 0) {
      release(&p->mm->lock);
      return -1;
    }
  } else if(n < 0){
    sz = uvmdealloc(p->mm->pagetable, sz, sz + n);
  }
  p->mm->sz = sz;
  release(&p->mm->lock);
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
fork(void)
{
  int pid;
  struct proc *np;
  struct proc *p = myproc();
  if((np = create_proc()) == 0) {
    return -1;
  }
  if(uvmcopy(p->mm->pagetable, np->mm->pagetable, p->mm->sz) < 0){
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->mm->sz = p->mm->sz;
  
  // copy vma
  acquire(&p->mm->lock);
  acquire(&np->mm->lock);
  if(proc_copy_vma(p, np) < 0){
    release(&np->mm->lock);
    release(&p->mm->lock);
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  /* VMA ranges live above p->sz at addresses uvmcopy never touched:
   * copy the faulted-in pages so the child actually sees the parent's
   * data (it used to fault into fresh zero pages instead) */
  if(proc_copy_vma_pages(p, np) < 0){
    release(&np->mm->lock);
    release(&p->mm->lock);
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  release(&np->mm->lock);
  release(&p->mm->lock);

  // TODO: let's just copy the leader thread right now
  // copy saved user registers.
  *(np->tg.group_leader->trapframe) = *(p->tg.group_leader->trapframe);

  // Cause fork to return 0 in the child.
  np->tg.group_leader->trapframe->a0 = 0;

  // the child inherits COPIES of the open file descriptors and
  // of the cwd (a fork never shares them)
  fdt_copy(np->fdt, p->fdt);
  safestrcpy(np->name, p->name, sizeof(np->name));
  sighandinit(np->tg.group_leader); // init the signal handler
  pid = np->pid;
  strncpy(np->cinfo->path, p->cinfo->path, MAXPATH);
  // release(&np->tg.group_leader->lock);
  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&p->lock);
  append_child(p, np);
  release(&p->lock);
  
  // acquire(&np->lock);
  // np->state = RUNNABLE;
  // change the leader thread's state
  // acquire(&np->tg.lock);
  acquire(&np->tg.group_leader->lock);
  tcb_q_change_state(np->tg.group_leader, TCB_RUNNABLE);
  release(&np->tg.group_leader->lock);
  // release(&np->tg.lock);
  // release(&np->lock);
  
  return pid;
}

/**
 * @brief clone a new process, copying the parent.
 * 
 * @property  * @property int clone(typeof(int (void *_Nullable)) *fn,
                 void *stack,
                 int flags,
                 pid_t *_Nullable parent_tid,
                    void *_Nullable tls,
                    pid_t *_Nullable child_tid 

 * @param flags flags for clone, see sched.h
 * @param stack stack address for the new process
 * @param ptid ptid address for the new process, used for CLONE_PARENT_SETTID
 * @param tls tls address for the new process, used for CLONE_SETTLS
 * The TLS (Thread Local Storage) descriptor is set to tls.

              The interpretation of tls and the resulting effect is
              architecture dependent.  On x86, tls is interpreted as a
              struct user_desc * (see set_thread_area(2)).  On x86-64 it
              is the new value to be set for the %fs base register (see
              the ARCH_SET_FS argument to arch_prctl(2)).  On
              architectures with a dedicated TLS register, it is the new
              value of that register. tp in arch risc-v
 * @param ctid ctid address for the new process, used for CLONE_CHILD_CLEARTID and CLONE_CHILD_SETTID
 * @return return the pid of the new process if success, -1 if failed
 */
int do_clone(int flags, uint64 stack, uint64 ptid, uint64 tls, uint64 ctid)
{
  int pid;
  struct proc *np = NULL;
  struct proc *p = myproc();
  struct tcb *t = NULL;

  if(flags & CLONE_THREAD) {
    // if CLONE_THREAD, we just create a new thread in the same process
    if((t = alloc_thread(thread_forkret)) == 0) {
      return -EAGAIN; /* tcb pool exhausted */
    }
    int jret = proc_join_thread(p, t, NULL);
    if(jret < 0) {
      /* proc_join_thread already undid its join on failure (the
       * thread-limit EAGAIN and the trapframe-alloc failure both
       * unlink and drop the count themselves): free the raw thread
       * only (free_thread returns with t->lock held, and the lock
       * must be released afterwards) */
      free_thread(t);
      release(&t->lock);
      return jret; /* -EAGAIN (thread limit) or tf_alloc failure */
    }
  } else {
    // allocate a process
    if((np = create_proc()) == 0) {
      return -EAGAIN; /* proc table or pid space exhausted */
    }
    t = np->tg.group_leader;
    acquire(&t->lock);
  }
  // TODO: let's just copy the leader thread right now
  // copy saved user registers. NOTE: copy the CALLING thread's context,
  // not the group leader's (pthread_create can run on any thread).
  {
    struct tcb *cur = mythread();
    *(t->trapframe) = *(cur->trapframe);
    /* the caller's user FP state is still live in the hart registers
     * (the kernel never emits FP instructions): capture it into the
     * child's context so fork/clone children inherit it */
    fpu_save(&t->context);
  }
  // Cause fork to return 0 in the child.
  t->trapframe->a0 = 0;

  if(flags & CLONE_SETTLS) {
    t->trapframe->tp = tls; // set the tp register
  }
  if(flags & CLONE_CHILD_SETTID) {
    if(copyout(p->mm->pagetable, ctid, (char *)&t->tid, sizeof(t->tid)) < 0) {
      goto bad;
    }
    t->set_child_tid = ctid; // for debug
  }
  if(flags & CLONE_CHILD_CLEARTID) {
    // clear when exit
    t->clear_child_tid = ctid;
  }
  if(stack) {
    t->trapframe->sp = stack;
  }
  if(flags & CLONE_SIGHAND) {
    t->sigs = p->tg.group_leader->sigs; // share the signal handler
    atomic_fetch_add(&t->sigs->ref, 1); // increment the reference count
  } else {
    sighandinit(t); // init the signal handler
  }
  if(flags & CLONE_PARENT_SETTID) {
    // set the parent tid
    if(copyout(p->mm->pagetable, ptid, (char *)&t->tid, sizeof(t->tid)) < 0) {
      goto bad;
    }
  }
  if(np == NULL) {
    // if np is NULL, we are just creating a thread
    tcb_q_change_state(t, TCB_RUNNABLE);
    release(&t->lock);
    return t->tid; // return the thread id
  }

  /*
    create a process
  */
  int shared_mm = 0;   /* the CLONE_VM share path was taken (below) */
  if(flags & CLONE_VM) {
    /* b18: cross-process CLONE_VM -- the child shares the WHOLE mm
     * (pagetable, VMA list, lock, asid, tlb_gen), like Linux. The
     * last user tears it down in proc_exit. Without CLONE_VFORK a
     * stack argument is REQUIRED: without one the child would run
     * on the very pages of the parent's stack (same pagetable, same
     * saved sp) while the parent keeps running.
     * CLONE_VM|CLONE_VFORK (true vfork, b29) takes this same share
     * and MAY pass no stack: the child runs on the parent's own
     * user stack, which is exactly the vfork contract -- the parent
     * is suspended below until the child execs (its exec detaches
     * it from this shared mm; the parent's image survives intact,
     * b18) or exits, and the child is contractually limited to
     * exec/exit. CLONE_THREAD implies CLONE_VM but is handled by
     * the in-process branch far above. */
    if(stack == 0 && !(flags & CLONE_VFORK)) {
      release(&t->lock);
      freeproc(np);
      release(&np->lock);
      return -EINVAL;
    }
    shared_mm = 1;
    /* the allocproc-made mm is switched out for a share of the
     * parent's -- keep the pointer so the old one can be freed
     * after the trapframe re-target */
    mm_struct_t *npmm = np->mm;

    /* take the share FIRST: tf_retarget below must find the shared
     * table through t->p->mm */
    acquire(&p->mm->lock);
    __sync_fetch_and_add(&p->mm->refcnt, 1);
    release(&p->mm->lock);
    np->mm = p->mm;
    /* np's mm IS p's mm now: sz (the break) shares with it too --
     * a brk() in one sharer moves every sharer (b23) */

    /* re-establish the leader's trapframe against the SHARED table:
     * riscv's lives in a per-mm VA window that was allocated
     * against the (about-to-be-freed) allocproc table -- without
     * this the child would return to user through a freed window
     * (or resurrect the PARENT's trapframe). MUST run before the
     * old table is freed: tf_retarget's tf_free unmaps the leader's
     * slot from it (freewalk: leaf otherwise). */
    if(arch_thread_tf_retarget(t, npmm->pagetable) < 0) {
      /* window full / out of memory: put np back on its own mm,
       * drop the share, and fail like the other paths */
      np->mm = npmm;
      __sync_fetch_and_add(&p->mm->refcnt, -1);
      release(&t->lock);
      freeproc(np);
      release(&np->lock);
      return -ENOMEM;
    }

    /* the old table now holds only the arch's own regions */
    proc_freepagetable(npmm->pagetable, 0, 0);
    kfree(npmm);
    /* the fresh trapframe page is ZERO: rebuild the child's
     * register image on it -- the parent's live trapframe, the
     * fork()-style a0=0, the caller's stack, and the TLS pointer,
     * exactly as the early path set them up on the (now-gone)
     * allocproc trapframe */
    {
      struct tcb *cur = mythread();
      *(t->trapframe) = *(cur->trapframe);
      fpu_save(&t->context);
      t->trapframe->a0 = 0;
      if(stack)
        t->trapframe->sp = stack;
      if(flags & CLONE_SETTLS)
        t->trapframe->tp = tls;
    }
    /* the child runs on its own stack (the stack argument was
     * written into the trapframe above), everything else -- the
     * register image included -- is a copy of the parent's */
    /* fall through to the common process-registration tail below
     * (share_done): fd inheritance etc. all apply to the shared-mm
     * child exactly as to a fork child */
    goto share_done;
  }
  /* the fork-COPY path: plain fork(), and CLONE_VFORK WITHOUT
   * CLONE_VM (folded here -- nothing is shared, so there is
   * nothing to suspend the parent for; no producer in the wild
   * sends that pair). CLONE_VM|CLONE_VFORK never reaches here:
   * it takes the share above and suspends the parent in the tail
   * (b29). */
  if(uvmcopy(p->mm->pagetable, np->mm->pagetable, p->mm->sz) < 0){
    release(&t->lock);
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  // CLONE_FS / CLONE_FILES are honoured in the share_done tail,
  // where both the fork-copy path and the CLONE_VM path converge
  if(proc_copy_vma(p, np) < 0) {
    release(&t->lock);
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  acquire(&p->mm->lock);
  acquire(&np->mm->lock);
  if(proc_copy_vma_pages(p, np) < 0) {
    release(&np->mm->lock);
    release(&p->mm->lock);
    release(&t->lock);
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  release(&np->mm->lock);
  release(&p->mm->lock);
  np->mm->sz = p->mm->sz;
share_done:
  /* b20: CLONE_FILES shares the whole fd table (close/open in the
   * child lands in the parent's table and vice versa); without the
   * flag the child gets a dup'd copy, like fork. CLONE_FS shares
   * the cwd the same way (chdir in one moves every sharer). */
  if(flags & CLONE_FILES){
    fdt_put(np->fdt, np->pid);      /* drop the allocproc table */
    np->fdt = fdt_share(p->fdt);
  } else {
    fdt_copy(np->fdt, p->fdt);
  }
  if(flags & CLONE_FS){
    fs_put(np->cinfo);              /* drop the allocproc cwd */
    np->cinfo = fs_share(p->cinfo);
  } else {
    strncpy(np->cinfo->path, p->cinfo->path, MAXPATH);
  }

  safestrcpy(np->name, p->name, sizeof(np->name));

  pid = np->pid;

  /* t->lock is held since the top of do_clone; np->lock must be
   * released too (create_proc returned with it held) */
  release(&t->lock);
  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&p->lock);
  append_child(p, np);
  release(&p->lock);

  acquire(&t->lock);
  tcb_q_change_state(t, TCB_RUNNABLE);
  release(&t->lock);

  /* true vfork (b29): the parent is SUSPENDED here -- the child
   * runs on the parent's own stack/pages (shared mm, possibly no
   * stack argument) and must be the only one touching them until
   * it execs or exits. Sleep on OUR OWN chan exactly like waitpid
   * does: the child's exec-detach (exec.c) and its exit both
   * wakeup_chan(their parent) while holding wait_lock, so the
   * condition check and the sleep registration below cannot lose
   * a wake (the waker either sees us SLEEPING or we see the
   * condition change -- the waitpid discipline).
   * Resumed on: the child's exec (its mm became a fresh one, our
   * image survives untouched -- the b18 detach), or its exit
   * (ZOMBIE; the mm share simply drops). */
  if(shared_mm && (flags & CLONE_VFORK)) {
    /* wait_one's discipline (NOT xv6's): thread_sleep RETURNS WITH
     * wait_lock re-acquired -- take the lock ONCE and let every
     * sleep return re-take it (a fresh acquire per loop iteration
     * double-acquires and panics) */
    acquire(&wait_lock);
    while(!(np->state == ZOMBIE || np->state == UNUSED ||
            np->mm != p->mm)) {
      thread_sleep(p, &wait_lock, NULL);
    }
    release(&wait_lock);
  }

  return pid;

bad:
  printf("clone: bad path\n");
  if(np) {
    /* freeproc unlinks and frees every thread in np's group, including
     * t (== np's group leader): release t->lock first, and np->lock
     * after freeproc, like the other error paths */
    release(&t->lock);
    freeproc(np);
    release(&np->lock);
  } else if(t) {
    /* in-process thread (CLONE_THREAD): unlink it from the group and
     * drop the count proc_join_thread took. t->lock is still held
     * (alloc_thread returns with it). */
    acquire(&p->tg.lock);
    list_del_reinit(&t->threads);
    release(&p->tg.lock);
    atomic_fetch_dec(&p->tg.thread_cnt);
    free_thread(t);
    release(&t->lock);
  }
  return -1;
}
// initproc接管即将退出的父进程的所有子进程
// 将p所有子进程的父进程修改为initproc,并wakeup(initproc)
// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for(pp = proc; pp < &proc[NPROC]; pp++){
    if(pp->parent == p){
      pp->parent = initproc;
      thread_wakeup_chan(initproc);
    }
  }
}

/**
 * @brief Exit the current process.  Does not return.
 * @brief An exited process remains in the zombie state
 * @brief until its parent calls wait().
 * 
 * @param status exit status 
 * @attention never call this function with thread's lock held!!!!!, also with no other lock held!!!! (noff must == 0)
 * @details this function is called after every thread in the process has exited
 */
void proc_exit(int status)
{
  struct proc *p = myproc();
  // struct tcb *t = mythread();
  if(p == initproc)
    panic("init exiting");

  /* b20: drop the fd table HERE, not in freeproc: a zombie keeps
   * no open files, so pipe readers see EOF the moment the last
   * holder exits (not when the zombie is reaped). With a shared
   * table (CLONE_FILES) the last sharer's drop closes everything;
   * the survivors' fds stay alive. Record locks die with the table
   * (keyed by the last sharer's pid). */
  fdt_put(p->fdt, p->pid);
  p->fdt = 0;

  /* b18: a zombie keeps its mm share -- cross-process CLONE_VM
   * survivors may still be using the mm, and the zombie itself
   * does not touch user memory again. The teardown (writeback,
   * page tables, the mm object) happens in freeproc, which also
   * serves fork-failure paths -- see there for the last-user rule. */

  acquire(&wait_lock);
  
  acquire(&p->lth_exitlock);
  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  thread_wakeup_chan(p->parent);
  
  acquire(&p->lock);

  p->xstate = status;
  p->xstate <<= 8; // shift to high byte
  pcb_q_change_state(p, ZOMBIE);
  
  siginfo_t info;
  struct proc *pp = p->parent;
  signal_info_init(SIGCHLD, &info, 1);
  /* NOT under the leader's lock -- see itimer_tick's deadlock note
   * (the old comment about waking outside the lock was this same
   * bug, half-fixed: the send itself took the siglock while we held
   * t->lock) */
  thread_send_signal(pp->tg.group_leader, &info); // send SIGCHLD to the group leader thread
  thread_try_wakeup(pp->tg.group_leader);

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  // thread_sched();
  // panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
wait_one(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();
  // struct tcb *t = mythread();

  acquire(&wait_lock);    

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(pp = proc; pp < &proc[NPROC]; pp++){
      if(pp->parent == p){
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if(pp->state == ZOMBIE){
          // Found one.
          pid = pp->pid;
          if(addr != 0 && copyout(p->mm->pagetable, addr, (char *)&pp->xstate,
                                  sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children. 
    if(!havekids || proc_killed(p)){
      release(&wait_lock);
      return -1;
    }

    // Wait for a child to exit.
    thread_sleep(p, &wait_lock, NULL);  //DOC: wait-sleep
  }
}

/**
 * @brief wait4: the ONE reaping implementation
 *
 * @param pid -1 means wait for ANY child, > 0 means that specific child
 * @param pstatus child process's status
 * @param options only WNOHANG is honored (WUNTRACED/WCONTINUED need job
 *        control, which the kernel does not have)
 * @return the reaped child's pid, 0 (WNOHANG, nothing ready yet), or
 *         -ECHILD (no matching child at all)
 *
 * The sleep is on OUR OWN chan (the waitpid discipline): every child's
 * exit wakes its parent under wait_lock. A waiter for a SPECIFIC child
 * is therefore also woken by its siblings' exits -- the loop just
 * rescans and sleeps again (a spurious wake costs one scan; the
 * correctness comes from rechecking under wait_lock, the same
 * discipline as the vfork parent in do_clone, b29).
 */
pid_t wait4(pid_t pid, uint64 pstatus, int options) {
  struct proc *pp;
  int havekids;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(pp = proc; pp < &proc[NPROC]; pp++){
      if(pp->parent == p && (pid == -1 || pid == pp->pid)){
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if(pp->state == ZOMBIE){
          // Found target child process.
          if(pstatus != 0 && copyout(p->mm->pagetable, pstatus, (char *)&pp->xstate,
                                  sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -EFAULT;
          }
          pid_t got = pp->pid;
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return got;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any (matching) children.
    if(!havekids || proc_killed(p)){
      release(&wait_lock);
      return -ECHILD;
    }

    // WNOHANG: return immediately if no child has exited.
    if(options & WNOHANG) {
      release(&wait_lock);
      return 0;
    }
    // Wait for a child to exit.
    thread_sleep(p, &wait_lock, NULL);  //DOC: wait-sleep
  }

}

/**
 * @brief entrance for waiting for a specific child process to exit
 * 
 * @param pid -1 means wait for any child process, any value greater than 0 means wait for the specific child process
 * @param wstatus the status of the exited child process
 * @param options specify the behavior of waitpid, in wait.h
 * @return child process's pid
 */
pid_t waitpid(pid_t pid, uint64 wstatus, int options) {
  /* process groups are not supported (every proc is its own group):
   * pid == 0 (wait for this process group) and pid < -1 (wait for
   * process group -pid) have nothing to wait for; -EINVAL instead of
   * the old panic. */
  if(pid < -1 || pid == 0) {
    return -EINVAL;
  }
  /* wait4 is the single implementation: pid == -1 (any child,
   * with or without options -- the old waitpid(-1, ..., WNOHANG)
   * fell into wait4's pid-matching scan, never matched, and
   * returned -ECHILD) and pid > 0 (specific child) both land here */
  return wait4(pid, wstatus, options);
}



// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
proc_kill(int pid, sig_t sig)
{
  struct proc *p;
  int alive;

  if(pid <= 0) {
    Warn("proc_kill: pid <= 0, not support right now!");
    return -1;
  }

  /* pid table lookup instead of the old whole-table scan (the scan
   * took every slot's lock: ~55us per kill under TCG, and signal
   * benchmarks hammer kill()). The hash gives a stable pointer
   * because pid reuse is delayed; the slot state and pid are
   * re-verified under p->lock. */
  for(;;) {
    if((p = pid_hash_find(pid)) == 0)
      return -1;
    acquire(&p->lock);
    if(p->pid != pid) {
      /* slot was reclaimed between the lookup and here (delayed
       * reuse makes this practically impossible; retry anyway) */
      release(&p->lock);
      continue;
    }
    alive = (p->state != UNUSED && p->state != ZOMBIE);
    release(&p->lock);
    /* kill(pid, 0) is a pure existence probe (lmbench do_send
     * hammers it): no signal machinery, no per-call console spam */
    if (sig == 0)
      return alive ? 0 : -1;
    acquire(&p->lock);
    proc_sendsignal_all_thread(p, sig, 0); // send signal to all threads in the process
    release(&p->lock);
    return 0;
  }
}

void
proc_setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
proc_killed(struct proc *p)
{
  int k;
  
  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if(user_dst){
    return copyout(p->mm->pagetable, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if(user_src){
    return copyin(p->mm->pagetable, dst, src, len);
  } else {
    memmove(dst, (char*)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused", 
  [USED]      "used",
  // [SLEEPING]  "sleep ",
  // [RUNNABLE]  "runble",
  // [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  struct proc *p;
  char *state;

  printf("\n");
  for(p = proc; p < &proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printf("%d %s %s", p->pid, state, p->name);
    printf("\n");
  }
}

int procs_cnt(void) {
  int cnt = 0;

  cnt += get_queue_count(&used_p_q);
  cnt += get_queue_count(&zombie_p_q);

  return cnt;
}

/**
 * @brief send a signal to all threads in the process
 * 
 * @param p process
 * @param signo signal number
 * @param opt options for the signal, see signal.h
 * @attention call with the process' lock held
 */
void proc_sendsignal_all_thread(struct proc *p, sig_t signo, int opt) {
  struct tcb *t_cur = NULL;
  struct tcb *t_tmp = NULL;
  siginfo_t info;
  acquire(&p->tg.lock);
  list_for_each_entry_safe(t_cur, t_tmp, &p->tg.threads, threads) {
      signal_info_init(signo, &info, opt);

      /* NOT under t_cur->lock -- see itimer_tick's deadlock note:
       * a target blocked in sigsuspend/sigtimedwait holds its
       * siglock while acquiring t->lock in thread_sleep, so taking
       * t->lock -> siglock here deadlocked both harts */
      thread_send_signal(t_cur, &info);
      thread_try_wakeup(t_cur);

      // one thread may wait for the sig
      acquire(&t_cur->sig_pending.siglock);
      thread_wakeup_chan_timeout((void*) signo, get_ticksnow());
      release(&t_cur->sig_pending.siglock);
  }
  release(&p->tg.lock);
  if (signo == SIGKILL || signo == SIGSTOP) {
      // proc_setkilled(p);
      p->killed = 1; // set the killed flag
  }
}
