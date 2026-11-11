# Re-XVapor correctness fixes (branch `fix/p0-correctness`)

Six-phase repair of the kernel, each phase committed and verified by
automated QEMU regression tests (`scripts/run-regression.sh`).
Status: all suites green (34 checks, no panics).

## Phase 1 — build system (`2325642`)
- Header dependency tracking: added `-MMD -MP` and `-include *.d`, so
  editing a header no longer requires `make clean` (stale objects were
  silently linked before).
- `sysgen.sh` only rewrites `syscall_tbl.c` when content changes
  (stable mtimes, no rebuild loops).
- `syscall.tbl`: `getttid` typo fixed (the `gettid` syscall was
  unimplemented); `setpgid` (154) was missing entirely — added.
- `queue_init` off-by-one.

## Phase 2 — concurrency (`d1b5e48`)
- futex: use-after-free of a live hash object, `hash_delete` type
  confusion, lost wakeups, timed-out waiters left in the queue
  (subsequent `list_del` = panic). Redesigned around a refcounted
  `struct futex`; timeout wakeup is self-removal by the waiter.
- `thread_sleep` ABBA deadlock (proc lock vs runqueue lock).
- `thread_wakeup_timeout` woke only one waiter and tested `ticks <
  deadline` (a waiter due exactly now slept forever).
- `do_cond_wait`/signal queue races (non-atomic insert, `%s` of an
  int, NULL ordering), `fileclose` snapshot-style release.
- lwext4: global MP lock + blockdev sleeplock (spinlocks cannot be
  held across blocking I/O), documented lock order
  MP → blockdev → bio.
- **`MAXENV` 8 → 64**: busybox re-execs every applet with 9+ env
  vars; every external command (`ls`, `cat`, `uname`, `date`) failed
  with EPERM until this was fixed.

## Phase 3 — process lifecycle (`a6f210b`)
- `freeproc` freed the *caller's* slot when passed a dying proc;
  `do_clone` failure paths double-freed and leaked locks.
- Cross-process `CLONE_VM` is rejected (the kernel's shared-page
  refcounting is per-process-group).
- fork: trapframe copied to `mythread()` (wrote parent's frame);
  `proc_copy_vma` NULL-deref on file-less VMAs and missing rollback.
- New `proc_copy_vma_pages`: fork now gives children private COW
  copies of already-faulted pages (before, children lost them).
- exec: fd + interpreter leaked on every path, AUXV not zeroed and
  boundary-checked, `off` truncation.
- signal delivery: SIG_IGN queue cleanup, send/check TOCTOU.
- mprotect/munmap panics, `mmap_writeback_unmapf` wrong-page bug.

## Phase 4 — user-triggerable panics & OOB (`7e88d60`)
Covered by `user/test/regression/panic_test.c` (15/15; every case
crashed the pre-fix kernel):
- `sys_setpgid`/`sys_getpgid` double-acquired the proc lock
  (`panic("acquire")` on *every* call) and indexed `proc[]` by pid —
  pids come from a monotonic counter, so any pid ≥ NPROC read far out
  of bounds.
- `sys_prlimit64` panicked on a nonexistent pid.
- `get_absolute_path` rewritten as a bounded function: the old
  unbounded `strcat`s could write ~2×MAXPATH into a MAXPATH stack
  buffer (unprivileged stack smash, reachable from every `*at()`,
  `chdir`, `execve`).
- `get_abpath_from_dirfd` indexed `p->ofile[dirfd]` with an unchecked
  user int; now validated, all call sites propagate errors.
- ext4: divide-by-zero on `stat` of an empty file; `st_nlink` read
  from the wrong inode field; leaked inode refs; NULL checks after
  derefs in getdents/renameat2; leaked page.
- Mount-point matching requires a component boundary (mount `/a` no
  longer captures `/about`); root mount matches everything.

## Phase 5 — semantics & hardening (`6e36c9d`)
- iovec double-advance in `generic_readv`/`generic_writev`/
  `ext4_vwritev` (`vec[i]` + `vec++`): every second iovec used and
  the loop ran off the array into adjacent kernel heap; one path also
  double-freed the caller's buffer. Regression: `iovec_test.c` 4/4.
- Page-fault handler mapped every page `+PTE_X` (no W^X) and ignored
  `vma->offset` when faulting in file pages (wrong bytes for any
  non-zero-offset mapping); VMA file now pinned across the read.
- exec: `flags2perm` bugs + unconditional `PTE_W` (and hardcoded
  `PTE_W|PTE_X` for every dynamic-linker segment) — segments are now
  mapped with exactly their ELF flags.
- `sys_sigaction` copyout'ed `&oldact_addr` (address of the local
  pointer) instead of `&oldact` — kernel stack leak + garbage.
- `w_sip(r_sip() & ~1 << 5)` precedence bug cleared SIP bits 0–5.
- `atomic_*_return` returned the OLD value (opposite of Linux);
  renamed to `atomic_fetch_*`, all call sites audited.
- `g_freecnt` counted frees and allocs alike (and failures);
  free-memory counters now track reality.

## Phase 6 — regression suite
- `scripts/run-regression.sh`: builds kernel + tests, restores a
  pristine sdcard image (repeated debugfs `rm`+`write` corrupts ext4 —
  observed `ef type=0` assertion), boots QEMU headless, checks the
  per-suite markers, fails on any `[FAIL]` or kernel panic.
- Suites: futex (5), lifecycle (10), panic (15), iovec (4).
- busybox smoke: loops, repeated fork+exec, file I/O.

## Known limitations (out of scope)
- Single CPU (`CPUS=1`), per-CPU runqueues, slab allocator and a
  dynamic proc pool are future work.
- Cross-process `CLONE_VM` (and thus busybox `vfork`-style job
  control `&`) is rejected; `/dev/null` does not exist in the init
  environment.
- `sigtimedwait` wakeup, missing `reboot`/`poweroff` syscalls.
