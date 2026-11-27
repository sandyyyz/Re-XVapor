# Re-XVapor Roadmap

Post-b18 candidate batches, in recommended order. Each batch keeps
the standing bar: riscv/loongarch x SMP=1/2, 266/266 ALL GREEN,
one commit per batch, docs/FIXES.md entry with every batch.

## A. semantic completion (moderate)

- **A1. CLONE_FS / CLONE_FILES** -- do_clone's flags are empty [DONE b21]
  stubs (kernel/proc/proc.c). Share fs_struct / the fd table with
  reference counting, following the CLONE_SIGHAND pattern (sigs).
  Real software (busybox spawn, container runtimes) uses them.
- **A2. true vfork** -- CLONE_VM|CLONE_VFORK takes the b18 mm [DONE b29]
  share (no address-space copy at all now) and the parent
  suspends in do_clone until the child execs (the b18 detach
  leaves the parent's image intact) or exits; a stack argument is
  no longer required (the child runs on the parent's own stack --
  the vfork contract). Suspension follows the waitpid
  discipline: condition check and wakeup both under wait_lock.
  Main win: one page-table copy saved on posix_spawn paths.
- **A3. madvise(2)** -- returns ENOSYS today. At minimum [DONE b22]
  MADV_DONTNEED (drop lazily-untouched pages) / MADV_WILLNEED.
- **A4. brk vs the shared mm** -- p->sz is per-proc while the mm [DONE b23]
  is shared (b18 note): brk() in one CLONE_VM process does not
  match the other's. Move sz into mm_struct (touches
  growproc/uvmalloc call sites).

## B. SMP deep water (high risk, high value; B1/B3 are coupled)

- **B1. TLB shootdown IPI** -- today only the per-cpu mmid/tlb_gen [DONE b24]
  check flushes on the way back to user: a thread of a multi-
  threaded process RUNNING in user mode on another cpu keeps using
  stale entries until it traps. Needs a cross-cpu IPI (loongarch
  IOCSR mailbox; riscv SBI send_ipi) plus a synchronous wait.
- **B2. interrupt routing balance** -- extioi coremap routes every [DONE 3ee51ec]
  device line to cpu0 (deliberately conservative in b16). Spread
  by line across cpus.
- **B3. ASID pool reclaim** -- exhaustion permanently degrades to [DONE b25]
  asid 0 (flush-on-every-switch). A global flush + counter reset
  would reclaim it (depends on B1's IPI or a stop-the-world
  window).

## C. infrastructure (small)

- **C1. variadic panic + printf %lu/%llu** -- printf only [DONE b19]
  understands %d/%x/%p/%s (kernel/lib/printf.c); panic takes no
  format arguments (hit it in b16's debugging).
- **C2. shmem large-mapping cap** -- landed with the two-level [DONE b9-4]
  directory array (ppdir) in b9-4: SHMEM_MAX_PAGES=1<<20,
  exercised by shmem_test's 600-page cross-directory case.
- **C3. kstack pool sizing** -- analysis: the pool can never be [DONE b30]
  the binding constraint (every tcb holds at most one stack, and
  every abandon path returns it -- free_thread ->
  arch_thread_tf_free; pool size == tcb cap by construction, so
  on-demand growth would be dead code). The real knob is NTHREADS
  itself: raised 64 -> 128 (multithreaded headroom: 32 procs x 4
  threads; ~32MB permanent on both arches).
- **C4. exec early-failure path audit** -- b18 fixed the sharer's [DONE b26]
  oldpagetable gate; the generic ENOENT-mid-exec
  proc_freepagetable(pagetable, sz, 1) path has not been
  systematically exercised since.

## Suggested order

1. C1 (half a day, benefits every future debugging session)
2. A1 (follows the sigs pattern, low risk)
3. A3
4. B2
5. A4
6. B1 + B3 (the true deep end, together)
