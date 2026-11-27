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

/* extra RAM banks: the generic allocator (mm/kalloc.c) frees
 * [end, PHYSTOP) plus every bank the arch reports here. QEMU's
 * loongarch virt splits RAM into 256M@0 + a high bank at physical
 * 0x90000000 (hw/loongarch/virt.c VIRT_HIGHMEM_BASE), so the port
 * reports that second bank; riscv RAM is one contiguous region and
 * reports none. On call i the arch fills *start and *end (kernel-
 * dereferenceable VAs in the same space as `end`/PHYSTOP) and
 * returns 1; it returns 0 when i is past the last bank. kfree
 * accepts pages from these ranges too. */
int arch_ram_bank(int i, uint64 *start, uint64 *end);

/* flush stale user TLB entries for the CURRENT address space after
 * the generic layer rewrote PTEs in place (mprotect's setperm):
 * riscv's satp reload on the user return already hides stale
 * entries, loongarch must drop them before the next ertn (an
 * unmap/perm-drop that leaves a stale entry answersable is a
 * security hole AND a memory corruptor -- user writes land on
 * freed pages). Unmaps themselves drop per-VA entries inside the
 * arch uvmunmap. */
void arch_tlb_flush_all(void);

/* inter-cpu TLB shootdown (b24): raise the shootdown IPI on one
 * other cpu. Generic layer serializes with the req/done counters in
 * kernel/mm/shootdown.c and waits for the flush ack. */
void arch_ipi_cpu(int cpu);

/* generic shootdown IPI body (local flush + ack): each arch's
 * interrupt dispatch clears the hardware source FIRST, then calls
 * this -- a shootdown arriving between the clear and the ack is
 * re-raised by the sender's IPI, and this cpu's flush/ack covers
 * every request already counted. */
void tlb_ipi_intr(void);

/* flush other cpus' cached translations for the mm being dirtied:
 * called from mm_tlb_dirty() (PTE unmap/rewrite paths) */
void mm_tlb_shootdown(void);

/* stop-the-world for the ASID pool reclaim (b25): park every other
 * online cpu inside the shootdown IPI handler, each with its TLB
 * flushed, so the caller (ASID renumber) is the only runner.
 * mm_tlb_stop_world returns -1 (world resumed, nothing changed)
 * if a cpu would not park within the bounded wait; on 0 the
 * caller MUST call mm_tlb_resume_world when done. */
int mm_tlb_stop_world(void);
void mm_tlb_resume_world(void);

/* re-arm the next timer tick (tick rate comes from timer.h). SBI
 * set-timer on riscv; the loongarch constant timer is periodic, so
 * it is a no-op there. */
void arch_timer_setnext(void);

/* find and initialize the block device's virtio transport. Returns
 * 1 if a legacy virtio disk transport is ready to drive, 0 if no
 * disk (the driver then fails fast and the kernel boots without a
 * root fs). riscv probes the virtio-mmio transports at VIRTIO0 +
 * unit*0x1000 (unassigned reads return 0); loongarch scans PCI for
 * transitional virtio-blk devices and assigns their BARs (there is
 * no firmware to do it), unit-th match wins. `unit` is 0-based;
 * unit 0 is the root disk, unit 1+ the mount(2) batch's extra
 * disks. A successful call also makes the unit the CURRENT register
 * window (see vt_select). The register map the driver then uses is
 * the vt_* contract below. */
int arch_virtio_init(int unit);

/* make `unit` the transport the vt_* register functions below (and
 * vt_queue_size/vt_isr_ack) operate on. The unit must have been
 * arch_virtio_init'ed before. The window is a per-arch global:
 * with several disks in flight, the driver must select the unit
 * (under the unit's own lock) before touching its registers --
 * virtio_disk.c does this around every queue manipulation. */
void vt_select(int unit);

/* translate a kernel virtual address to the physical/DMA address
 * devices see. riscv kernel VAs are physical (the RAM base equals
 * the link base); loongarch strips the DMW1 tag. DMA descriptors
 * and the legacy QUEUE_PFN carry PHYSICAL addresses -- writing
 * kernel VAs only "works" on riscv because the two happen to be
 * identical there. */
uint64 arch_kva_to_pa(void *kva);

/* the virtio transport register surface (register numbers in
 * virtio.h): the disk driver speaks LEGACY virtqueue semantics
 * through these. Widths are the transport's own (e.g. QUEUE_NUM is
 * 16-bit on pci, 32-bit on mmio) -- the impl maps each register to
 * its address and natural width. */
uint32 vt_r8(int reg);
uint32 vt_r16(int reg);
uint32 vt_r32(int reg);
void vt_w8(int reg, uint32 v);
void vt_w16(int reg, uint32 v);
void vt_w32(int reg, uint32 v);

/* select queue 0 and settle its size: the driver asks for `want`
 * descriptors; the transport returns the size the device will
 * actually use (mmio legacy takes the ask capped by the device max;
 * pci legacy is fixed -- the returned size is the device's own), or
 * 0 if the device has no queue 0. The caller must lay out the
 * virtqueue for the RETURNED size (virtio.h legacy layout). */
uint32 vt_queue_size(uint32 want);

/* ELF e_machine this arch's exec accepts (elf.h struct elfhdr
 * .machine): exec must reject other-arch binaries with ENOEXEC --
 * the sdcard image shares its directory skeleton across arches, and
 * without the check the kernel happily loaded a riscv busybox on
 * loongarch and executed its bytes as loongarch instructions
 * (first trap: ecode 13, break, from a riscv opcode) */
#if defined(ARCH_RISCV)
#define ARCH_ELF_MACHINE 243 /* EM_RISCV */
#else
#define ARCH_ELF_MACHINE 258 /* EM_LOONGARCH */
#endif

/* clone(2)'s raw syscall argument order (after flags and newsp):
 * Linux's riscv ABI puts tls in the 4th arg and child_tid in the
 * 5th (CONFIG_CLONE_BACKWARDS_3); loongarch uses the generic order
 * (child_tid 4th, tls 5th). sys_clone parses per this flag. */
#if defined(ARCH_RISCV)
#define ARCH_CLONE_A3_IS_TLS 1
#else
#define ARCH_CLONE_A3_IS_TLS 0
#endif

/* acknowledge a transport interrupt: mmio reads INTERRUPT_STATUS
 * then writes INTERRUPT_ACK; pci legacy has a single read-to-clear
 * ISR register whose read both returns and acks. Reading it is
 * what lowers the IRQ line (level-triggered end to end). */
void vt_isr_ack(void);
#endif

#endif
