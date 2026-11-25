#ifndef __VM_H
#define  __VM_H

#include "types.h"

/* vm.h: the arch-neutral memory-management interface, implemented
 * per arch (arch/riscv/vm.c, arch/loongarch/vm.c).
 *
 * CONTRACTS
 *  - pagetable_t/pte_t and the PTE_* flag bits come from
 *    arch/<arch>.h (flag BIT POSITIONS are per arch!).
 *  - walkaddr returns the leaf page's address in KERNEL-
 *    dereferenceable form (identity-mapped PA on riscv; DMW-tagged
 *    VA on loongarch), so copyin/copyout can memmove through it.
 *  - kvminit/kvminithart/kvmmap manage the KERNEL mapping: a real
 *    kernel page table on riscv; loongarch runs the kernel in the
 *    DMW window, so they are no-ops there.
 *  - The thread helpers (uvm_thread_trapframe, map_ustack) assume
 *    the per-thread stack/trapframe layout of the riscv memlayout;
 *    loongarch grows them with its SMP/threads batch.
 */

// vm.c
void            kvminit(void);
void            kvminithart(void);
void            kvmmap(pagetable_t, uint64, uint64, uint64, int);
int             mappages(pagetable_t, uint64, uint64, uint64, int);
pagetable_t     uvmcreate(void);
void            uvmfirst(pagetable_t, uchar *, uint);
uint64          uvmalloc(pagetable_t, uint64, uint64, int);
uint64          uvmdealloc(pagetable_t, uint64, uint64);
int             uvmcopy(pagetable_t, pagetable_t, uint64);
void            uvmfree(pagetable_t, uint64);
void            uvmunmap(pagetable_t, uint64, uint64, int);
void            uvmclear(pagetable_t, uint64);
pte_t *         walk(pagetable_t, uint64, int);
uint64          walkaddr(pagetable_t, uint64);
int             copyout(pagetable_t, uint64, char *, uint64);
int             copyin(pagetable_t, char *, uint64, uint64);
int             copyinstr(pagetable_t, char *, uint64, uint64);



// thread mm
struct trapframe *uvm_thread_trapframe(pagetable_t pagetable, int thread_idx);
uint64 map_ustack(pagetable_t pagetable, uint64 stack_low, int pages);
#endif