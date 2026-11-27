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

/* b25 stop-the-world state: set while the ASID renumberer holds
 * every other cpu parked inside tlb_ipi_intr (see
 * mm_tlb_stop_world) */
static volatile int tlb_world_stopped;
static volatile int tlb_parked[NCPU];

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
  if(tlb_world_stopped) {
    /* b25 stop-the-world: park in the handler until the reclaimer
     * (the ASID renumber, mm_reclaim_asids) releases us; the
     * reclaimer is then the only running cpu in the system and
     * may renumber mms while nothing can read mm->asid */
    tlb_parked[cid] = 1;
    __sync_synchronize();
    while((volatile int)tlb_world_stopped)
      ;
    tlb_parked[cid] = 0;
    __sync_synchronize();
  }
  tlb_done[cid] = tlb_req[cid];
  __sync_synchronize();
}

/* b25 stop-the-world for the ASID pool reclaim: park every other
 * online cpu inside the IPI handler, each with its TLB fully
 * flushed, and keep it parked until mm_tlb_resume_world. While
 * the world is stopped, the caller (with its own interrupts off)
 * is the ONLY running cpu: the proc table and every live mm are
 * frozen and can be inspected and renumbered with no locks.
 *
 * Returns 0 with every other online cpu parked, or -1 if one
 * would not park inside the bounded wait (a cpu sitting in kernel
 * mode with interrupts disabled for that long) -- the caller must
 * then treat the reclaim as failed; the flag is already cleared
 * and whoever parked has resumed.
 *
 * Same deadlock shape as mm_tlb_shootdown: a parked cpu cannot be
 * waiting for anything the caller wants, because the caller (the
 * renumber) takes no locks while the world is stopped. */
int
mm_tlb_stop_world(void)
{
  int me;
  int failed = 0;

  push_off();
  me = cpuid();
  arch_tlb_flush_all();         /* our TLB joins the emptied world */
  tlb_world_stopped = 1;
  __sync_synchronize();

  for(int c = 0; c < NCPU; c++) {
    uint64 spin;

    if(c == me || !cpus[c].online)
      continue;

    /* the req/done counters keep accounting consistent with the
     * normal shootdown path; the ack arrives after the park
     * releases, so wait on tlb_parked here instead */
    __sync_add_and_fetch((uint64 *)&tlb_req[c], 1);
    arch_ipi_cpu(c);

    for(spin = 0; !(volatile int)tlb_parked[c]; spin++) {
      if(spin >= 100000000ULL) {
        failed = 1;
        break;
      }
    }
  }

  if(failed) {
    /* release whoever did park; the straggler (if it ever takes
     * the IPI) finds the flag clear and just acks */
    tlb_world_stopped = 0;
    __sync_synchronize();
    pop_off();
    return -1;
  }
  return 0;     /* pop_off happens in mm_tlb_resume_world */
}

void
mm_tlb_resume_world(void)
{
  tlb_world_stopped = 0;
  __sync_synchronize();
  pop_off();
}
