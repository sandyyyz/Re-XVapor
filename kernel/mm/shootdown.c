/* inter-cpu TLB shootdown (b24)
 *
 * Before this: an unmap/mprotect bumped the mm's tlb_gen, and each
 * cpu flushed lazily at its NEXT usertrapret -- a thread of a
 * CLONE_VM/forked process running in USER mode on the other cpu
 * kept using its stale TLB entries (writes to freed pages, reads
 * through PROT_NONE) until it happened to trap, which can be
 * forever in a tight loop.
 *
 * Now mm_tlb_dirty() also SHOOTS: it raises the shootdown IPI on
 * every other online cpu and waits for the flush ack. The remote
 * handler does a FULL local flush (arch_tlb_flush_all) and acks;
 * the PTE changes happened-before the request counter, so the ack
 * guarantees the shooter's changes are no longer cached anywhere
 * when the unmap syscall returns.
 *
 * Why IPI every other cpu unconditionally (no per-cpu "runs this
 * mm?" tracking): reading that tracking races the target setting
 * it at usertrapret, and a missed read is a missed shootdown --
 * exactly the bug being fixed. A spurious full flush on an
 * unrelated cpu costs only translations. With NCPU cpus this is
 * at most NCPU-1 IPIs per unmap/mprotect batch.
 *
 * The ack wait is bounded: a target sitting in kernel mode with
 * interrupts disabled (holding some spinlock this shooter wants)
 * cannot ack -- the shooters would deadlock if they waited
 * forever, so after a bounded spin the shooter warns (once) and
 * proceeds; the lazy tlb_gen check at the target's next
 * usertrapret is the backstop. Likewise two cpus shooting at each
 * other while both hold their own locks resolve via the timeout.
 */

#include "types.h"
#include "param.h"
#include "defs.h"
#include "proc.h"
#include "arch.h"
#include "debug.h"

/* per-cpu shootdown accounting: tlb_req counts requests made BY
 * others onto this cpu, tlb_done echoes the request count this cpu
 * has flushed for. Both only move forward. */
static volatile uint64 tlb_req[NCPU];
static volatile uint64 tlb_done[NCPU];

/* called from mm_tlb_dirty(): the caller's PTE changes (unmap /
 * rewritten permissions) precede this in program order. */
void
mm_tlb_shootdown(void)
{
  int me;
  int warned = 0;

  /* cpuid() needs interrupts off (the spinlock the caller usually
   * holds already did push_off; nest for the lock-free callers) */
  push_off();
  me = cpuid();

  for(int c = 0; c < NCPU; c++) {
    uint64 want;
    uint64 spin;

    if(c == me || !cpus[c].online)
      continue;

    /* the full barrier makes the caller's PTE stores visible
     * before the request count */
    want = __sync_add_and_fetch((uint64 *)&tlb_req[c], 1);
    arch_ipi_cpu(c);

    for(spin = 0; (volatile uint64)tlb_done[c] < want; spin++) {
      if(spin >= 10000000ULL) {
        /* once per call: a spamming Warn on a wedged target makes
         * the serial console the bottleneck */
        if(!warned) {
          Warn("tlb shootdown: cpu%d ack timeout (stale entries "
               "flush lazily at its next trap)", c);
          warned = 1;
        }
        break;
      }
    }
  }

  pop_off();
}

/* the remote side: the arch dispatch cleared the interrupt source
 * (riscv SSIP / loongarch CORE_STATUS) before calling here */
void
tlb_ipi_intr(void)
{
  int cid = cpuid();

  arch_tlb_flush_all();       /* the actual shootdown */
  __sync_synchronize();       /* flush lands before the ack */
  tlb_done[cid] = tlb_req[cid];
  __sync_synchronize();
}
