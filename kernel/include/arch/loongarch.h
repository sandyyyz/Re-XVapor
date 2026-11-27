/* LoongArch CSR accessors and register numbers.
 *
 * Numbering follows the LoongArch ELF psABI / Linux
 * arch/loongarch/include/asm/loongarch.h (the spec's chapter-7 CSR
 * space). Only what the kernel touches is listed.
 */
#ifndef __ARCH_LOONGARCH_H
#define __ARCH_LOONGARCH_H

#ifndef __ASSEMBLER__
#include "types.h"

static inline uint64
csr_read(uint64 reg)
{
  uint64 v;
  __asm__ volatile("csrrd %0, %1" : "=r"(v) : "i"(reg));
  return v;
}

static inline void
csr_write(uint64 reg, uint64 v)
{
  __asm__ volatile("csrwr %0, %1" : : "r"(v), "i"(reg) : "memory");
}

#endif

#define LOONGARCH_CSR_CRMD        0x0   /* current mode info */
#define LOONGARCH_CSR_PRMD        0x1   /* previous mode info */
#define LOONGARCH_CSR_EUEN        0x2   /* extended unit enable */
#define LOONGARCH_CSR_ECFG        0x4   /* exception config (int enables) */
#define LOONGARCH_CSR_ESTAT       0x5   /* exception status */
#define LOONGARCH_CSR_ERA         0x6   /* exception return address */
#define LOONGARCH_CSR_BADV        0x7   /* bad vaddr */
#define LOONGARCH_CSR_EENTRY      0xc   /* exception entry */

#define LOONGARCH_CSR_TLBIDX     0x10  /* tlb index */
#define LOONGARCH_CSR_TLBEHI     0x11  /* tlb entry hi */
#define LOONGARCH_CSR_TLBELO0    0x12  /* tlb entry lo0 */
#define LOONGARCH_CSR_TLBELO1    0x13  /* tlb entry lo1 */
#define LOONGARCH_CSR_ASID       0x18  /* address space id */
#define LOONGARCH_CSR_STLBPS     0x1e  /* stlb page size */

#define LOONGARCH_CSR_PGD        0x1b  /* current pgd base */

#define LOONGARCH_CSR_PGDL       0x19  /* low half pgd base */
#define LOONGARCH_CSR_PGDH       0x1a  /* high half pgd base */
#define LOONGARCH_CSR_PGD        0x1b  /* current pgd base */

#define LOONGARCH_CSR_CPUID      0x20  /* core id */
#define LOONGARCH_CSR_SAVE0      0x30  /* scratch regs */
#define LOONGARCH_CSR_SAVE1      0x31
#define LOONGARCH_CSR_SAVE2      0x32
#define LOONGARCH_CSR_SAVE3      0x33

#define LOONGARCH_CSR_TCFG       0x41  /* timer config */
#define LOONGARCH_CSR_TVAL       0x42  /* timer value */
#define LOONGARCH_CSR_CNTC       0x43  /* timer count control */
#define LOONGARCH_CSR_TICLR      0x44  /* timer clear */

#define LOONGARCH_CSR_LLBCTL     0x60  /* llbit control */

/* TLB refill exception CSRs (their own address range; the refill
 * path in vectors.S/proc.c uses these, NOT TLBEHI/ELO above) */
#define LOONGARCH_CSR_TLBRENTRY  0x88  /* tlb refill entry */
#define LOONGARCH_CSR_TLBRBADV   0x89  /* tlb refill badv */
#define LOONGARCH_CSR_TLBRERA    0x8a  /* tlb refill era */
#define LOONGARCH_CSR_TLBRSAVE   0x8b  /* tlb refill save */
#define LOONGARCH_CSR_TLBRELO0   0x8c  /* tlb refill entrylo0 */
#define LOONGARCH_CSR_TLBRELO1   0x8d  /* tlb refill entrylo1 */
#define LOONGARCH_CSR_TLBREHI    0x8e  /* tlb refill entryhi */
#define LOONGARCH_CSR_TLBRPRMD   0x8f  /* tlb refill prmd */

#define LOONGARCH_CSR_DMWIN0     0x180 /* direct map windows */
#define LOONGARCH_CSR_DMWIN1     0x181
#define LOONGARCH_CSR_DMWIN2     0x182
#define LOONGARCH_CSR_DMWIN3     0x183

/* CRMD bits */
#define CRMD_PLV_SHIFT  0
#define CRMD_IE         (1u << 2)
#define CRMD_DA         (1u << 3)
#define CRMD_PG         (1u << 4)
#define CRMD_DATF_SHIFT 5
#define CRMD_DATM_SHIFT 7
/* QEMU 8.2 does NOT implement DA=0/PG=0 as a DMW-only mode: with
 * PG=0, cpu_mmu_index() returns MMU_IDX_DA (4) and the DMW PLV check
 * computes plv=0, so no window ever matches (ADEM follows). DMW
 * windows translate only when PG=1; DA=1 is plain identity. */
#define CRMD_PG_ON (1u << 4)

/* EUEN bits */
#define EUEN_FPE (1u << 0) /* FPU enable */
#define EUEN_SXE (1u << 1) /* LSX enable */

/* ESTAT: interrupt pending bits [12:0] (IS field). The constant
 * timer is bit 11 and the IPI is bit 12 (cpu gpio 11/12 in QEMU);
 * bits 2-9 are the extioi pins 0-7 (QEMU wires each extioi
 * parent_irq to cpu gpio pin+2, which sets ESTAT bit pin+2
 * directly). */
#define ESTAT_IS_TIMER (1u << 11) /* TI: constant timer */
#define ESTAT_IS_IPI   (1u << 12) /* IPI */
#define ESTAT_IS_EXT   (1u << 2)  /* HWI0: extioi pin 0 */

/* ECFG: local interrupt enable bits, mirroring the ESTAT IS bits */
#define ECFG_LIE_TIMER (1u << 11)
#define ECFG_LIE_IPI   (1u << 12)
#define ECFG_LIE_HWI0  (1u << 2)  /* extioi pin 0 (all routed lines) */

/* TCFG: enable + periodic + initval */
#define TCFG_EN     (1u << 0)
#define TCFG_PERIOD (1u << 1)

/* DMW window value: vaddr[63:48] == window tag, paddr == vaddr[47:0];
 * MAT (bits 5:4) = 1 (coherent cached), PLV bits 0..3 enable per level.
 * PLV0 only: the kernel window must not translate PLV3 -- user
 * isolation relies on it (unmapped user access to 0x9000... raises
 * ADEM via the vaddr[63:48] check in QEMU's get_physical_address) */
#define DMW_PLV0 (1u << 0)
#define DMW_PLV3 (1u << 3)
#define DMW_CACHED (1u << 4) /* MAT=01b */

#define KERNEL_DMW1_VA  0x9000000000000000ULL
#define DMW1_KERNEL     (KERNEL_DMW1_VA | DMW_CACHED | DMW_PLV0)

/* ---- page geometry / PTE format: the arch-neutral surface that
 * include/arch.h promises (same names as arch/riscv.h). The port
 * mirrors sv39's table geometry: 3-level 9/9/9 tables, 4K pages,
 * PA in the high bits of the PTE (the 0x9 tag riding along
 * PA2PTE/PTE2PA round-trips is masked by TLBELO). MAXVA = 39-bit
 * VA space (9+9+9+12). The flag BIT POSITIONS are this port's own
 * software format (only vm.c/proc.c consume PTEs): V/W/U at 0/1/2. */
#define PGSIZE 4096
#define PGSHIFT 12
#define PGROUNDUP(sz)   (((sz)+PGSIZE-1) & ~(PGSIZE-1))
#define PGROUNDDOWN(a)  (((a)) & ~(PGSIZE-1))

#define PTE_V (1L << 0) /* valid */
#define PTE_W (1L << 1)
#define PTE_U (1L << 2)
#define PTE_R (1L << 3) /* read is implied by V; reserved */
#define PTE_X (1L << 4)
#define PTE_A (1L << 6)
#define PTE_D (1L << 7)
#define PA2PTE(pa) ((((uint64)pa) >> 12) << 10)
#define PTE2PA(pte) (((pte) >> 10) << 12)
#define PTE_FLAGS(pte) ((pte) & 0x3FF)

#define PXMASK          0x1FF
#define PXSHIFT(level)  (PGSHIFT+(9*(level)))
#define PX(level, va)   ((((uint64)(va)) >> PXSHIFT(level)) & PXMASK)

#define MAXVA (1L << (9 + 9 + 9 + 12 - 1))

/* physical memory the kernel uses: RAM bank0 end (QEMU virt 1G
 * splits 256M@0 + 768M@0x90000000; the port runs in bank0 behind
 * the image). Formerly in arch/loongarch/memlayout.h.
 *
 * Expressed as a DMW1-tagged KERNEL VA (b10-6): the generic
 * mm/kalloc.c frees [end, PHYSTOP), and `end` (the linker symbol)
 * is DMW-tagged on this arch -- both bounds must be in the same
 * space for the freerange comparison to mean anything. Every
 * kalloc() page keeps the tag through PA2PTE/PTE2PA round-trips
 * (the TLB walker masks it off for TLBELO). */
#define PHYSTOP (0x9000000000000000ULL | 0x10000000ULL)

/* RAM bank 1: QEMU 8.2 loongarch virt with -m 1G puts 768M at
 * physical 0x90000000 (VIRT_HIGHMEM_BASE; hw/loongarch/virt.c
 * splits ram_size into 256M@0 + highram). DMW1-tagged kernel VAs
 * like everything the allocator hands out. The constants assume
 * -m 1G (QEMU refuses to boot the machine below that), which is
 * what every run script passes. */
#define HIGHMEM_BASE (0x9000000000000000ULL | 0x90000000ULL)
#define HIGHMEM_TOP  (HIGHMEM_BASE + 0x30000000ULL)

/* the virtio-mmio transport base (kernel-dereferenceable form: the
 * QEMU virt platform bus at phys 0x16000000, tagged through the
 * DMW1 window). The extioi IRQ plumbing for it is b10-7. */
#define VIRTIO0 (0x9000000000000000ULL | 0x16000000ULL)

/* ---- the QEMU 8.2 'virt' interrupt tree (hw/loongarch/virt.c):
 * device -> pch_pic (MMIO 0x10000000, 32 lines) -> extioi (IOCSR,
 * 256 lines) -> cpu ESTAT IS bit 2 (all lines: extioi's default
 * ipmap routes every group to pin 0). pch_pic line n reaches extioi
 * line htmsi_vector[n] (we program the identity, so pch_pic n ==
 * extioi n); the uart is pch_pic 2, the PCIe host's INTx lines are
 * pch_pic 16-19 (GSI 80-83). (GSI numbering: pch_pic line n ==
 * GSI 64+n.)
 *
 * pch_pic MMIO (DMW1-tagged): the low-register page 0x10000000
 * REJECTS sub-4-byte reads (b10-6b); the HTMSI vector table at
 * +0x200 is byte-accessible. */
#define PCH_PIC_BASE (0x9000000000000000ULL | 0x10000000ULL)
#define PCH_PIC_INT_MASK (PCH_PIC_BASE + 0x20)  /* 4-byte: 1 = masked;
                                                 * RESETS TO ALL MASKED */
#define PCH_PIC_HTMSI_VEC (PCH_PIC_BASE + 0x200) /* byte per line */

/* extioi registers live in per-cpu IOCSR space (region base
 * 0x1400). All accesses are 4-byte iocsrrd/iocsrwr. */
#define EXTIOI_IOCSR_BASE   0x1400
#define EXTIOI_ENABLE(i)    (EXTIOI_IOCSR_BASE + 0x200 + (i) * 4) /* 256 bits */
#define EXTIOI_COREISR(i)   (EXTIOI_IOCSR_BASE + 0x400 + (i) * 4) /* per-cpu status: write-1-clear */
/* coremap: one BYTE per line (4 lines per 4-byte register), the
 * byte is a cpu bitmap -- QEMU targets ctz(byte) (b22 routing) */
#define EXTIOI_COREMAP(i)   (EXTIOI_IOCSR_BASE + 0x800 + (i) * 4)

/* extioi lines we route (== pch_pic lines; plicinit enables them) */
#define IRQ_UART    2  /* ns16550 (GSI 66) */
#define IRQ_PCIE0  16  /* gpex INTx A..D (GSI 80-83): any virtio-pci
                       * device's INTx lands here after the standard
                       * slot swizzle -- all four dispatch to the disk
                       * driver (a spurious call re-checks the used
                       * ring and is harmless) */

/* the IPI device (one per cpu, in per-cpu IOCSR space at 0x1000 --
 * QEMU 8.2 hw/intc/loongarch_ipi.c): its output irq feeds ESTAT IS
 * bit 12. CORE_STATUS/CORE_SET/CORE_CLEAR gate one 32-bit vector
 * set; IOCSR_IPI_SEND (a0 = cpuid<<16 | vector) raises the vector's
 * bit on the TARGET cpu's CORE_STATUS. The raised line delivers
 * while ECFG bit 12 is on; the handler drops it via CORE_CLEAR. */
#define LOONGARCH_IPI_BASE   0x1000
#define IPI_CORE_STATUS (LOONGARCH_IPI_BASE + 0x0)
#define IPI_CORE_EN     (LOONGARCH_IPI_BASE + 0x4)
#define IPI_CORE_SET    (LOONGARCH_IPI_BASE + 0x8)
#define IPI_CORE_CLEAR  (LOONGARCH_IPI_BASE + 0xc)
#define IOCSR_IPI_SEND  (LOONGARCH_IPI_BASE + 0x40)
#define TLB_IPI_VECTOR  0   /* the one vector we use: TLB shootdown */

#ifndef __ASSEMBLER__
/* arch.h API additions that need the CSR numbers above */

/* IOCSR space access (the extioi lives there). 4-byte forms only:
 * QEMU's extioi region demands 4-byte accesses (impl.min 4). */
static inline uint32
iocsr_read32(uint64 addr)
{
  uint32 v;
  __asm__ volatile("iocsrrd.w %0, %1" : "=r"(v) : "r"(addr));
  return v;
}

static inline void
iocsr_write32(uint64 addr, uint32 v)
{
  __asm__ volatile("iocsrwr.w %0, %1" :: "r"(v), "r"(addr));
}

/* CRMD.IE is bit 2. Note interrupt DELIVERY also needs
 * ESTAT.IS & ECFG.LIE (trap_init arms the timer line). */
static inline void
intr_on(void)
{
  csr_write(LOONGARCH_CSR_CRMD, csr_read(LOONGARCH_CSR_CRMD) | (1u << 2));
}

static inline void
intr_off(void)
{
  csr_write(LOONGARCH_CSR_CRMD, csr_read(LOONGARCH_CSR_CRMD) & ~(uint64)(1u << 2));
}

static inline int
intr_get(void)
{
  return (int)((csr_read(LOONGARCH_CSR_CRMD) >> 2) & 1);
}

/* this CPU's id (CSR CPUID, 0x20) */
static inline int
arch_cpu_id(void)
{
  return (int)csr_read(LOONGARCH_CSR_CPUID);
}

/* the constant timer counter (rdtime.d reads it into rd and the
 * hart id into rj -- discard via $zero). 100MHz per CPUCFG[4]
 * (trap_init); MUST stay in sync with timer.h math. */
#define ARCH_CLOCK_FREQ 100000000L
static inline uint64
arch_clock(void)
{
  uint64 v;
  __asm__ volatile("rdtime.d %0, $zero" : "=r"(v));
  return v;
}

/* ---- the arch trapframe: eentry/userret (vectors.S) save/restore
 * through it. The anonymous overlay gives the generic code the
 * field names it uses (epc/sp/ra/tp/a0-a7) over the port's raw
 * gpr[] slots; epc aliases era so port code keeps its name.
 * SLOT OFFSETS ARE FROZEN: vectors.S hardcodes gpr[3]@24,
 * era@256, prmd@264, estat@272. */
struct trapframe {
  union {
    uint64 gpr[32];
    struct {
      uint64 zero;  /* r0  */
      uint64 ra;    /* r1  */
      uint64 tp;    /* r2  */
      uint64 sp;    /* r3  */
      uint64 a0;    /* r4  */
      uint64 a1;    /* r5  */
      uint64 a2;    /* r6  */
      uint64 a3;    /* r7  */
      uint64 a4;    /* r8  */
      uint64 a5;    /* r9  */
      uint64 a6;    /* r10 */
      uint64 a7;    /* r11 */
      uint64 t0;    /* r12 */
      uint64 t1;    /* r13 */
      uint64 t2;    /* r14 */
      uint64 t3;    /* r15 */
      uint64 t4;    /* r16 */
      uint64 t5;    /* r17 */
      uint64 t6;    /* r18 */
      uint64 t7;    /* r19 */
      uint64 t8;    /* r20 */
      uint64 r21;   /* r21 reserved */
      uint64 fp;    /* r22 */
      uint64 s0;    /* r23 */
      uint64 s1;    /* r24 */
      uint64 s2;    /* r25 */
      uint64 s3;    /* r26 */
      uint64 s4;    /* r27 */
      uint64 s5;    /* r28 */
      uint64 s6;    /* r29 */
      uint64 s7;    /* r30 */
      uint64 s8;    /* r31 */
    };
  };
  union { uint64 epc; uint64 era; };  /* exception return address */
  uint64 prmd;
  uint64 estat;
};

/* the arch swtch context (swtch.S): generic code touches ra/sp */
/* offsets frozen for swtch.S: ra 0, sp 8, fp 16, s[9] 24..88,
 * f[0] 96, fcsr 352. FP state is eagerly saved/restored by swtch
 * (like riscv): EUEN.FPE is always on, the kernel never emits FP
 * instructions, so the FP registers always hold the interrupted
 * USER thread's state -- without this, two user threads
 * timesharing a hart clobber each other's FP state. fpu_save()
 * (swtch.S) captures the live registers for fork/clone children. */
struct context {
  uint64 ra;
  uint64 sp;
  uint64 fp;
  uint64 s[9];
  uint64 f[32];
  uint64 fcsr;
};

/* the signal trampoline's user VA (the sigret blob lands here with
 * the signals batch; placeholder below the top of the VA space) */
#define SIGRETURN ((MAXVA) - 2 * PGSIZE)
#endif /* !__ASSEMBLER__ */
#endif /* __ARCH_LOONGARCH_H */
