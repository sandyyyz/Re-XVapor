/* QEMU 'virt' (Loongson-3A5000 + LS7A1000) memory map, from the
 * machine's device tree (qemu-system-loongarch64 -M virt,dumpdtb=...):
 *
 *   RAM bank 0: 0x00000000 .. 0x10000000  (256MB low memory)
 *   RAM bank 1: 0x90000000 .. (rest of -m, 2.25GB point and up)
 *   extioi:     0x10000000
 *   RTC:        0x100d0100
 *   virtio-mmio platform bus: 0x16000000
 *   flash:      0x1d000000
 *   fw_cfg:     0x1e020000
 *   UART0:      0x1fe001e0  (ns16550a, stdout)
 *   PCIe ECAM:  0x20000000
 *
 * The kernel runs in the DMW1 window (0x9000_0000_0000_0000 tag):
 * a physical address pa is accessed as KERNEL_VA(pa) = 0x9000..|pa.
 */
#ifndef __ASSEMBLER__
#include "types.h"
#include "arch/loongarch.h"   /* PGSIZE for PGMASK */

/* per-thread kernel-stack size, pages. Mirrors the riscv side
 * (KSTACK_PAGE in the generic memlayout.h, shadowed here by this
 * arch file of the same name): deep kernel paths (sys_execve ->
 * execve -> ext4/bio/virtio) carry ~3.5KB of stack locals alone,
 * and the DMW window needs the whole stack physically contiguous
 * (thread_arch.c kstack_alloc_contig) */
#define KSTACK_PAGES 64
#endif

#define KERNEL_LINK_VA   0x9000000001000000ULL /* DMW1 window, phys 0x1000000 */
#define KERNEL_LOAD_PA   0x1000000ULL          /* 16MB, RAM bank 0 */

#define RAM0_BASE        0x00000000ULL
#define RAM0_SIZE        (256 * 1024 * 1024)
#define RAM1_BASE        0x90000000ULL
#define RAM1_SIZE        (768 * 1024 * 1024)   /* -m 1G; QEMU splits banks */

#define UART0_PA         0x1fe001e0ULL
#define UART0_IRQ        2                     /* extioi line, b10-2 */

/* page geometry (PGSIZE/PGROUNDUP/PGROUNDDOWN) and PHYSTOP live in
 * arch/loongarch.h -- the arch-neutral surface */
#define PGMASK           (PGSIZE - 1)

#define KERNEL_VA(pa)    (KERNEL_DMW1_VA | (uint64)(pa))
#define PA(va)           ((uint64)(va) & 0x0000ffffffffffffULL)
