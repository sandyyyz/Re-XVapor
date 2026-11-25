/* LoongArch exception/timer setup (b10-2/b10-3). The trap dispatch
 * itself (loongarch_trap) lives in proc.c with the process layer.
 */
#include "types.h"
#include "arch/loongarch.h"

void uart_puts(const char *);
/* DBG */

extern char eentry_vec[], tlbrefill_vec[];

/* the `cpucfg rd, rj` instruction reads cpucfg[rj]: runtime-indexed,
 * unlike csrrd whose CSR number is an instruction immediate */
static inline uint64
read_cpucfg(int idx)
{
  uint64 v;
  __asm__ volatile("cpucfg %0, %1" : "=r"(v) : "r"((uint64)idx));
  return v;
}

/* EENTRY/TLBRENTRY vectors, STLB geometry, timer at 10Hz, then the
 * mode switch: DA=0 PG=1 with PLV0-only DMW1 (QEMU 8.2: DMW
 * translates only with PG=1 -- see entry.S). Everything the kernel
 * touches lives in the DMW1 window; user pages go through the TLB
 * (software refill in vectors.S + tlb_fill in proc.c). */
#define TICKS_PER_SECOND 10

void
trap_init(void)
{
  csr_write(LOONGARCH_CSR_EENTRY, (uint64)eentry_vec);
  csr_write(LOONGARCH_CSR_TLBRENTRY, (uint64)tlbrefill_vec);

  /* STLB entries take their page size from STLBPS (shared); the
   * refill handler sets TLBREHI.PS=12 (4K) and tlbfill routes to the
   * STLB only when TLBREHI.PS == STLBPS (QEMU helper_tlbfill) */
  csr_write(LOONGARCH_CSR_STLBPS, 12);

  /* timer: CPUCFG[4] = constant-counter frequency (QEMU: 100 MHz).
   * QEMU 8.2 constant_timer computes the period from raw TCFG bits
   * [47:2] -- i.e. 4x the InitVal field value -- so divide by 4 to
   * get the intended rate (see docs/FIXES.md b10-4). */
  uint64 freq = read_cpucfg(4);
  uint64 init = freq / (TICKS_PER_SECOND * 4);
  csr_write(LOONGARCH_CSR_TCFG, TCFG_EN | (init << 2) | TCFG_PERIOD);
  csr_write(LOONGARCH_CSR_ECFG, ECFG_LIE_TIMER);

  /* DA=0, PG=1, PLV=0, IE=1, DATF/DATM=coherent */
  csr_write(LOONGARCH_CSR_CRMD, 0xb4);
}
