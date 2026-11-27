# TLB consistency on Re-XVapor (SMP)

How cached translations stay correct across two arches with
different MMU models, shared page tables, and multiple cpus. This
doc synthesizes the design as of b25; the per-batch narratives
(why each layer was added, which test caught it) live in
[docs/FIXES.md](FIXES.md) under b16, b17, b24 and b25.

## The problem

Per-cpu TLBs cache page-table translations. Page tables are shared
(whole-process in an mm; `CLONE_VM` shares them across processes)
and modified concurrently. Three distinct hazards:

1. **Same-cpu staleness**: this cpu rewrote PTEs (unmap, permission
   change) -- entries already cached answer further accesses.
2. **Other-cpu staleness**: another cpu holds cached entries for
   the table we just modified -- and if it is spinning in USER
   mode it does not trap, so it may keep using stale entries
   indefinitely (writes land on freed pages).
3. **ASID collisions**: hardware asids tag entries per address
   space; if two different mms ever share a live asid tag in one
   cpu's TLB, lookups translate ACROSS address spaces.

Plus one identification problem: page-table pages are recycled
through the allocator, so a pagetable POINTER cannot tell a
recycled table from the table another cpu last flushed for.

The design is four layers; each layer closes the gap the one below
it leaves open.

## Layer 1: the per-cpu (mmid, tlb_gen) check -- b16/b17

Every mm carries two counters (see `mm_struct` in
[mm.h](../kernel/include/mm.h)):

- **mmid** -- monotonically unique per mm incarnation, assigned at
  allocproc/exec. NOT the pagetable pointer: fork's child got a
  fresh mm whose pagetable pointer AND copied tlb_gen both matched
  what the other cpu recorded from a DEAD process whose
  page-table pages the allocator recycled (b16, lifecycle_test:
  every fork+exit child executed through the dead mapping).
- **tlb_gen** -- bumped on every PTE modification that can
  invalidate cached translations on OTHER cpus (unmap, permission
  rewrite). Map-inserts do NOT bump it: a VA absent from a table
  was never cached, so nobody can hold a stale entry for it.

Every return to user passes through `usertrapret`, which compares
the cpu's cached `(mmid, tlb_gen)` pair against the current mm:

- **riscv** (`kernel/arch/riscv/trap.c`): the trampoline SKIPS the
  satp write (and its implicit full flush) when the satp value is
  unchanged -- syscalls keep this address space's cached
  translations. On a mismatch: same table -> explicit
  `sfence_vma()`; different satp value -> the trampoline's
  `csrw satp` + `sfence` flushes on the write.
- **loongarch** (`kernel/arch/loongarch/trap.c`): on mismatch,
  `invtlb_all()` **unless** switching to a DIFFERENT mm with a
  real (nonzero) asid -- the hardware never matches the old mm's
  entries against it. Same-mm generation changes and degraded
  (asid 0) mms always flush.

What this layer cannot do: nothing about a thread already running
in user mode -- the check only runs at the next trap. That is the
next two layers' job.

## Layer 2: hardware ASIDs -- b17

Each mm carries a hardware asid (riscv: embedded in satp, 9 bits;
loongarch: CSR ASID, ASIDBITS wide). Switching between mms with
distinct real asids needs no flush at all on loongarch, and on
riscv the skip path above keeps syscall returns cheap.

The no-flush switch **trusts asid uniqueness**: two live mms
sharing an asid tag in one cpu's TLB is a cross-address-space
translation (hazard 3). The allocator therefore never reuses an
id... until the pool is exhausted and Layer 4 reclaims it safely.

ASID 0 is reserved for degraded mms (flush on every switch).

## Layer 3: cross-cpu shootdown IPI -- b24

`mm_tlb_dirty()` (raised by every unmap/setperm path) ends in
`mm_tlb_shootdown()` ([kernel/mm/shootdown.c](../kernel/mm/shootdown.c)):
raise the shootdown IPI on every other ONLINE cpu and spin --
bounded -- until each acked, having run `arch_tlb_flush_all()` in
the handler.

- riscv: SBI sPI (`sbi_send_ipi`, with the legacy 0.4 `send_ipi`
  as fallback; hart_mask is a physical address -- kernel VAs are
  identity-mapped).
- loongarch: the IOCSR IPI device (CORE_SET / IOCSR_IPI_SEND,
  vector 0, ESTAT bit 12, `ECFG_LIE_IPI`).

Design choices worth remembering:

- **Unconditional broadcast** (no per-cpu "runs this mm?"
  tracking): reading that tracking races the target setting it at
  its own usertrapret, and a missed read is a missed shootdown.
  A spurious full flush on an unrelated cpu costs only
  translations.
- **cpus[].online** is set only after a hart finishes early setup
  -- boot-stage secondaries are never poked mid-init.
- **The tick is a universal backstop** (and a mask): every user
  thread traps at least once per 10ms slice (the timer), so the
  Layer 1 check alone covers almost every scenario -- a dead IPI
  path hid under a green matrix for a whole batch (b27: riscv's
  sPI returned SUCCESS and delivered nothing; the legacy 0.1 call
  delivers). Verify the IPI path by reading the Warn counts in
  the regression logs, not just the pass markers.
- **The ack wait is bounded**: a target sitting in kernel mode
  with interrupts disabled (holding a spinlock this shooter wants)
  cannot ack; shooters would deadlock waiting forever. After a
  bounded spin the shooter warns once and proceeds -- the lazy
  tlb_gen check at the target's next trap is the backstop.

## Layer 4: ASID pool reclaim (stop-the-world) -- b25

The allocator was monotonic: past the hardware width every new mm
degraded to asid 0 forever. At exhaustion it now RECLAIMS
(`mm_reclaim_asids` in [kernel/proc/proc.c](../kernel/proc/proc.c)):

1. `mm_tlb_stop_world()` parks every other online cpu INSIDE the
   IPI handler, each with its TLB fully flushed (`tlb_parked[]`,
   `tlb_world_stopped`).
2. The reclaimer -- interrupts off, now the ONLY runner -- walks
   the proc table with **no locks at all** (the world is frozen),
   dedupes mms by pointer (CLONE_VM sharers), renumbers every live
   mm into a fresh unique 1..N range and bumps each one's
   `tlb_gen`. Degraded mms are rescued into the real range.
3. `mm_tlb_resume_world()` releases the parked cpus; the allocator
   restarts at N+1.

The `tlb_gen` bump is the load-bearing part: every user entry
passes usertrapret's check, and a mismatch flushes and rewrites
satp/CSR.ASID -- so a renumbered mm can never run user code on a
satp holding its OLD asid (which another mm now owns). On riscv
the trampoline already sfences on every satp write, making the
same renumber safe by construction.

Failure mode kept honest: if any cpu will not park within the
bounded wait, the reclaim aborts unchanged and the allocation
degrades to asid 0 (the pre-b25 behavior); the next exhaustion
tries again.

## The invariants

1. Asids are unique among live mms (Layer 4's renumber preserves
   it; the allocator hands out a strictly increasing sequence
   between reclaims).
2. No two different tables' entries share a live asid tag in any
   one cpu's TLB -- guaranteed because every satp/CSR.ASID change
   flushes (riscv trampoline, loongarch mismatch path) and every
   renumber forces a reload via the gen bump.
3. Every user entry passes the (mmid, tlb_gen) check -- there is
   no path to PLV3/user mode that skips usertrapret.
4. IPIs go only to `online` cpus.
5. All cross-cpu waits are bounded; the lazy gen check is always
   the backstop.

## File map

| Piece | Where |
|---|---|
| mmid / asid / tlb_gen fields | `kernel/include/mm.h` |
| per-cpu check, both arches | `kernel/arch/{riscv,loongarch}/trap.c` `usertrapret` |
| shootdown IPI + stop-the-world | `kernel/mm/shootdown.c` |
| ASID allocator + reclaim | `kernel/proc/proc.c` `mm_alloc_asid` / `mm_reclaim_asids` |
| `mm_tlb_dirty()` callers (unmap/setperm) | `kernel/mm/mmap.c` |
| arch IPI senders | `kernel/arch/riscv/{sbi.h,fw.c}`, `kernel/arch/loongarch/fw.c` |
| regression: stale-entry kill | `clone_vm_test` case 6 (PROT_NONE under a spinning writer) |
| regression: reclaim churn | `asid_test` (1200 forks past the pool) |
