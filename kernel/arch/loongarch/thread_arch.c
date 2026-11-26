/* arch/loongarch/thread_arch.c: the loongarch thread/process
 * context model behind include/arch_thread.h. The kernel runs in
 * the DMW window, so there is no kernel page table, no trampoline
 * mapping and no user-VA trapframe window: each tcb gets a kalloc'd
 * KSTACK_PAGES-page kstack with the trapframe frozen at its top
 * (the frame the eentry vector builds lands exactly there --
 * trap_ksp).
 *
 * The pages must be PHYSICALLY CONTIGUOUS: the DMW window maps
 * pa==va directly, and unlike riscv (whose kernel page table glues
 * arbitrary pages into the KSTACK(idx) VA window) there is
 * nothing to remap with. The one-page stacks of the bring-up
 * batches overflowed on deep kernel paths: sys_execve + execve +
 * ext4/bio/virtio carry ~3.5KB of locals alone, and the garbage
 * the overflow reached (era/prmd = 0x0101.. -- a kfree'd page's
 * junk fill) jumped the kernel to 0x0101010101010101.
 *
 * kstacks come from a boot-time pool of NTHREADS contiguous runs
 * (kstack_pool below): allocated once from the pristine freelist,
 * recycled in arch_thread_tf_free.
 */
#include "types.h"
#include "arch.h"
#include "param.h"
#include "proc.h"
#include "thread.h"
#include "vm.h"
#include "kalloc.h"
#include "defs.h"
#include "memlayout.h"   /* KSTACK_PAGESS */

/* dynamic stacks: the arch owns t->kstack (see the header) */
uint64
arch_thread_kstack(int idx)
{
  (void)idx;
  return 0;
}

/* allocate KSTACK_PAGES physically contiguous pages (see the file
 * comment). kalloc's freelist hands out addresses in no contiguity
 * order once fragmented, so over-allocate a handful, take the
 * first contiguous run and free the rest. */
#define KSTACK_SLOP 16

/* The kstack pool (b11): NTHREADS stacks allocated ONCE, on first
 * use, from the still-pristine boot freelist, then recycled forever
 * via arch_thread_tf_free. The old on-demand kstack_alloc_contig
 * per thread starved on the SECOND fork already: every allocation
 * returns its 16 slop pages to the freelist HEAD, so a later
 * allocation's 80-page sample hit mostly previous slop runs (16
 * pages each) and found no contiguous 64-run -- with ~60k pages
 * free ("no contiguous run in 80 pages", EAGAIN from fork). And
 * stacks were never freed (the pre-pool design), so the pool
 * bounds the permanent reservation at NTHREADS*64 pages.
 *
 * Recycling a dying thread's stack is safe once the pool INDEX is
 * protected (b16: the push happens on one cpu in free_thread while
 * another cpu allocates): the push itself stays lock-free, but the
 * stack is only WRITTEN again when the owning new thread first runs
 * (swtch restores ra/sp; the eentry path builds the trapframe at
 * the top) -- by then the dying thread has swtch'd away through
 * thread_sched on its own cpu. */
static uint64 kstack_pool[NTHREADS];
static int kstack_pool_free;   /* # of free stacks in the pool */
static int kstack_pool_init_done;
/* zero-initialized .bss lock == unlocked; initlock() only fills the
 * debug name, and this pool comes up before any generic init hook
 * runs -- the pool init inside kstack_pool_alloc() is under the
 * lock already (primary cpu, before smp_go releases the others) */
static struct spinlock kstack_pool_lock;
static uint64 kstack_alloc_contig(void);

static uint64
kstack_pool_alloc(void)
{
  uint64 ks;
  acquire(&kstack_pool_lock);
  if(!kstack_pool_init_done) {
    for(int i = 0; i < NTHREADS; i++) {
      uint64 ks = kstack_alloc_contig();
      if(ks == 0)
        panic("kstack_pool_init: no contiguous run (freelist fragmented?)");
      kstack_pool[kstack_pool_free++] = ks;
    }
    kstack_pool_init_done = 1;
  }
  if(kstack_pool_free == 0) {
    release(&kstack_pool_lock);
    return 0; /* all NTHREADS stacks in use */
  }
  ks = kstack_pool[--kstack_pool_free];
  release(&kstack_pool_lock);
  return ks;
}

static void
kstack_pool_free_stack(uint64 ks)
{
  acquire(&kstack_pool_lock);
  if(kstack_pool_free >= NTHREADS)
    panic("kstack_pool_free: overflow");
  kstack_pool[kstack_pool_free++] = ks;
  release(&kstack_pool_lock);
}

/* allocate KSTACK_PAGES physically contiguous pages (see the file
 * comment). kalloc's freelist hands out addresses in no contiguity
 * order once fragmented, so over-allocate a handful, take the
 * first contiguous run and free the rest. */
static uint64
kstack_alloc_contig(void)
{
  char *pages[KSTACK_PAGES + KSTACK_SLOP];
  int n = KSTACK_PAGES + KSTACK_SLOP;
  uint64 base = 0;

  for(int i = 0; i < n; i++) {
    if((pages[i] = kalloc()) == 0) {
      for(int j = 0; j < i; j++)
        kfree(pages[j]);
      return 0;
    }
  }
  /* insertion sort, descending */
  for(int i = 1; i < n; i++) {
    char *p = pages[i];
    int j = i - 1;
    while(j >= 0 && (uint64)pages[j] < (uint64)p) {
      pages[j + 1] = pages[j];
      j--;
    }
    pages[j + 1] = p;
  }
  for(int i = 0; i + KSTACK_PAGES <= n; i++) {
    uint64 lo = (uint64)pages[i + KSTACK_PAGES - 1];
    uint64 hi = (uint64)pages[i];
    if(hi - lo == (KSTACK_PAGES - 1) * PGSIZE) {
      base = lo;
      /* free everything outside [i, i+KSTACK_PAGES) */
      for(int j = 0; j < i; j++)
        kfree(pages[j]);
      for(int j = i + KSTACK_PAGES; j < n; j++)
        kfree(pages[j]);
      return base;
    }
  }
  for(int i = 0; i < n; i++)
    kfree(pages[i]);
  return 0;
}

int
arch_thread_ctx_setup(struct tcb *t)
{
  t->kstack = kstack_pool_alloc();
  if(t->kstack == 0)
    return -1;
  /* the trapframe is frozen at the kstack top (arch_thread_tf_alloc):
   * the C stack must start BELOW it, or the first swtch into the
   * thread runs thread_forkret's prologue right over tf->era/prmd
   * (b10-6b: the user PC came up as a pushed sp value). */
  t->context.sp = t->kstack + KSTACK_PAGES * PGSIZE - 288;
  return 0;
}

int
arch_thread_tf_alloc(struct tcb *t)
{
  /* the trapframe sits at the top of the kstack; slot offsets are
   * frozen (vectors.S): the 288-byte frame the eentry path builds
   * ends exactly at kstack + KSTACK_PAGES * PGSIZE */
  t->trapframe =
    (struct trapframe *)(t->kstack + KSTACK_PAGES * PGSIZE - 288);
  return 0;
}

int
arch_thread_tf_retarget(struct tcb *t, pagetable_t oldpt)
{
  /* the trapframe rides the kstack, not the page table: switching
   * the shared table changes nothing (and the kstack must NOT be
   * freed -- allocproc handed it to this thread) */
  (void)t;
  (void)oldpt;
  return 0;
}

void
arch_thread_tf_free(struct tcb *t)
{
  /* return the stack to the pool (single-CPU safe -- see the pool
   * comment above; the trapframe rides the stack's top page) */
  if(t->kstack) {
    kstack_pool_free_stack(t->kstack);
    t->kstack = 0;
  }
}

int
arch_thread_tf_move(struct tcb *t, pagetable_t new)
{
  /* nothing to remap: the trapframe is on the kstack, not in the
   * (old) process page table */
  (void)t;
  (void)new;
  return 0;
}

extern char __user_rt_sigreturn[];  /* sigret.S */

int
arch_proc_pt_map(struct proc *p, pagetable_t pt)
{
  /* no trampoline mapping (the kernel image in the DMW window is
   * the trap entry/exit), but the signal-return trampoline needs
   * its user page: setup_rt_frame points every handler's return
   * address at SIGRETURN (ipc/signal.c). Without this, the first
   * signal handler return jumped to the unmapped placeholder VA
   * (ecode 3, fetch fault at MAXVA-2*PGSIZE) and killed the
   * process -- busybox ash dies on the first child exit. */
  (void)p;
  if(mappages(pt, SIGRETURN, PGSIZE, (uint64)__user_rt_sigreturn,
              PTE_R | PTE_X | PTE_U) < 0)
    return -1;
  return 0;
}

void
arch_proc_pt_unmap(pagetable_t pt, int unmap_ttf)
{
  /* only unmap what arch_proc_pt_map mapped: the sigret page (the
   * blob's page is kernel image memory, never freed) */
  (void)unmap_ttf;
  uvmunmap(pt, SIGRETURN, 1, 0);
}
