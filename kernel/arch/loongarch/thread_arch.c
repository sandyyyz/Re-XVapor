/* arch/loongarch/thread_arch.c: the loongarch thread/process
 * context model behind include/arch_thread.h. The kernel runs in
 * the DMW window, so there is no kernel page table, no trampoline
 * mapping and no user-VA trapframe window: each tcb gets a kalloc'd
 * kstack page with the trapframe frozen at its top (the frame the
 * eentry vector builds lands exactly there -- trap_ksp).
 *
 * kstack pages are allocated at ctx_setup and never freed (like
 * the riscv static KSTACK window, the pool is bounded by NTHREADS;
 * freeing the stack a dying thread is still running on would need
 * deferred reclamation -- revisit with SMP).
 */
#include "types.h"
#include "arch.h"
#include "param.h"
#include "proc.h"
#include "thread.h"
#include "vm.h"
#include "kalloc.h"
#include "defs.h"

/* dynamic stacks: the arch owns t->kstack (see the header) */
uint64
arch_thread_kstack(int idx)
{
  (void)idx;
  return 0;
}

int
arch_thread_ctx_setup(struct tcb *t)
{
  t->kstack = (uint64)kalloc();
  if (t->kstack == 0)
    return -1;
  /* the trapframe is frozen at the kstack top (arch_thread_tf_alloc):
   * the C stack must start BELOW it, or the first swtch into the
   * thread runs thread_forkret's prologue right over tf->era/prmd
   * (b10-6b: the user PC came up as a pushed sp value). */
  t->context.sp = t->kstack + PGSIZE - 288;
  return 0;
}

int
arch_thread_tf_alloc(struct tcb *t)
{
  /* the trapframe sits at the top of the kstack page; slot offsets
   * are frozen (vectors.S): the 288-byte frame the eentry path
   * builds ends exactly at kstack + PGSIZE */
  t->trapframe = (struct trapframe *)(t->kstack + PGSIZE - 288);
  return 0;
}

void
arch_thread_tf_free(struct tcb *t)
{
  /* the kstack (and with it the trapframe) is pool-owned for the
   * lifetime of the tcb -- see the file comment */
  (void)t;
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

int
arch_proc_pt_map(struct proc *p, pagetable_t pt)
{
  /* no trampoline/sigreturn mappings: the kernel image in the DMW
   * window is the trap vector; the sigret blob lands with the
   * signals batch (SIGRETURN placeholder VA in arch/loongarch.h) */
  (void)p;
  (void)pt;
  return 0;
}

void
arch_proc_pt_unmap(pagetable_t pt, int unmap_ttf)
{
  (void)pt;
  (void)unmap_ttf;
}
