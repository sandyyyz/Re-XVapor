/* arch/riscv/thread_arch.c: the riscv thread/process context model
 * behind include/arch_thread.h. Everything here was lifted out of
 * the generic proc.c/thread.c in b10-6: the static KSTACK window,
 * the per-process TRAMPOLINE/SIGRETURN/trapframe user-VA mappings.
 */
#include "types.h"
#include "arch.h"
#include "memlayout.h"     /* KSTACK, KSTACK_PAGE, THREAD_TRAPFRAME */
#include "param.h"
#include "proc.h"
#include "thread.h"
#include "vm.h"
#include "kalloc.h"
#include "defs.h"

extern char __user_rt_sigreturn[];  /* sigret.S */

/* the static kernel-stack VA for tcb idx (mapped into the kernel
 * page table at boot by thread_mapstacks in vm.c) */
uint64
arch_thread_kstack(int idx)
{
  return KSTACK(idx);
}

int
arch_thread_ctx_setup(struct tcb *t)
{
  t->context.sp = t->kstack + KSTACK_PAGE * PGSIZE;
  return 0;
}

int
arch_thread_tf_alloc(struct tcb *t)
{
  /* pick a free trapframe slot in [0, MAX_THREAD): thread exit
   * unmaps its trapframe, so slots are reusable. tidx used to be a
   * monotonic counter that ran past the window on the
   * (NTHREADS_PER_PROC+1)-th thread EVER created (even after
   * earlier ones exited), silently overlapping the mmap window. */
  for (t->tidx = 0; t->tidx < MAX_THREAD; t->tidx++) {
    pte_t *pte = walk(t->p->mm->pagetable, THREAD_TRAPFRAME(t->tidx), 0);
    if (pte == 0 || (*pte & PTE_V) == 0)
      break;
  }
  if (t->tidx == MAX_THREAD)
    return -EAGAIN; /* NTHREADS_PER_PROC threads already alive */
  t->trapframe = uvm_thread_trapframe(t->p->mm->pagetable, t->tidx);
  return t->trapframe ? 0 : -1;
}

void arch_thread_tf_free(struct tcb *t);

int
arch_thread_tf_retarget(struct tcb *t, pagetable_t oldpt)
{
  /* the window slot was allocated against the (about-to-be-freed)
   * allocproc table: release it from THERE (t->p->mm is already
   * the shared one -- unmapping through it would rip out the
   * PARENT's slot) and take a fresh slot in the shared table. The
   * caller rebuilds the register image on the fresh (zeroed) page. */
  uvmunmap(oldpt, THREAD_TRAPFRAME(t->tidx), 1, 1);
  return arch_thread_tf_alloc(t);
}

void
arch_thread_tf_free(struct tcb *t)
{
  /* only unmap a slot this thread actually mapped: a thread whose
   * join failed (thread-limit EAGAIN leaves tidx == MAX_THREAD and
   * no trapframe) has nothing mapped, and uvmunmap would panic */
  if (t->trapframe)
    uvmunmap(t->p->mm->pagetable, THREAD_TRAPFRAME(t->tidx), 1, 1);
}

int
arch_thread_tf_move(struct tcb *t, pagetable_t new)
{
  /* formerly transfer_trapframe in thread.c */
  pagetable_t old = t->p->mm->pagetable;
  uint64 tfva = THREAD_TRAPFRAME(t->tidx);
  acquire(&t->p->mm->lock);
  uvmunmap(old, tfva, 1, 0);
  release(&t->p->mm->lock);
  if (mappages(new, tfva, PGSIZE, (uint64)t->trapframe, PTE_R | PTE_W) < 0) {
    panic("transfer trapframe failed\n");
  }
  return 0;
}

int
arch_proc_pt_map(struct proc *p, pagetable_t pt)
{
  extern char trampoline[]; /* trampoline.S */
  (void)p;
  /* the trap entry/exit code at the highest user VA: only the
   * supervisor uses it, on the way to/from user space, so no U */
  if (mappages(pt, TRAMPOLINE, PGSIZE, (uint64)trampoline, PTE_R | PTE_X) < 0)
    return -1;
  if (mappages(pt, SIGRETURN, PGSIZE, (uint64)__user_rt_sigreturn,
               PTE_R | PTE_X | PTE_U) < 0)
    return -1;
  return 0;
}

void
arch_proc_pt_unmap(pagetable_t pt, int unmap_ttf)
{
  uvmunmap(pt, TRAMPOLINE, 1, 0);
  uvmunmap(pt, SIGRETURN, 1, 0);
  /* unmap every per-thread trapframe page that is actually still
   * mapped. The old loop bounded by myproc()'s thread_cnt was wrong
   * in both directions: after exec killed sibling threads (whose
   * trapframes free_thread already unmapped) the count was stale
   * and uvmunmap panicked on "not mapped"; with exited-but-reused
   * slots it leaked trapframe pages. Scanning the fixed
   * per-process trapframe window and checking presence is correct
   * in every case. */
  if (unmap_ttf)
    for (int i = 0; i < MAX_THREAD; i++) {
      pte_t *pte = walk(pt, THREAD_TRAPFRAME(i), 0);
      if (pte != 0 && (*pte & PTE_V))
        uvmunmap(pt, THREAD_TRAPFRAME(i), 1, 0);
    }
}
