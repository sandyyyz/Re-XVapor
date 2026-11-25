#ifndef __MEMLAYOUT_H
#define __MEMLAYOUT_H
#include "param.h"
// Physical memory layout

// qemu -machine virt is set up like this,
// based on qemu's hw/riscv/virt.c:
//
// 00001000 -- boot ROM, provided by qemu
// 02000000 -- CLINT
// 0C000000 -- PLIC
// 10000000 -- uart0 
// 10001000 -- virtio disk 
// 80000000 -- boot ROM jumps here in machine mode
//             -kernel loads the kernel here
// unused RAM after 80000000.

// the kernel uses physical memory thus:
// 80000000 -- entry.S, then kernel text and data
// end -- start of kernel page allocation area
// PHYSTOP (physical memory bound) moved to arch/riscv.h with the
// b10-5c arch layer; KERNBASE below is the riscv platform layout
// and stays for the riscv device/boot code.

// shutdown ??
#define FINISHER_BASE 0x100000L

// qemu puts UART registers here in physical memory.
#define UART0 0x10000000L
#define UART0_IRQ 10

// virtio mmio interface
/* VIRTIO0 moved to arch/riscv.h (b10-5d); VIRTIO0_IRQ stays: only
 * the riscv PLIC glue (arch/riscv/{plic.c,trap.c}) uses it. */
#define VIRTIO0_IRQ 1

// core local interruptor (CLINT), which contains the timer.
#define CLINT 0x2000000L
#define CLINT_MTIMECMP(hartid) (CLINT + 0x4000 + 8*(hartid))

// qemu puts platform-level interrupt controller (PLIC) here.
#define PLIC 0x0c000000L
#define PLIC_PRIORITY (PLIC + 0x0)
#define PLIC_SENABLE(hart) (PLIC + 0x2080 + (hart)*0x100)
#define PLIC_SPRIORITY(hart) (PLIC + 0x201000 + (hart)*0x2000)
#define PLIC_SCLAIM(hart) (PLIC + 0x201004 + (hart)*0x2000)

// for opensbi

#define KERNBASE 0x80200000L

// map the trampoline page to the highest address,
// in both user and kernel space.
#define TRAMPOLINE (MAXVA - PGSIZE)

// the kernel stack grows down from KSTACKTOP.
#define KSTACK_PAGE 64
#define MAX_THREAD NTHREADS_PER_PROC
// now every single thread has its own kernel stack
// map kernel stacks beneath the trampoline,
// each surrounded by invalid guard pages.'
// KSTACK means KSTACK_BASE actrually 
#define KSTACK(t) (TRAMPOLINE - ((t) + 1) * (KSTACK_PAGE + 1) * PGSIZE)
#define BRKTOP KSTACK(NTHREADS + 1) // bottom of the kernel stack

// user space

/* SIGRETURN (the sigret trampoline's user VA) moved to the arch
 * headers (b10-6); this anchor keeps the per-thread window below
 * it (MAXVA - PGSIZE - 2*PGSIZE == SIGRETURN - PGSIZE) */
#define TRAPFRAME ((MAXVA - PGSIZE) - 2 * PGSIZE)
// thread-exclusive
#define THREAD_TRAPFRAME(idx) (TRAPFRAME - (idx) * PGSIZE)
// #define KSTACK(t) (THREAD_TRAPFRAME(MAX_THREAD - 1 - (t)) - KSTACK_PAGE * PGSIZE)


#endif