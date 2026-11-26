/* arch.h: the architecture router for the generic kernel layer.
 *
 * The build defines exactly one of ARCH_RISCV / ARCH_LOONGARCH
 * (top-level Makefile, CFLAGS_ARCH); this header pulls in the
 * matching arch header, which provides the arch-neutral surface:
 *
 *   - page geometry + PTE format macros (PGSIZE, PTE_*, PX, MAXVA)
 *   - CSR/register accessors (r_/w_ on riscv, csr_read/csr_write
 *     on loongarch)
 *   - intr_on/intr_off/intr_get, arch_cpu_id(), arch_clock() and
 *     ARCH_CLOCK_FREQ (the raw tick counter + its rate)
 *   - PHYSTOP: the physical memory bound the generic allocator
 *     (mm/kalloc.c) manages up to
 *
 * plus the arch-operations API below (implemented per arch):
 * firmware calls (shutdown/reboot) and SMP bringup. The generic
 * tree must never include arch/<name>.h or sbi.h directly.
 *
 * LINK-TIME DEVICE CONTRACT: the generic boot (init/main.c) and
 * drivers call these by name and each arch links its own
 * implementations (riscv: arch/riscv/{console.c,plic.c,trap.c};
 * loongarch: arch/loongarch grows them as the devices land):
 *   consoleinit/consoleread/consolewrite/consoleintr  - console
 *   trapinit/trapinithart        - trap vectors (per hart)
 *   plicinit/plicinithart        - interrupt controller
 * and the virtio-mmio transport base VIRTIO0 (kernel-
 * dereferenceable) comes from the arch header, so the generic
 * fs/virtio_disk.c driver needs no per-arch edit. The syscall ABI
 * is arch-neutral by construction: scripts/sysgen.sh generates the
 * numbers from ONE syscall.tbl shared by kernel and userland.
 */
#ifndef __ARCH_H
#define __ARCH_H

#if defined(ARCH_RISCV)
#include "arch/riscv.h"
#elif defined(ARCH_LOONGARCH)
#include "arch/loongarch.h"
#else
#error "no ARCH_* defined: add -DARCH_<name> to CFLAGS_ARCH in the top Makefile"
#endif

#ifndef __ASSEMBLER__
/* power the machine off (does not return); code is a hint carried
 * to the firmware (SBI shutdown value on riscv) */
void arch_shutdown(int code);

/* cold reboot (does not return on real firmware) */
void arch_reboot(void);

/* ---- SMP bringup (HSM on riscv/SBI; values follow the SBI HSM
 * states: STARTED=0, STOPPED=1, ...) ---- */
#define ARCH_HART_STARTED 0
#define ARCH_HART_STOPPED 1
#define ARCH_HART_UNKNOWN (-1)

int arch_hart_status(uint64 hart);
int arch_hart_start(uint64 hart, uint64 entry);

/* re-arm the next timer tick (tick rate comes from timer.h). SBI
 * set-timer on riscv; the loongarch constant timer is periodic, so
 * it is a no-op there. */
void arch_timer_setnext(void);

/* whether to probe the virtio-mmio transport at VIRTIO0 for a
 * disk. QEMU 8.2's loongarch virt REJECTS reads into an empty
 * platform-bus slot (they raise ADEM, BADV=0 -- see
 * docs/FIXES.md b10-6b), so the arch must only say yes once it
 * knows a device is attached; riscv's unassigned reads return 0
 * and the probe fails harmlessly. */
int arch_virtio_disk_expected(void);

/* translate a kernel virtual address to the physical/DMA address
 * devices see. riscv kernel VAs are physical (the RAM base equals
 * the link base); loongarch strips the DMW1 tag. DMA descriptors
 * and the legacy QUEUE_PFN carry PHYSICAL addresses -- writing
 * kernel VAs only "works" on riscv because the two happen to be
 * identical there. */
uint64 arch_kva_to_pa(void *kva);
#endif

#endif
