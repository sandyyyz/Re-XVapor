#ifndef __ARCH_THREAD_H
#define __ARCH_THREAD_H

/* arch_thread.h: the arch thread/process context model.
 *
 * Each arch implements these (link-time, like the device contract
 * in arch.h): riscv in arch/riscv/thread_arch.c, loongarch in
 * arch/loongarch/thread_arch.c.
 *
 * The models differ structurally:
 *  - riscv: kernel stacks for all NTHREADS tcbs live at static
 *    KSTACK() addresses mapped into the kernel page table at boot
 *    (thread_mapstacks, called from kvmmake); every process page
 *    table maps the TRAMPOLINE, the SIGRETURN trampoline and a
 *    per-thread TRAPFRAME window in user VA space.
 *  - loongarch: the kernel runs in the DMW window; each tcb gets a
 *    kalloc'd kstack page with the trapframe at its top; no
 *    trampoline mappings (the kernel image itself is the trap
 *    vector).
 */

struct tcb;
struct proc;

/* the static kernel-stack VA for tcb idx, or 0 when the arch
 * allocates stacks dynamically (kstack owner: arch_thread_setup) */
uint64 arch_thread_kstack(int idx);

/* set up a fresh tcb's kernel context (t->context.ra is already
 * set by the caller): fill t->kstack (if arch-owned) and
 * t->context.sp. Returns 0, or -1 (tcb back to UNUSED by caller). */
int arch_thread_ctx_setup(struct tcb *t);

/* give a joined thread its trapframe (riscv: pick a free slot in
 * the per-process user-VA window and map it -- needs p->mm->lock
 * held; loongarch: nothing, it sits on the kstack). Returns 0,
 * -EAGAIN (window full), or -1. */
int arch_thread_tf_alloc(struct tcb *t);

/* re-target the leader's trapframe when its process switches to a
 * SHARED mm (cross-process CLONE_VM): riscv's trapframe lives in a
 * per-mm VA window -- release the slot from the table it was
 * allocated against (oldpt, NOT t->p->mm, which is already the
 * shared one) and take a fresh slot in the shared table; the caller
 * rebuilds the register image on the fresh page. loongarch keeps
 * trapframes on kstacks and needs nothing. Returns 0, or -ENOMEM
 * if the window is full. */
int arch_thread_tf_retarget(struct tcb *t, pagetable_t oldpt);

/* release the trapframe of a dying thread (p->mm->lock held) */
void arch_thread_tf_free(struct tcb *t);

/* exec: carry t's trapframe over to the fresh pagetable */
int arch_thread_tf_move(struct tcb *t, pagetable_t new);

/* map the arch regions into a fresh process page table (riscv:
 * TRAMPOLINE + SIGRETURN). Returns 0/-1. */
int arch_proc_pt_map(struct proc *p, pagetable_t pt);

/* unmap the arch regions (riscv: TRAMPOLINE/SIGRETURN and, when
 * unmap_ttf, every still-mapped per-thread trapframe page) */
void arch_proc_pt_unmap(pagetable_t pt, int unmap_ttf);

#endif
