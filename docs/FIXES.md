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

---

# Backlog batch (branch `fix/backlog`, merged into `fix/mainline`)

Seven backlog items fixed, plus one root-cause investigation that
went deeper than expected.

## B1 — thread-group count leak
`free_allother_threads_group` freed each sibling thread without
decrementing `tg->thread_cnt`: after exec the count stayed inflated
and the group never reached "last thread". Fixed.

## B2 — poweroff squatted syscall 4 (unlinkat!)
The custom `poweroff` syscall lived on number 4 — Linux's
`unlinkat` — with no magic check. Real callers (busybox poweroff) use
standard `reboot(142)`, which was unimplemented (EPERM). Now:
`sys_reboot` implements the Linux protocol (magic validation,
RESTART/POWER_OFF/HALT), plus `sync(34)`/`syncfs(81)` (busybox
poweroff syncs first). init now powers off via `reboot(2)`.

## B3 — power-off without flushing the filesystem
The old path called SBI shutdown directly. Now
`ext4_shutdown_flush()` drains the lwext4 cache and stops the journal
before reset (it must NOT take `ext4_mp_slock` manually —
`ext4_cache_write_back` already takes it via EXT4_MP_LOCK and the
sleeplock is non-reentrant; the manual take deadlocked shutdown).
Verified: data written before poweroff survives host-side readback;
post-poweroff `e2fsck` clean.

## B4 — /dev/null and /dev/console (and device fstat)
Device nodes were creatable but unopenable: `ext4_fopen2` hardcoded
`filetype = REG_FILE` (new `ext4_fopen2_type()` lets the VFS pass
UNKNOWN); `ext4_vmknod` never applied permission bits (nodes landed
mode 0); the unknown-eftype path double-released the efile
(lwext4 assert). `devnullread` returned `n` instead of EOF (readers
never terminated). `sys_fstat` now synthesizes a char-device kstat
for FD_DEVICE (device fds have no on-disk path — this was the
`[sys_fstat] generic_fstat failed` noise on every glibc program's
startup). `ext4_vstat/vfstat` no longer put the inode rdev into
`st_dev` (st_rdev now carries it for CHR/BLK nodes only).

## B5 — busybox background jobs `&`
Root cause was *not* fork: ash redirects background-job stdin to
`/dev/null`, and the ENOENT surfaced as a misleading "can't fork:
Operation not permitted". Fixed by B4; verified with pipelines and
multiple concurrent background jobs.

## B6 — getdents64 formalized
The "temporary" implementation became the real one:
- iterates `fp->dir` in place (the old code iterated a copy; the
  stored offset never advanced — batch boundaries lost entries and
  repeats were possible),
- `d_reclen` 8-byte aligned (libc walks the record chain with it),
- buffer-full rolls the offset back so the next call resumes exactly,
- `sys_getdents64` uses one page of scratch with the user count
  clamped (no more kmalloc(count) > 4K failure), the temp path and
  dead code deleted,
- `lseek` accepts directory fds: SEEK_SET = rewinddir.
Regression: `dirent_test.c` (60-file dir, multi-batch, d_type,
rewind, libc agreement) 8/8.

## B7 — crafted-ELF kernel panic
ELF segments sharing a page with already-mapped memory made
`uvmalloc` remap the same va → `panic("remap")`. Overlapping
segments are now rejected. Verified with a host-built overlap ELF.

## B8 — image corruption root cause (the deep one)
The "debugfs corrupts the image" theory from the earlier phase was
**wrong**: 10 rounds of debugfs rm+write leave e2fsck clean. The real
bug: with the stock **8-block lwext4 cache**, bursts of file creation
nondeterministically lost the inode-table/bitmap-block writes while
directory writes survived (mode-0 inodes, unset bitmap bits, dangling
dirents, and the post-poweroff unattached-inode noise). Every suspect
path was audited (shake flush, dirty-list insert/remove pairing,
write_back refcounting, alloc-time readback) and checks out; failure
counts shifted with unrelated printf calls. Raised
`CONFIG_BLOCK_DEV_CACHE_SIZE` 8 → 32 — verified clean across
60-file creation bursts, the full regression suite, and post-poweroff
e2fsck. The exact failure mechanism inside the 8-block eviction
interleave is *not* fully root-caused; recorded honestly in the
config comment. (Also fixed en route: pristine image carried a
historic orphan `/dev/null` dirent — removed by e2fsck + a direct
directory-block rec_len merge.)

## Suite
`run-regression.sh` runs 6 suites (futex 5, lifecycle 10, panic 15,
iovec 4, dirent 8, backlog2 12 = 53 checks) plus /dev/null smoke;
gates on per-suite markers, zero `[FAIL]` and no kernel panics.
(Counts updated by later batches — see "Suite (backlog-2)" and
"Suite (backlog-3)".)

# Backlog batch 2 (`fix/backlog-2`)

## C1 — ext4_unlink write-back refcount leak
`ext4_unlink` bumped the mountpoint cache write-back counter but never
dropped it, so deferred dirty blocks were never flushed.

## C2 — sys_readlinkat
Replaced the `-ENOSYS` stub with a real implementation backed by
`ext4_vreadlink` (handles fast symlinks — target stored in i_block;
going through `ext4_fread` hangs the whole syscall). Errors map to
-errno.

## C3 — st_rdev encoding
The kernel's `major()` packs the major in bits 16-31 while glibc's
`makedev` packs it in bits 8-15; `ext4_vstat/vfstat` now convert via
`linux_encode_rdev()`, so `mknod` + `fstat` round-trips rdev
identically to Linux.

## C4 — /dev/zero + reboot(2) commands
`/dev/zero` (DEVZERO=2, `devzeroread` reusing the /dev/null write
path) plus `LINUX_REBOOT_CMD_RESTART2/CAD_ON/CAD_OFF` support with
magic-number validation.

## G — build hygiene
`kernel/include/initcode.h` is a build product — untracked +
ignored (verified byte-identical on rebuild); the xv6 `mkfs` gitignore
pattern no longer swallows `mkfs/mkfs.c` (`!mkfs/` negation).

## E — the bcache write-loss, actually root-caused (B8 revisited)
B8's cache-32 workaround masked the real bug. With instrumentation
(bcache alloc/flush/drop tracing, post-write verify, inode-mode
readback) the 8-block failure reproduces as **silent write drops in
the virtio-blk driver**:

- `virtio_disk_rw_multiple` submitted writes fire-and-forget: on
  completion the interrupt handler freed the descriptor chain, but a
  new request needing descriptors while NUM=8 were exhausted hit
  `if (write) { release; return -1; }` — the write was **silently
  discarded** (bio's `bwrite` ignores the return value).
- A 4096-byte ext4 block is written as 8×512 requests; the third
  request already starves while the first two are still in flight,
  so individual 512-byte sub-blocks of the bitmap / inode-table
  vanish — exactly the observed mode-0 inodes / unset bitmap bits /
  printf-timing-dependent failure counts. With cache 32 the write
  bursts were sparse enough that descriptors were always free, which
  is why 32 "fixed" it.

Fix: writes are now fully synchronous like reads (sleep until the
completion interrupt; `b->disk` is set *before* notify to avoid a lost
wakeup), descriptor exhaustion sleeps waiting for in-flight
completions instead of dropping the request, and the interrupt
handler uniformly wakes the waiter. The stale `idx1` machinery is
removed. `CONFIG_BLOCK_DEV_CACHE_SIZE` is back to the stock **8**.
Post-poweroff e2fsck now reports **zero differences** — the residual
"Free blocks/inodes count wrong" was lwext4 never writing the runtime
superblock counters back to disk; `ext4_shutdown_flush` now syncs the
in-memory superblock (marked `VALID_FS`) via the new
`ext4_sb_mark_clean("/")` before flushing the cache.

## Suite (backlog-2)
`backlog2_test` (readlinkat fast+slow, /dev/zero read, rdev
encoding, /dev/null + /dev/console full chain, reboot magic) joins
the regression suite (needs the pre-injected `/target.link`);
6 suites / 53 individual checks + /dev/null smoke, all green on
cache 8.

# Backlog batch 3 (`fix/backlog-3`)

## F1 — virtio-blk request validation + error propagation
- **Batch contiguity check**: a single virtio request spans
  n×512 bytes from one sector, so a multi-buffer request must map
  consecutive block numbers. The old code computed the sector from
  `bufs[0]` only — any future multi-buffer caller would have
  written every buffer's data to the first buffer's sector. Now
  validated and rejected.
- **No more kernel panic on device failure**: the completion
  interrupt used to `panic("virtio_disk_intr status")` when the
  device reported a failed request; it now just wakes the waiter.
- **Errors propagate**: `virtio_disk_rw`/`bwrite` return the device
  status; `bread` returns NULL on a failed read. The ext4 data path
  (`blockdev_bread/bwrite`) maps these to EIO for lwext4 instead of
  silently serving garbage or losing writes. The dormant
  xv6fs/log paths carry minimal NULL guards.

## F2 — batched block I/O
The backlog-2 synchronous-write fix costs one sleep/interrupt
round-trip per 512-byte block (8 per 4096-byte ext4 block). Now:
- `NUM` descriptors 8 → 32 (~2KB static; a 4096-byte batched
  request uses 10)
- `virtio_disk_rw_bufs()` batches a run of consecutive buffers
  into one request (contiguity enforced per F1)
- `blockdev_bwrite` batches runs of up to 8 blocks;
  `blockdev_bread` batches all-miss runs (sequential reads),
  falling back to per-block `bread` on cache hits
- measured on the 60-file creation burst: 20413 → 2599 virtio
  requests (**-87%**, ~8:1 as designed); QEMU TCG wall time is
  dominated by boot, so the effect shows up mainly in request
  count, not seconds

## F3 — documentation corrections
Suite check counts corrected (6 suites / 53 checks); this section.

## Known limitations (documented, deliberately not fixed)
- **Crash consistency**: there is no journaling
  (`CONFIG_JOURNALING_ENABLE 0`; the image has no jbd2 log area)
  and `ext4_shutdown_flush` runs only on the clean
  reboot/power-off path — a kernel panic or sudden power loss can
  leave the image inconsistent (lost dirty cache, torn
  multi-block metadata updates). A panic-time flush is not
  feasible: the ext4 path sleeps on sleeplocks, which cannot be
  taken from the panic path. Only clean shutdowns are covered by
  the post-poweroff e2fsck-clean guarantee.
- **In-flight sb counters**: superblock free counts are synced at
  shutdown; a mid-run `sync()` flushes data blocks but not the
  on-disk superblock counters (lwext4 upstream behaviour).

# Backlog batch 4 (`fix/backlog-4`)

## A1 — slab allocator for small kernel objects (`0dca63e`)
`kmalloc`/`kfree` had no small-object path: every fd struct, signal
queue entry or VMA descriptor burned a full 4096-byte page, and
`kfree` of an interior pointer silently corrupted the page freelist.
`kernel/mm/kalloc.c` now keeps per-size-class slab caches
(16/32/64/128/256/512 B). Objects carry a 16-byte header (magic,
cache id, in-use bit) validated on free; double free panics.
Reuse-cleared objects keep the old `kcalloc` zeroing guarantee;
(SLAB_MAX, PGSIZE] stays whole-page; > PGSIZE fails loudly. Boot
self-test prints `slab selftest: OK`. lwext4's ext4_malloc/free bind
to the slab path, so bcache shake no longer burns whole pages.

## A2 — real `sigtimedwait` + signal-semantics bugs it exposed (`032cd1e`)
`do_sigtimedwait` never delivered anything. Rewritten: matches any
member of the requested set, consumes the pending signal directly
from the queue, honours {0,0} (poll) and NULL timeout (forever),
returns -EAGAIN/-EINVAL/-EFAULT. `sys_sigtimedwait` returns -errno.
Adjacent bugs fixed: **blocked ≠ ignored** (a blocked signal used to
be discarded on delivery instead of staying pending), SIG_IGN
discards now clear the pending bit, signal wakeups moved out of
target-lock context (`thread_try_wakeup`), tid is an unbounded
counter so `tid >= NTHREADS` rejections were wrong, sigqueue
allocations use the slab. New `sigwait_test` (4 checks) in the suite.

## A3 — pid bitmap + NPROC 64, and two latent bugs it uncovered (`9d55960`)
`allocpid` was a bare atomic counter: pids were never reused and the
space silently exhausted after 65536 creations. Replaced with a
bitmap allocator under `pid_bm_lock`: increasing handout, freed pids
reused only after wraparound (Linux-style delayed recycle, safe
against stale zombie references). `freepid` runs when the slot is
reclaimed.

- `NPROC` 16 → 64. `NTHREADS` decoupled (fixed at 64): it sizes the
  tcb pool AND the `KSTACK()` VA reservation below TRAMPOLINE
  (`BRKTOP = KSTACK(NTHREADS + 1)` = 65 slots), so
  `NPROC * NTHREADS_PER_PROC` would have tripled kernel-stack VA.
- **`#define NPROCID 1 << 16` lacked parentheses**: `NPROCID / 8`
  expanded to `1 << (16/8)` = 4, so `pid_bitmap` was 4 bytes and
  every pid ≥ 32 wrote out of bounds into adjacent statics — the
  lifecycle_test hang (fork wedged around the 60th process creation).
- **exec never tore down the old image's mmap VMAs**: fork copies
  faulted-in VMA pages into the child, and VMA ranges live above
  `p->sz` where neither `uvmunmap(0..sz)` nor `proc_freepagetable`
  reaches — a fork child that exec'd panicked `freewalk` ("leaf").
  exec now calls `freeprocvm()` before committing the new page table
  and resets `mm.max_vma`.

## A4 — exec OR semantics for overlapping LOAD segments (`e55310e`)
A LOAD segment sharing a page with the already-mapped image was
rejected with -ENOEXEC (before backlog: `panic("remap")`). Now the
segment's own page range (intersected with the mapped range) is
unmapped and remapped with the segment's permissions; pages outside
that range keep the earlier mappings, and `sz` keeps the maximum, so
a fully-inside segment neither shrinks the image nor leaves holes
below `sz` (which `uvmunmap(0..sz)` would panic on at exit).
Regression: `exec_overlap_test` with two generated fixtures
(`gen_overlap_elfs.py`) — a boundary-page overlap where the program
verifies the shared page got the new segment's data and write
permission, and a fully-inside overlap where the entry page must
survive (a kernel that unmaps up to the image top faults the child).

## A5 — SMP minimal closed loop (`98d6895`)
- Secondary harts start via SBI HSM after boot-hart init
  (`make SMP=1 CPUS=2` + `QEMU_SMP=2`): secondaries enable paging,
  install trap vector + PLIC context and join the scheduler. Global
  runqueue + xv6-style spinlock discipline everywhere audited
  (bcache, ftable, pid bitmap, slab, ticks, uart push_off; ext4
  stays globally serialized by `ext4_blockdev_slock`).
- Timer policy: only the boot hart advances the global tick and runs
  timeout wakeups; every hart re-arms its own timer.
- `stress_test` (8 concurrent children × 30 iterations of mmap
  churn, file create/write/read/unlink, arithmetic burn, timed
  sleeps) exercises cross-CPU contention.

## Suite (backlog-4 final state)
9 suites / 59 checks: futex 5, lifecycle 10, panic 15, iovec 4,
dirent 8, backlog2 12, sigwait 4, exec_overlap 2, stress 1.
Green on smp=1 and on 3 consecutive smp=2 full-suite runs.

# Backlog batch 5 (`fix/backlog-5`)
Full health-check pass: P0 (user-triggerable panics), P1 (capacity /
errno / semantics), P2 (dead code + hygiene). All three batches
committed on `fix/backlog-5`.

## P0 — user faults kill the process, not the kernel (`5676a5e`)
- `pgfault_kill` (trap.c): a user page fault on an unmapped address,
  a permission violation, or kernel OOM now kills the thread group with
  a diagnostic instead of panicking. The access type (read/write/exec)
  is checked against the VMA protections, and a present-PTE fault
  (e.g. `PTE_U` cleared on purpose) is handled the same way.
- `PROT_NONE` mprotect inside a file/anon VMA: the pages are dropped
  and freed (PERM_DROP). For heap/stack (outside any VMA) the mapping
  is kept but made supervisor-only — `uvmunmap` requires a leaf at
  every address below `sz`, so a hole would panic at exit.
- exec hardening: page 0 is mapped supervisor-only so a NULL deref
  faults instead of silently reading zeros (glibc binaries start at
  0x10000, but exec fills the [0, first segment) hole); segments
  above `MMAP_MAX_ADDR_START` are rejected; the main-thread stack is
  capped at 65 pages.
- syscall.tbl fixes: `sync` moved 34→81 and `syncfs` 81→267 — both
  used to collide with `mkdirat` (34), and designated-initializer
  overwrite made `mkdirat` actually run `sync`, so busybox `mkdir`
  silently did nothing. `wait4` with `upid==0` or `<-1` returns
  `-EINVAL`; `link/linkat` validate path pointers (`-EFAULT`);
  `getrandom` frees its buffer on copyout failure; `syslog` NUL-
  terminates its buffer.
- New suite `fault_test` (11 checks): NULL read, write to read-only
  segment, jump to non-exec, PROT_NONE VMA access, mprotect on heap
  addresses, stack overflow limit, exec of huge-`sz` ELF, junk ELF,
  truncated ELF, unmapped-syscall-arg fault, `readlinkat` on a pipe.

## P1 — capacity, errno discipline, pthreads (`73a3aec`)
- Buffer cache: `bget` returns NULL on exhaustion instead of panicking
  ("no buffers"), `bread`/`blockdev` batch paths unwind gracefully.
  NBUF 30→64, NINODE 50→128.
- Thread slots: trapframe slot allocation scans for a free slot in
  [0, MAX_THREAD) (the old monotonically increasing `tidx` walked the
  5th thread straight into the mmap window); exhaustion returns
  `-EAGAIN`; `free_thread` only unmaps slots that were actually
  mapped.
- errno discipline: fork/clone pool exhaustion `-EAGAIN`, file-table
  full `-ENFILE`, exec argv/env overflow `-E2BIG`; unknown syscall
  numbers return `-ENOSYS` instead of 0 (this alone is what makes
  glibc `pthread_create` work: it probes `clone3` first and only
  falls back to `clone` on `ENOSYS` — on `EPERM` it gives up).
- futex: value mismatch returns `-EAGAIN` (not 0);
  `FUTEX_PRIVATE_FLAG`/`FUTEX_CLOCK_REALTIME` are stripped and
  `FUTEX_WAIT_BITSET` is handled as WAIT (glibc `pthread_join` uses
  `WAIT_BITSET|CLOCK_REALTIME|PRIVATE`).
- sigreturn frame validation failure kills the thread group instead
  of returning garbage; `ppoll` returns `-ENOSYS` (previously it
  faked "ready").
- Regression infrastructure: stale test binaries in the pristine
  sdcard image were silently shadowing freshly built ones (debugfs
  `write` fails silently when the target exists); the image was
  cleaned and `run-regression.sh` now removes targets before writing.
- New suite `pthread_test` (3 checks): create/join with return value,
  4-thread parallel counter with mutex, detached-thread cleanup.

## P2 — dead code and hygiene (`f5cc461`)
- All never-compiled `__DEBUG_*` blocks stripped (96 flags across the
  kernel); `kernel/Makefile` lost its 89 commented `__DEBUG_*`
  CFLAGS lines. The lwext4 vendor file `fs/ext4.c` was left pristine.
- `virtio_disk.c`: the file opened with `#ifdef __LEGACY` around an
  old driver and an `#else` branch that was entirely commented out —
  the live virtio 1.0 driver only started after the `#endif`. The
  whole dead sandwich (lines 1-532) is gone; 918→390 lines.
- `vfs.c`: commented-out old `namex` removed; the live `namex`/
  `skipelem` pair turned out to be xv6fs-only code and is now
  guarded by `__USE_XV6FS` (dead with the ext4 root — `namei`
  resolves through `ext4_namei`).
- `sysfile.c`: `sys_mount`'s dead per-inode mount body replaced by a
  stub comment; commented `file_exist` helper and utimensat
  auto-create block dropped; always-false `f->info.path == NULL`
  check dropped (`path` is an inline array).
- `ext4fs.c`: always-false `abs_path == NULL` check dropped after
  `get_absolute_path` (stack array).
- Commented-out old code removed from `vfs.h` (old struct defs),
  `start.c` (`timerinit`), `futex.c`, `thread.c`, `proc.c`, `trap.c`,
  `vm.c`. Slab self-test keeps running at boot but only prints on
  failure.

## Suite (backlog-5 final state)
11 suites / 73 checks: futex 5, lifecycle 10, panic 15, iovec 4,
dirent 8, backlog2 12, sigwait 4, exec_overlap 2, stress 1,
fault 11, pthread 3. Green on smp=1 and smp=2.

# Backlog batch 6 (`fix/backlog-6`)
Redundancy removal pass: dead files, dead functions, dead fields,
dead macros. Five batches, all deletion (the mount-table/fs-registry
consolidation is deliberately deferred). The lwext4 vendor files
were left pristine throughout.

## b6-1 — repository hygiene (`c212f4e`)
- scripts/: syscall_tbl.bk, update_image.sh, crun.sh, run.sh,
  mount.sh, inject-test.sh (all unreferenced one-offs)
- user/test/: empty test_mount, unused pipe/test_echo/test_sleep,
  xargstest.sh
- busybox_unstripped (root, 8.5MB — byte-identical to the busybox
  already inside the sdcard image); init.c argv[0] that pointed at
  the nonexistent in-image path fixed
- conf/lab.mk (xv6 lab mechanism, included by nothing)

## b6-2 — the xv6fs backend cluster (`9982d43`, -1755 lines)
The root fs is ext4; the xv6fs write path could not even run
(log_write panics outside a transaction nothing opens).
- deleted: kernel/fs/xv6fs.c, fs/vfs/vfs_xv6fs.c, fs/vfs/vfs_ext4.c
  (pure stubs), fs/log.c, fs/vfs/vfs_mount.c, mkfs/, headers
  xv6fs.h, vfs_xv6fs.h, vfs_ext4.h, vfs_mount.h
- vfs.c: vfs_fops[] dispatch array (written, never read), guarded
  namex/skipelem, the T_MOUNT redirect in iget, xv6fs fsinit branch
- generic_dirlink/generic_readi die with their only caller;
  generic_stati stays (ext4fs wires it, file.c calls it)
- 10 dead `#include "xv6fs.h"` removed — no replacement header
  needed: nothing living used a symbol from it (BSIZE lives in
  buf.h; DIRSIZ/dirent died with the cluster)
- proc.cwd (never assigned, read only by dead namex), mntinit
  (mount-table twin of the live vfs_mount_table)

## b6-3 — dead subsystems, functions, fields (`baa057a`, -589 lines)
- semaphore.c + cond.c + headers: only entry was proc.tlock, never
  locked; include/dev.h; root include/wait.h; syscall.h (36 lines of
  commented SYS_* macros; callers include sysnum.h directly, usys.pl
  template regenerated via sysgen.sh)
- 20 dead functions: delete_child, init_ext4_fpool,
  init_ext4_ipool + ext4_ipool_init (byte-identical pair),
  ext4_vfstat, kmalloc_is_slab_size, freemem_pages, create_thread,
  print_trapframe, thread_wakeup_specific_atomic, walk_va, uvmadd,
  vmprint (+_vmprint), strcat, sb_set_blocksize, put_vfs_on_list,
  vfs_getfs_bydev/byname, signal_queue_delete, hash.h name-hash
  helpers
- 16 dead/write-only fields: proc.{ctid,tlock,kstack,dir,cwd},
  thread_group.thread_idx, tcb.{ustack,xstate}, file.{omode,off,
  removed}, file_info.data, inode.i_ino, cwdinfo.pdata,
  mount_point.dev, vfs_filesystem.fs_data,
  superblock.s_blocksize_bits

## b6-4 — dead macros, ABI surface kept (`54c835f`)
- debug.h rewritten down to ASSERT/Log/Warn/Info
- unused list/queue traversal variants, 13 legacy virtio MMIO
  offsets, timer.h platform scaffolding + CLOCK_* block
  (sys_clock_gettime ignores clkid), M-mode riscv/memlayout bits,
  assorted single dead macros (INT_MIN, mkdev, I_BUSY, sig_fill_set
  family, st_atime accessors, ...)
- Linux ABI constants (errno/signal/termios/fcntl/clone/elf/sbi)
  deliberately kept: userland compiles against kernel/include

## b6-5 — orphaned superblock machinery (`18c8c58`)
sb[NDEV], struct superblock and the readsb ops slot — all readers
died with the xv6fs cluster and b6-4.

## Suite (backlog-6 final state)
11 suites / 73 checks, green on smp=1 and smp=2 after every batch.
Total delta: ~2600 deleted lines, 40 files, no behavior change
expected beyond the init argv[0] cosmetic fix.

# Backlog batch 7 (`fix/backlog-7`)
VFS redundancy consolidation: the unreachable inode abstraction and
the redundant fs registries. Pure deletion again - the surviving
design is the path-based one (fops/fsops tables + type table + mount
table) that actually carries all syscall traffic.

## b7-1 — the inode abstraction layer was unreachable (`4dd63e0`, -548 lines)
Inodes were only ever produced by iget()/ifind_fempty(), whose entire
call chain (namei/ext4_namei/...) had zero callers - real fs traffic
flows through the path-based fops/fsops tables.
- vfs.c: iget, idup, iput, iunlockput, namei, ifind_fempty, iinit,
  icache, generic_iunlock/generic_stati
- ext4fs.c: ext4_namei, ext4_ilock, ext4_ialloc, recycle_einode,
  ext4_ipool, ext4_vfile_exist, ext4_inode_ops
- file.c: filestat (latent NULL-deref - f->ip was never assigned),
  struct file.ip/i_private, istmp + never-triggered unlink-on-close
- vfs.h/file.h: struct inode, struct inode_ops, struct icache_t,
  inode-typed and otherwise dead fs_ops/file_ops slots
- device.c + device.h: bdev table was mount machinery, zero callers
- sys_mount/sys_umount2: -ENOSYS instead of fake success (previously
  returned 0), 80 lines of commented-out mount body removed

## b7-2 — (major, minor) registry (`d074506`)
vfsmlist/vfspool/allocvfs/get_vfs_entry mapped devices to filesystems
by (major, minor); both readers died in b7-1. rootfs was write-only.
install_rootfs now: resolve by type, mount on "/", addfs.

## b7-3 — name-string registry (`003626e`)
vfssw linked list (register_fs/getfs) was the third registry for the
same single filesystem. filealloc: getfs("ext4") ->
vfs_getfs_bytype(VFS_TYPE_EXT4). struct vfs_filesystem shrinks to
{type, fops, fsops} (dev/name/fs_list/path were write-only or
duplicate mount-point copies); cwdinfo.fs dropped (per-fs resolution
is by path prefix via vfs_resolve_fs); ext4_vstatfs reads the root
sblock via "/" (vfs_mount_table is the mount-point source of truth).

## b7-4 — NINODE dies with the inode layer
The only remaining consumer was the deleted ext4_ipool.

## Suite (backlog-7 final state)
11 suites / 73 checks, green on smp=1 and smp=2 after every batch.
Surviving VFS design: fops/fsops path-based ops tables, vfs_fs[] type
table + vfs_mount_table + vfs_resolve_fs (the syscall dispatch
spine), get_absolute_path/substr_cmp utilities, cinfo.path cwd.

# Backlog batch 8 (`fix/backlog-8`)
Directory structure and naming pass. Moves only (`git mv`, history
kept); no file contents were modified except Makefile include paths
and the dead-target cleanup.

- fs/lwext4/{src,include}: 21 lwext4 .c + 28 headers, byte-for-byte
  pristine, resolved via -I (kernel/Makefile -Ifs/lwext4/include,
  user/Makefile likewise - init.c's include of file.h reaches
  ext4.h through the kernel headers)
- fs/ext4/: the ext4fs.c glue + ext4fs.h - ours, visibly separated
  from the vendor tree it wraps
- arch/riscv/: kernel/asm (entry/kernelvec/swtch/trampoline/sigret)
  + arch/qemu (console/plic/uart) merged - one machine layer
- proc/: sched/ renamed (proc.c/thread.c/sched.c - it was process
  management, not scheduling); trap.c split out into trap/
- syscall/: the three top-level orphans syscall.c/sysproc.c/
  sysother.c now live together (sysfile.c/syssig.c stay with their
  subsystems)
- lock/: atomic/ renamed - spinlock.c/sleeplock.c are locks; the
  real atomics are inline in atomic.h
- fs/vfs/vfs.c flattened to fs/vfs.c
- root Makefile: dead mkfs target (referenced files removed in
  b6-2) and commented-out uprogs-list targets dropped
- user/: stale 'shell' SUBDIRS entry dropped; .o/.d build garbage
  removed from user/src and user/init

kernel/include/ is down to 51 headers, all native (28 lwext4 headers
moved out); the 4 generated syscall headers and the user-ABI headers
stay put deliberately (wide reference surface, low win).

regression: 73/73 green on smp=1 and smp=2 after every batch.

# Backlog batch 9 (`fix/backlog-9`)
Dynamic linking end-to-end + lmbench 3.0-a9 port. Five commits, each
independently verified; regression green on smp=1 and smp=2 after
every batch (final: 118/118).

## b9-0a — PT_INTERP, auxv, MAP_FIXED (`7fcf3a0`)
- exec: interpreter path read from the ELF's PT_INTERP segment (was
  a hardcoded /musl path that does not exist in the image, so every
  dynamic exec failed)
- auxv: AT_RANDOM points at 16 real PRNG bytes (glibc's canary
  source, was a zeroed hole), AT_EXECFN at the path string
- mmap: MAP_FIXED — ld.so maps DSO segments at link-time addresses;
  overlapping VMAs shrink/split (or unlink), dirty MAP_SHARED file
  pages write back first

## b9-0b — exec page faults, shared-efp read race (`64358ca`)
- trap: instruction faults (scause 12) were not routed to
  pgfault_handler (devintr only knew 13/15) and PROT_EXEC was not
  validated — lazy text faults in library segments killed dynamic
  processes
- ext4_vfread raced on the shared struct ext4_file position across
  fork (ext4_fread captures fpos after inode-ref I/O); children read
  garbage. Regression: dynamic_test (glibc PIE + PT_INTERP + fork).

## b9-0c — eager FPU context (`56e6a30`)
swtch() saved integer registers only: two user threads timesharing a
hart clobbered each other's FP state. struct context gains
f[32]+fcsr (hardcoded offsets in swtch.S), saved/restored eagerly;
fpu_save() captures live FP state into fork/pthread children.
Regression: fp_concur_test.

## b9-1a — ppoll(2) (`7bb0bd4`)
sys_ppoll was -ENOSYS (lmbench benchmp hangs forever). Pipes report
real readiness via pipeready(); all sleepers share one global poll
channel woken by poll_wake(); one-tick sleep slices (signallers
cannot wake arbitrary kernel sleepers); sigmask swap + EINTR for
pending unblocked signals; fd snapshot via filedup (release/reacquire
around the sleep). Regression: ppoll_test.

## b9-1 — lmbench port + fixes it exposed (`c5705c7`)
bench/lmbench: 12 benchmarks cross-compiled static riscv64;
scripts/run-bench.sh runs the suite from an on-image script (the
serial input buffer cannot survive queued long-running commands);
docs/BENCHMARKS.md documents results, 5 port deviations (rpc headers
dropped, select->ppoll, benchmp_interval uninitialized `double
result` upstream bug, msync tolerance, bench_prot reports the raw
round trip) and skipped components (lat_ctx needs shared anon
mappings; socket benches need socket syscalls; lat_fcntl needs
locks; lat_mem_rd too slow under TCG).

Kernel fixes found by the suite:
- stat: struct kstat rewritten to glibc's riscv64 (asm-generic)
  layout — the old x86_64-style layout made every stat() report
  st_blksize as st_size; fstat/fstatat copy out sizeof(kbuf)
- fault: permission/absent-VMA faults deliver SIGSEGV
  (pgfault_signal) instead of unconditionally killing the group;
  signal_default terminates for SIGSEGV/SIGILL/SIGFPE/SIGBUS/SIGTRAP
  (raw flag stores — the trap-return path performs the exit to avoid
  lock-order inversion); usertrap honors a just-delivered kill or
  the faulting instruction re-executes forever
- proc: kill(pid, 0) is a pure existence probe (lmbench do_send
  hammers it; was 22k console WARNs per run)
- mm: do_munmap recycles address space (max_vma pulled back to the
  top remaining mapping — repeated 4MB mmap/munmap cycles exhausted
  the 1GB window with spurious OOM, raw -1 = EPERM confused the
  diagnosis); do_mmap returns -EACCES/-ENOMEM instead of raw -1
- ext4: vfread/vwrite transfer in page-sized chunks (kmalloc tops
  out at one page; reads above PGSIZE failed ENOMEM)

Notable dead end, recorded for the record: an apparent whole-system
freeze after `lat_sig prot` was chased through userland markers,
kernel exit probes, heartbeat thread dumps and a QEMU monitor
capture — no kernel bug. The benchmark simply runs longer than
reasonable timeouts under TCG, and upstream's bench_prot subtraction
clamps to zero on our kernel (kill() walks the proc table and costs
more than the fault-delivery round trip), so micro() printed
nothing. Fixed in the port, documented in docs/BENCHMARKS.md.

# Backlog batch 9, part 2 (`fix/backlog-9`)
Improvement items found by the lmbench run (each independently
verified; regression 122/122 green on smp=1 and smp=2).

## kill() pid hash
proc_kill() walked the whole proc table taking every slot's lock:
~55us per call under TCG (signal benchmarks hammer kill; do_send is
kill(me, 0) in a loop). New pid->proc hash table (128 buckets,
list_add/del in allocproc/freeproc under p->lock, lookup lock-briefly
with re-verify under p->lock). kill(pid, 0) now 12.2us -- a plain
syscall (getpid) is 10.5us.

## setitimer/getitimer + rt_sigsuspend (syscall 102/103/133)
glibc's alarm() is setitimer(ITIMER_REAL): with the syscall missing,
every benchmp round printed an unknown-syscall WARN (~56k lines per
full run, and each one is a slow console write). ITIMER_REAL deadline
+ interval live on struct proc; clockintr's itimer_tick() delivers
SIGALRM to the group leader and rearms. signal_default terminates for
the POSIX default-terminate set (SIGHUP/INT/QUIT/ABRT/USR1/USR2/PIPE/
ALRM/TERM joined SEGV & co). rt_sigsuspend: mask swap + one-tick
slice sleep + EINTR (itimer_test exercises single-shot, interval
rearm, query and disarm).

## POSIX record locks (fcntl F_GETLK/F_SETLK/F_SETLKW)
Registry of per-(pid, path) byte-range locks (no inode layer: the
path is the file identity). F_SETLKW sleeps in one-tick slices with
EINTR on signals; conflicts wake through a global channel. Locks die
when the process closes any fd of the file (sys_close) or exits
(proc_exit). Documented deviations: no split/merge (re-lock replaces
overlapping own locks), SEEK_SET only. lat_fcntl: 55us per lock/unlock
ping-pong. fcntl_test covers cross-process conflict, F_GETLK holder
reporting, blocking acquisition, release-on-close.

## MAP_SHARED|MAP_ANONYMOUS
New VMA_SHMEM type: a refcounted page set (pages allocated eagerly at
mmap, capped ~2MB by the one-page kmalloc limit of the pointer array,
documented). fork maps the SAME physical pages in the child (no
copy); uvmunmap on a shmem VMA drops PTEs only; the object frees its
pages when the last VMA dies. Partial munmap retains the pages
(whole-object lifetime, documented). A dropped PTE (mprotect
PERM_DROP games) remaps from the object, not a fresh zero page.
shmem_test: shared read/write across fork, parent survives child
munmap, MAP_PRIVATE anon stays private. (lat_ctx turned out NOT to
need this -- this release's lat_ctx is a pipe ring; the earlier skip
rationale was a misread. lat_ctx joined the suite as-is.)

## Suite additions
lat_ctx (pipe ring), lat_fcntl, lat_syscall fstat mode, lat_mem_rd
bounded to an 8MB working set; mhz moved to the front (at the end its
calibration sometimes trips on lat_fs's noise and prints "System too
busy"). BENCHMARKS.md rewritten with SMP=1 and SMP=2 result tables
from the full suite.

# Backlog batch 9, part 3 (`fix/backlog-9`)
socketpair(2) (syscall 199): AF_UNIX/SOCK_STREAM only, unlocking
lat_unix/bw_unix.

## Design
A socket pair is two pipes cross-connected: fd0 writes into pipe A
and reads from pipe B; fd1 writes into B, reads from A. Each
FD_SOCKET file keeps its write pipe in f->pipe and its read pipe in
f->private_data (an FD_SOCKET file has no fops, so private_data is
free; fileclose detaches it before the fops->close path -- without
that the NULL fops would be dereferenced). The existing pipe code
gives everything else for free: blocking read/write, ring semantics,
and close: closing one end drops one write ref on its pipe and one
read ref on the peer pipe, so the survivor reads EOF (writeopen==0),
its writes fail (readopen==0, EPIPE-ish) and ppoll reports
POLLHUP/POLLERR -- read bits from the read pipe, write bits from the
write pipe. Other domains/types fail with ENOTSUP instead of faking
success.

## Verification
socketpair_test in the regression suite (9 checks): both directions
same-process, fork echo round-trip (the lat_unix pattern), pending
data drains after peer close then EOF, write after peer close fails,
ppoll POLLIN/POLLOUT/HUP/ERR transitions. Suite now 16 tests /
131 checks, green on smp=1 and smp=2. lat_unix 258us (lat_pipe 256us:
the same two pipe crossings), bw_unix 0.97 MB/sec (bw_pipe 0.95).

# Backlog batch 9, part 4 (`fix/backlog-9`)
Loopback AF_INET socket stack (socket/bind/listen/accept(4)/connect/
sendto/recvfrom/setsockopt/getsockopt/shutdown/getsockname/
getpeername, syscalls 198-210 and 242) plus the remaining documented
deviations from earlier batches. Suite grows to 21 tests / 204 checks,
green on smp=1 and smp=2.

## Loopback AF_INET socket stack
kernel/ipc/socket.c: a `struct sock` per socket -- kinds SK_UDP,
SK_TCP_LISTEN, SK_TCP_CONN -- over the existing pipe machinery for
streams (an accepted/connected pair is exactly a socketpair: two pipes
cross-connected, so all pipe semantics -- blocking read/write, EOF,
POLLHUP, EPIPE -- come for free). UDP is a per-socket queue of
`struct dgram` (SOCK_MAXDG 4064 = one-page kmalloc cap, SOCK_QLEN 16;
a full queue blocks the sender -- flow control, real UDP would drop,
documented). Per-protocol port registries (hash by port, NPORTSLOTS
64), ephemeral autobind from 30000 up, INADDR_LOOPBACK/INADDR_ANY
only. Latency results: lat_tcp 265us, lat_udp 271us (lat_pipe 256us:
same two pipe crossings plus addr plumbing), lat_connect 155us,
bw_udp 20.3 MB/sec (bw_pipe 0.95: UDP needs no reader round-trip
per message).

Bugs found and fixed while bringing the benchmarks up:
- accept4 is syscall **242** on riscv64 (asm-generic), not x86's 288;
  the first registration silently aliased sendto's entry.
- UDP sendto returned 0 instead of the datagram length on success.
- SIGCHLD (default action: ignore) woke blocked syscalls as a fake
  EINTR: signal_intr_pending now skips signals whose disposition is
  SIG_DFL with default-ignore semantics (SIGCHLD, SIGURG, SIGWINCH).
- UDP send/connect autobind an ephemeral source port, or replies (and
  the receiver's recvfrom address) had no source to name.
- shutdown(2) on a stream double-closed the underlying pipes (UAF):
  rd_shut/wr_shut flags gate the release side.

## Kernel copies onto lazily-mapped user pages
copyout/copyin returned EFAULT for a user address inside a
never-touched anonymous VMA (no PTE yet). User mode grows the mapping
via the page-fault path, so `read()` into a fresh valloc() buffer
worked but `recvfrom()` into it failed -- and lmbench's udp/tcp
servers valloc their 10MB buffer and block in recvfrom before ever
touching it. New resolve_user_fault(va, cause) extracts the
materialization half of pgfault_handler (anonymous zero page, file
read-in, shmem remap; returns -1 instead of signalling); the trap path
calls it and converts -1 to SIGSEGV, copyout/copyin call it and retry
once before failing. (max-size UDP datagram + untouched buffer +
EOF copyout all covered by tcp_test/udp_test/shmem_test.)

## wait(2) no longer loses the exit status under a non-init parent
An instrumentation printf deletion left an orphaned `if(p ==
initproc)` swallowing wait_one's status copyout: every non-init waiter
got its child reaped but the status word was never written (glibc
`wait()` returned the right pid with the user variable untouched --
status stayed at its -1 initializer; fp_concur/ppoll/dynamic tests
caught it as 4 red checks). The 204-check suite is green again on
both configs.

## init(8) waits for THE shell, not any child
init's boot loop did a bare wait(0) around the console shell. The
socket benchmarks double-fork daemons (lat_tcp -s etc.) and their
benchmp workers can outlive their parent; they reparent to init, and
the bare wait(0) returned on the first dead daemon while the shell
was still running -- init then declared "all tests ended" and powered
the machine off mid-benchmark. init now wait4(shell_pid)s and drains
reparented orphans with WNOHANG after the shell exits.

## ITIMER_VIRTUAL / ITIMER_PROF
setitimer/getitimer cover all three itimers. VIRTUAL counts
user-mode ticks (usertrap), PROF counts user+kernel (kerneltrap too)
via itimer_cpu_tick(p, in_user); both signal the group leader
(SIGVTALRM/SIGPROF, default action terminate, in the terminate set).
Real timers were already there. itimer_test burns user-mode loops to
prove VIRTUAL fires while a 4-second nanosleep does not, and that PROF
fires under kernel-mode load.

## POSIX record-lock split/merge
carve_own_locks/merge_own_locks replace the old drop-own-locks:
F_SETLK/F_SETLKW now split and merge byte ranges like POSIX (a re-lock
can extend one side, punch a hole, or split into three), observed via
F_GETLK in fcntl_test. Plus: whence resolution for l_start
(SEEK_CUR/SEEK_END, negative past 0 clamps), negative l_len (to EOF),
and the test suite for locks.

## Shared anonymous mappings beyond one page of pointers
The shmem object's page array was a single one-page kmalloc block,
capping shared mappings at ~2MB; it now uses two-level pointer arrays
(SHMEM_MAX_PAGES 1<<20 = 4GB of shared pages), shmem_test extended
with a 600-page case that walks across directory pages.

## Blocked pipe I/O returns EINTR on signals
piperead/pipewrite checked signals only between slice sleeps; they
now return -EINTR (write: partial count) when a catchable, non-ignored
signal is pending. Stale "signaller cannot wake the sleeper" comments
corrected everywhere (proc_sendsignal_all_thread always called
thread_try_wakeup): sigwake_test proves ppoll, pipe read/write,
sigsuspend, sigtimedwait and F_SETLKW all wake under 3 seconds.

## Suite additions
itimer_test (REAL single-shot/interval/disarm, VIRTUAL burn, PROF
under kernel load), fcntl_test (conflict, GETLK report, split/merge,
whence, negative len, F_SETLKW blocking, release-on-close),
sigwake_test (7 direct-wakeup checks), tcp_test (50 variable-length
round-trips, half-close, EOF, EPIPE, accept4, EADDRINUSE,
ECONNREFUSED), udp_test (datagram boundaries, truncation, connected
send/recv, dead port, EMSGSIZE). run-regression.sh drives the suite
from an on-image /reg.sh (the serial input buffer drops queued lines
while a slow test still runs -- /udp_test once silently vanished) and
mhz retries up to 5 times in run-bench.sh.

# LoongArch port, batch 10-1 (`feat/loongarch`): build split + skeleton boot
Scope decision (user): kernel bring-up first, Linux-style arch layer,
per-batch commits with the riscv64 204-check regression green at every
step; the userland port (busybox/musl/glibc, regression suite,
lmbench) is a later batch.

## Build system
`ARCH=riscv` (default, full system) or `ARCH=loongarch` (skeleton):
per-arch toolchain inference, CFLAGS, QEMU binary/machine, FS image.
kernel.ld moved to arch/riscv/kernel.ld; kernel/Makefile filters
sources per arch. Toolchain inference hard-fails on a missing cross
gcc (a `$(shell exit 1)` only kills the subshell: the build silently
fell back to the HOST x86 gcc and died on -mabi=lp64d instead).
Debian ships only the versioned loongarch64-linux-gnu-gcc-14 (no
unversioned alias) -- the inference probes both. loongarch links
only arch/loongarch until the generic layer is arch-neutral
(b10-2..b10-4); GCC 14's LoongArch -mabi accepts lp64d/lp64s, NOT
plain lp64. -fno-asynchronous-unwind-tables: .eh_frame otherwise
collides with .data in the AT()-staged ld script. riscv path: same
kernel binary, 204-check regression green.

## Boot chain (QEMU 8.2 'virt', Loongson-3A5000/LS7A1000)
Machine map from dumpdtb: UART0 ns16550a @ 0x1fe001e0, RAM banks
0x0-0x10000000 + 0x90000000.., virtio-mmio platform bus @ 0x16000000,
extioi @ 0x10000000, flash @ 0x1d000000, fw_cfg @ 0x1e020000.
-kernel boots Linux-style: link vaddr 0x9000000001000000, ELF paddr
0x1000000 (RAM bank 0); the built-in boot blob enters the ELF entry
in DIRECT address mode (CRMD=0xa8: DA=1 PG=0, DATF/DATM=01).

## The QEMU 8.2 DMW trap (empirically established, costs a day)
- In DA=1 direct mode, vaddr -> paddr is identity masked to the
  physical-address width: the 0x9000 window tag TRUNCATES AWAY, so
  the whole 0x9000_0000_xxxx_xxxx window is transparent
  identity-physical. The skeleton runs in this mode.
- DA=0 + PG=0 ("mapped without paging, DMW windows only") DOES NOT
  WORK on QEMU 8.2: target/loongarch/cpu.h cpu_mmu_index() returns
  MMU_IDX_DA(4) for ANY PG=0, so tlb_helper.c's get_physical_address
  computes plv=0, `(plv & CSR_DMW[i])` is 0 for every window, and
  the access falls to the vaddr[63:48] sanity check -> ADEM
  ("Address error for Memory access"). A DMW-windowed kernel must
  run with CRMD PG=1 (page-table mode): DMW is consulted before the
  TLB there; that switch comes with the trap/refill machinery
  (b10-2/b10-4). entry.S preloads DMW1 = 0x9000000000000019 (window,
  coherent cached, PLV0|PLV3) for that switch.
- Debugging toolkit that cracked it: -d mmu (per-access
  tlb_fill verdicts), -d int (exception types), -d in_asm
  (executed blocks), monitor `info registers`, and CSR read-backs
  printed from the kernel itself (CSR numbers are instruction
  immediates -- no runtime-indexed csrrd; one static call per reg).

## Verification
Skeleton boots: banner, CPUID hart id, CSR dump (DMW1 readback
0x9000000000000019), then idle. riscv64 untouched: 204-check
regression green after the build split.

# LoongArch port, batch 10-2 (`feat/loongarch`): traps + timer + PG=1
Exception framework and the mode switch off the boot blob's direct
address mode.

- vectors.S: two page-aligned entry blobs (ld script ASSERTs one page
  each, riscv trampoline-style). eentry_vec (CSR EENTRY): full
  trapframe (gpr[32] + era + prmd + estat) on the kernel stack, C
  dispatch, ERA/PRMD restored from the frame (the handler may advance
  ERA past an ecall), ertn. tlbrefill_vec (CSR TLBRENTRY): stub
  reporting BADV and halting -- the real software refill is b10-4;
  with DMW1 covering every kernel access a refill means a bug.
  (Naming: trap.S collided with trap.c for the trap.o pattern rule --
  renamed vectors.S.)
- trap.c: ESTAT.IS dispatch (INT11 constant timer -> TICLR clear +
  tick; IPI unexpected), ESTAT.Ecode dispatch (SYSCALL placeholder
  advancing ERA until b10-3; anything else dumps era/estat/badv and
  halts). Timer: TCFG periodic from CPUCFG[4] (QEMU 100 MHz) at 10
  ticks/s + ECFG.LIE bit 11 -- the constant timer is a local CPU
  interrupt, no extioi routing needed.
- The switch: CRMD = DA=0 PG=1 PLV=0 IE=1 DATF/DATM=coherent. DMW1
  translates every kernel access (QEMU 8.2: DMW works only with PG=1,
  the b10-1 finding), so the kernel runs in page-table mode with zero
  expected TLB refills -- verified live.
- Verified end to end: kernel-mode ecall round-trips through the
  vector (Ecode 11 dispatched, ERA advanced, one report line); the
  timer heartbeats 10 ticks/s cleanly for minutes (idle 0 wakes on
  each tick).

# LoongArch port, batch 10-3 (`feat/loongarch`): scheduler + first user process
The bring-up milestone: one user process at PLV3 with software TLB
refill, Linux syscall ABI (write/exit), and an xv6-style scheduler
that reaps it and idles on the timer.

New pieces: initcode.S (flat user binary, .incbin'd at a linker
label), proc.c (bump page allocator, flat (va,pa) user map, software
refill walker tlb_fill, scheduler + trap dispatch), swtch.S
(callee-saved context switch), vectors.S gains a real tlbrefill_vec
(dedicated 288-byte stack, not the user stack) and a userret blob;
entry.S DMW1 becomes PLV0-only so user accesses must go through the
TLB.

Bugs that cost days, in the order they fell:

- kernel.ld LMA chain: `AT()` off SIZEOF() drifted from VMA by 0xd70,
  so .data landed at the wrong paddr and read as zeros. LMA must
  mirror VMA: `AT(ADDR(.sec) - 0x9000000000000000)`.
- Orphan `.got` landed after `PROVIDE(end)`; the bump allocator then
  zeroed it and every GOT-indirect reference turned to garbage.
  Fix: absorb `*(.got .got.*)` into .data before end.
- TLB CSR numbers were plain wrong (TLBRENTRY is 0x88, TLBRELO0/1
  0x8c/0x8d, TLBREHI 0x8e ... vs the TLBEHI/TLBELO0/1 0x11-0x13).
- The refill handler must switch $sp: pushing the C frame on the
  interrupted (user) stack faulted again inside the refill.
- Refill writes TLBREHI.PS itself (hardware preloads only VPPN);
  STLBPS=12 set once in trap_init. TLB entries G=1 to dodge ASID.
- Register map: $sp is r3 (slot 24), $tp r2, $s0 r23.
- eentry's user-path test masked PRMD with 0xc (PIE/PWE) instead of
  0x3 (PPLV): any kernel exception taken with IE=1 ran down the user
  path and loaded $sp from trap_ksp. Same wrong mask in the C
  dispatch's from_user. trap_ksp must be set before the first swtch.
- THE chase: the copy loop ran ~16.7M iterations (dst walked 240MB
  and ADEMed at the RAM edge) although len printed 73 twice. Root
  cause: `initcode_len = . - initcode_bin` makes an ABSOLUTE symbol;
  `(uint64)&initcode_len` through PCREL relaxation came back as
  DMW_BASE+73, not 73. Fix: make initcode_len a real address label
  and take the difference of the two labels' addresses.
- The bump allocator started at unaligned `end`: the "page" straddled
  two pages, so user VA 0 mapped to the page base while the blob sat
  at +0x3e0 (first fetch INE'd). Fix: round alloc_top up first.
- Interrupts died forever after the first user exit: exception entry
  clears IE and nobody re-enabled it. The scheduler now re-enables
  CRMD.IE each iteration; the initial user PRMD carries PIE=1 (0x7:
  PPLV=3 | PIE -- an earlier 0xd was silently PLV1).

Verified end to end: initcode prints "hello, user mode" via write(2),
exits 42, the scheduler reaps it, the timer heartbeats once a second
while idling. riscv64 untouched (all changes under arch/loongarch);
204-check regression green.

# LoongArch port, batch 10-4 (`feat/loongarch`): page tables + fork/exec/wait

## What landed
- vm.c: kalloc/kfree free-list over [PGROUNDUP(end), PHYSTOP),
  3-level page tables (uvmcreate/walkaddr/uvmmap/uvmfree/uvmcopy);
  PTE format mirrors sv39 (V/W/U), walkaddr returns a PA.
- proc.c: real lproc {pid, parent, chan, xstate, kstack, tf,
  pagetable, asid, ctx}; fork (eager copy, no COW), exec-lite
  (embedded initcode/prog2 table), wait4, getpid; sleep/wakeup;
  ASID per address space, scheduler rewrites CSR ASID on switch.
- syscalls (Linux loongarch numbers): write 64, exit 93, getpid 172,
  clone 220, execve 221, wait4 260.
- tlb_fill walks the page table; TLBELO now G=0 (entries must not
  match across address spaces sharing a VPPN).

## Traps hit (each cost a debugging round)
- _start multiply defined: blob sources (initcode.S/prog2.S) must be
  excluded from the kernel's ASM_SRC; they are .incbin fodder only.
- TLBELO PLV bits: 0x17 was PLV=1 (miscounted bit position); user
  needs 0x1f (V|D|PLV=3|MAT=1). Symptom: Page Privilege error loop,
  `-d mmu` shows ret 7.
- exec must `csr_write(ASID, p->asid)` IMMEDIATELY after assigning
  the new ASID: otherwise refill inserts entries tagged with the old
  ASID, and a stale old-address-space entry with the same VPPN
  answers the first fetch of the new image (the old page is already
  freed -> INE -> kill). fork'd children are safe (never ran).
- uvmfree forgot to free the leaf pages inside the L0 tables.
- THE BIG ONE (latent since b10-2, only fired by user-mode
  preemption): eentry_vec used $t0/$t1 as scratch BEFORE saving them
  ($t0 held the entry-time sp, $t1 the PPLV test). The interrupted
  context's real $t0/$t1 were never saved; ertn restored garbage
  (kernel traps even restored $t1 as plain 0). Every earlier demo
  survived only because user code re-initialised $t0 after each
  syscall. First victim: a timer tick landing inside kfree's
  poison loop (which keeps its walk pointer in $t0, end in $t1)
  corrupted them and the kernel ADEMed on a store to address 0.
  tlbrefill_vec had the same hole for $t0. Fix: park the originals
  in the architecture's scratch CSRs -- SAVE0/1 (0x30/0x31) for
  eentry, TLBRSAVE (0x8b, the spec's dedicated refill scratch) in the
  refill vector -- before any other use. The stash window touches
  only CSRs and DMW kernel data, so it cannot itself fault.
- TCFG period is 4x the intended one on QEMU 8.2: its constant
  timer computes the deadline from raw TCFG & ~3 (which still
  contains the <<2 field shift), not from the InitVal field value.
  init = freq / (HZ * 4) to actually get HZ. (Verified: 12s of idle
  -> 110+ ticks at the corrected rate.)
- Timer preemption smoke test must actually span ticks: a 200M-
  iteration TCG spin (~0.4s) can finish entirely inside one 400ms
  tick period and prove nothing. Spin 2G, then read the TICK debug:
  esp=0x2000 prmd=0x7 era=<spin loop> -- preemption + yield +
  reschedule + resume round-trips, child still exits(7) and reaps.

## Shared-build-dir footgun (regression procedure)
build/kernel/kernel is reused across ARCHes: `rm build/kernel/kernel`
before rebuilding the other arch, or the regression boots a
LoongArch ELF as riscv and every marker check fails.

## Verification
init: fork + exec + wait demo -> child execs prog2 ("hello from
exec", exit 7) -> parent wait4 reaps ("reaped pid 2, status 7") ->
init exits -> idle heartbeat at 10Hz. User-mode timer preemption
verified (see smoke test above). riscv64 untouched; 204-check green.

# LoongArch port, batch 10-5a (`feat/loongarch`): the arch header layer

First slice of the arch-neutralisation (b10-5): the generic tree no
longer includes riscv.h / sbi.h.

- Top Makefile CFLAGS_ARCH now defines ARCH_RISCV / ARCH_LOONGARCH;
  kernel/include/arch.h routes to include/arch/{riscv,loongarch}.h
  and declares the arch-operations API (arch_shutdown, arch_reboot,
  arch_hart_status/start, arch_timer_setnext).
- git mv: include/riscv.h -> include/arch/riscv.h;
  include/sbi.h -> arch/riscv/sbi.h (SBI is riscv firmware, the
  generic tree must not see it); arch/loongarch/loongarch.h ->
  include/arch/loongarch.h (grew the arch-neutral surface: page
  geometry, PTE format -- the port's own V/W/U bit layout at 0/1/2,
  not sv39's -- PX/PTE2PA/PA2PTE, MAXVA).
- init/start.c (M-mode riscv boot) moved to arch/riscv/start.c.
- Generic call sites: 26 files riscv.h -> arch.h; sbi_shutdown ->
  arch_shutdown (printf.c, sysother.c); the SRST reboot sbi_call ->
  arch_reboot; sbi_hart_get_status/start -> arch_hart_status/start
  (main.c SMP); set_next_trigger() (an sbi.h inline!) ->
  arch_timer_setnext(). New shims: arch/riscv/fw.c (over SBI) and
  arch/loongarch/fw.c (halt/idle stubs until the PM controller and
  SMP mailboxes land).
- Traps: the moved loongarch.h had NO whole-file include guard
  (only the __ASSEMBLER__ block), so memlayout.h's new include of
  it double-defined csr_read/csr_write. Also removed the duplicate
  PGSIZE/PGROUND*/PTE_* macros from arch/loongarch/{vm.c,
  memlayout.h} (now inherited from the arch header). Stale .d
  files referencing include/riscv.h block the build after the move:
  rm -rf build/kernel once.

NOTE the shared-build-dir rule (see b10-4): switching ARCH still
requires removing build/kernel first.

Verification: riscv 204-check green; loongarch kernel builds and
boots the b10-4 fork/exec/wait demo unchanged.

# LoongArch port, batch 10-5b (`feat/loongarch`): the vm layer

Second slice of the arch-neutralisation: the sv39 implementation
moved out of the generic tree; both arches now implement the same
include/vm.h interface.

- git mv kernel/mm/vm.c -> kernel/arch/riscv/vm.c, unchanged (it is
  the riscv implementation: kernel page table + sv39 walk + the
  copyin/copyout/copyinstr with lazy-fault materialisation).
- include/vm.h grew the interface CONTRACTS (it already had the
  decls): PTE flag bit positions are per arch; walkaddr returns a
  KERNEL-dereferenceable address (identity PA on riscv, DMW-tagged
  VA on loongarch) so copyin/out work unchanged on both; kvm* are
  the kernel-mapping ops (real on riscv, no-ops on loongarch's DMW
  window); the thread helpers stay riscv-side until the loongarch
  threads batch.
- arch/loongarch/vm.c rewritten to the same names: walk, mappages
  (replacing the 3-arg uvmmap), uvmunmap, uvmfirst, uvmalloc,
  uvmdealloc, uvmfree(pt, sz) (was uvmfree(pt)), uvmcopy(old,new,sz)
  (was uvmcopy(old) returning a table), uvmclear, copyin/out/instr
  (byte-wise copybytes; NO lazy-fault materialisation yet -- the
  port maps eagerly until the generic mmap layer links in).
  - freetables is level-counted, NOT flag-based like riscv's
    freewalk: a read-only loongarch leaf is V|U and carries none of
    R|W|X, so the riscv non-leaf test would misclassify it.
  - walkaddr now also checks PTE_U (riscv parity).
- proc.c call sites updated (mappages with explicit PTE_W|PTE_U,
  teardown as uvmfree(pt, 2*PGSIZE), fork via uvmcreate +
  uvmcopy(old,new,2*PGSIZE)).
- Still NO invtlb on loongarch: pages are only unmapped at address
  space teardown and every space gets a fresh ASID, so stale entries
  are unreachable. invtlb lands with the unmap/COW batch.
- mm/ keeps kalloc.c + mmap.c. kalloc.c still reads PHYSTOP/end
  from include/memlayout.h -- the riscv memory layout leaked into
  the generic allocator; that is b10-5c's problem.

Verification: riscv 204-check green; loongarch builds and runs the
fork/exec/wait demo through the new interface (kernel grew to
~111K with the full vm surface compiled in).

# LoongArch port, batch 10-5c (`feat/loongarch`): trap layer + arch runtime API

Third slice of the arch-neutralisation.

- git mv kernel/trap/trap.c -> arch/riscv/trap.c (whole file:
  usertrap/kerneltrap/devintr/usertrapret are sv39/PLIC-specific);
  the generic kernel/ tree has no trap/ dir left. loongarch's trap
  dispatch (loongarch_trap) still lives in the port proc.c until
  b10-6 folds the port into arch/loongarch/trap.c.
- arch API on both arches (include/arch.h contract):
  - intr_on/off/get -- already on riscv; loongarch got them as
    CRMD.IE (bit 2) inlines. (Delivery still also needs
    ESTAT.IS & ECFG.LIE, which trap_init arms.)
  - arch_cpu_id() -- tp/hartid on riscv, CSR CPUID (0x20) on
    loongarch; proc.c's cpuid() uses it.
  - arch_clock() + ARCH_CLOCK_FREQ -- time CSR on riscv (12.5MHz
    CLINT, preserving the value the existing time math assumed;
    QEMU's actual timebase may be 10MHz -- a pre-existing 25% wall
    clock skew worth re-checking someday), rdtime.d on loongarch
    (100MHz constant timer, smoke-verified ADVANCING at boot).
    timer.h FREQUENCY now derives from ARCH_CLOCK_FREQ instead of
    hard-coding the CLINT.
  - PHYSTOP moved out of include/memlayout.h (riscv) and
    arch/loongarch/memlayout.h into the arch headers: mm/kalloc.c
    no longer includes any platform memlayout.
- Generic call-site cleanup: sysother.c r_time()/rdtime() ->
  arch_clock(); its memlayout.h include only fed commented-out
  code; proc.c r_tp() -> arch_cpu_id().
- Ordering trap: the new arch/loongarch.h inlines reference CSR
  numbers defined LATER in that file -- they live at the bottom now
  (csr_read/csr_write stay on top).
- STILL riscv-bound in the generic tree (b10-5d/b10-6): proc.c/
  thread.c's KSTACK/TRAMPOLINE/THREAD_TRAPFRAME model (kernel
  stacks mapped into each user page table), main.c's plicinit/
  plicinithart, virtio_disk.c's riscv MMIO addresses, and
  include/memlayout.h itself (platform map).

Verification: riscv 204-check green; loongarch builds, boots, and
runs the fork/exec/wait demo (kernel ~111K, +rdtime.d smoke
removed after it passed).

# LoongArch port, batch 10-5d (`feat/loongarch`): device layer + remaining platform leaks

Fourth slice of the arch-neutralisation; closes out b10-5.

- VIRTIO0 (the virtio-mmio transport base) moved from
  include/memlayout.h into the arch headers, in kernel-
  dereferenceable form: identity-mapped 0x10001000 on riscv;
  DMW-tagged platform bus 0x16000000 on loongarch. The generic
  fs/virtio_disk.c driver now compiles unchanged on both arches.
  VIRTIO0_IRQ stays in memlayout.h: only the riscv PLIC glue uses
  it (the loongarch extioi plumbing is b10-7).
- arch.h documents the LINK-TIME DEVICE CONTRACT: the generic boot
  (main.c) calls consoleinit/trapinit/trapinithart/plicinit/
  plicinithart by name and each arch links its own implementations
  (riscv already has them; loongarch grows them in b10-6+).
- The syscall ABI needs NO per-arch work: scripts/sysgen.sh
  generates the numbers from one shared syscall.tbl for kernel and
  userland alike (the loongarch port's hand-coded numbers -- write
  64, exit 93, getpid 172, clone 220, execve 221, wait4 260 --
  already match it).
- Dead memlayout.h includes dropped from 10 generic files; two
  came back labelled: sysproc.c needs BRKTOP (brk ceiling) and
  signal.c needs SIGRETURN (signal-trampoline user VA) -- both
  belong to the riscv KSTACK/TRAMPOLINE thread model that is THE
  remaining blocker, owned by b10-6:
  - proc.c/thread.c: KSTACK/THREAD_TRAPFRAME/TRAMPOLINE (kernel
    stacks + trapframes mapped into each user page table)
  - include/memlayout.h itself (the riscv platform map)
  - main.c's boot order assumes that model (userinit vs
    thread_scheduler)

Verification: riscv 204-check green; loongarch builds and runs the
fork/exec/wait demo.

# LoongArch port, batch 10-6a (`feat/loongarch`): the thread-model abstraction

The last structural blocker: the riscv KSTACK/TRAMPOLINE/
THREAD_TRAPFRAME thread model embedded in the generic proc/thread
layer. Everything below is link-time per arch (include/
arch_thread.h), like the device contract:

- arch_thread_kstack / ctx_setup: riscv runs every tcb on its
  static pre-mapped KSTACK window (sp = kstack + KSTACK_PAGE pages);
  loongarch kallocs a kstack page per tcb (pool-owned for the
  tcb's life -- freeing the stack a dying thread still runs on
  would need deferred reclamation; revisit with SMP).
- arch_thread_tf_alloc / tf_free / tf_move: riscv maps a per-thread
  trapframe page into a user-VA window (the presence-scan and
  EAGAIN-slot logic moved verbatim to arch/riscv/thread_arch.c);
  loongarch's trapframe sits frozen at the kstack top (the frame
  eentry builds lands exactly there -- trap_ksp).
- arch_proc_pt_map / pt_unmap: riscv maps TRAMPOLINE + SIGRETURN
  into every process page table; loongarch maps nothing (the DMW
  kernel image is the trap vector).
- thread_mapstacks moved from proc.c into arch/riscv/vm.c (only
  kvmmake calls it). transfer_trapframe is now a thin wrapper over
  arch_thread_tf_move (its unmap_old param was always 0 -- gone).
- SIGRETURN moved from include/memlayout.h into the arch headers
  (riscv: below TRAMPOLINE; loongarch: a placeholder VA until the
  signals batch lands its sigret blob).

The arch STRUCTS moved too: struct trapframe (include/trapframe.h
is now a router to the arch header) and struct context (out of
thread.h). The loongarch trapframe overlays ABI register names
(a0-a7/sp/ra/tp/...) on the raw gpr[] slots and aliases epc to era,
with slot offsets frozen (vectors.S hardcodes gpr[3]@24, era@256,
prmd@264, estat@272); the riscv struct context keeps f[32]+fcsr at
the swtch.S-hardcoded offsets (f[0]@112, fcsr@368). Generic code
touches only the arch-neutral fields (epc/sp/ra/tp/a0-a7 of the
trapframe; ra/sp of the context).

Remaining riscv-bound in the generic tree (all link-time or
labelled): main.c's plicinit/plicinithart (device contract),
sysproc.c's BRKTOP (brk ceiling -- one call site, moves when
loongarch grows brk), and include/memlayout.h itself (the riscv
platform map, now included only by riscv code + sysproc.c).

Verification: riscv 204-check green (the whole FP-context/
trampoline/fork/exec/signals stack rides on these structs);
loongarch builds with the shared structs and runs the
fork/exec/wait demo unchanged.

# LoongArch port, batch 10-6b (`feat/loongarch`): the generic tree links

The loongarch port tree now builds the FULL generic kernel (the
same fs/ipc/mm/proc/syscall/init/lib tree riscv builds) plus its
arch/loongarch layer. The port's bringup.c/proc.c/prog2.S scaffolds
are gone; entry.S branches into the generic main(). What it took:

- kernel/time.c (new): ticks/tickslock/clockintr/get_ticksnow +
  timeinit() moved out of the riscv trap.c (both arches share the
  tick/timeout/itimer core); main.c calls timeinit() and (from the
  old riscv trapinit) ppollinit(). The riscv trap.c shrank to the
  pure trap surface.
- console: kernel/lib/console.c is now generic (git-mv from arch/
  riscv); uartinit/uartputc/uartputc_sync are link-time arch
  surface. loongarch's uart grew uartputc (= the sync path) and
  renamed uart_init to uartinit.
- initcode: embedded by arch .S instead of a generated C header
  (kernel/arch/riscv/initcode.S .incbins the user blob; the
  loongarch initcode.S exports initcode/initcode_len the same
  way). include/initcode.h (a gitignored build artifact) is gone;
  userinit in proc.c uses plain externs. The loongarch initcode
  itself now walks the REAL syscall ABI (dev/dup/write/getpid/
  clone/kill/wait4/exit) with the child's execve expected to fail
  (no fs yet) -- the generic syscall layer runs to spec on
  loongarch.
- the port vm.c allocator is deleted (mm/kalloc.c owns PHYSTOP
  memory; PHYSTOP is the DMW-tagged 0x9000000000000000|0x10000000
  so freerange comparisons line up with end). tlb_fill/
  refill_stack moved into the port vm.c (resolving user VAs
  through myproc()->mm.pagetable); kernel.ld exports
  __bss_start/__bss_end; entry.S runs `bl main` on a 4-page boot
  stack; swtch.S carries an fpu_save stub (no user FP context
  yet).

Three bugs surfaced once the generic tree actually booted:

1. THE VIRTIO PROBE ADEMs ON LOONGARCH. QEMU 8.2's loongarch
   virt REJECTS reads some MMIO regions dislike (an empty
   platform-bus slot at 0x16000000 rejects everything; the pch_pic
   wants 4-byte+ reads) and turns the rejection into an ADEM
   exception with BADV=0 -- `-d guest_errors` prints "Invalid
   read ... region '(null)', reason: rejected". riscv instead
   returns 0 for unassigned reads. So probing for a disk is an
   arch decision now: arch_virtio_disk_expected() (arch.h
   contract; riscv yes, loongarch not until the block-device
   batch wires virtio-mmio + extioi) gates the probe in
   virtio_disk_init.
2. THE TRAP DISPATCH ORDER. ESTAT.IS (pending interrupts) can sit
   set ALONGSIDE an exception ECODE -- dispatching on
   `estat & ESTAT_IS_TIMER` first sends every exception with a
   pending timer into the timer branch (era never advances:
   infinite loop). loongarch_trap now dispatches ecode==0
   (interrupt) FIRST, exceptions by ecode after.
3. myproc() AT TRAP ENTRY IS A NULL DEREF. A trap in scheduler/
   main context (c->thread == NULL) dereferenced 0x30 and PIL-
   stormed into a tlb_fill loop. p/t are now computed lazily
   (mythread() is NULL-safe; myproc() only when from_user or a
   thread really runs).

And two classic bringup bugs found by the boot itself:

- the first user PC was a pushed sp value: arch_thread_ctx_setup
  set context.sp to the kstack TOP, so thread_forkret's C prologue
  ran right over the frozen trapframe (tf->era@kstack+PGSIZE-32
  lives INSIDE that first frame). sp starts below the frame now
  (kstack + PGSIZE - 288).
- do_clone's trapframe copy came out as LSX xvld (gcc vectorized
  the 288-byte struct copy) and trapped ASXD -- the kernel runs
  with EUEN.SXE/ASXE off and saves no user vector state. CFLAGS
  _ARCH (loongarch) carries -mno-lsx -mno-lasx (lp64s would also
  work but the sysroot has no lp64s stubs; verified struct copies
  stay on plain ld.d/st.d).

Plus a latent riscv bug the restored probe exposed: the virtio
probe demanded MMIO version 2 while the driver body speaks the
LEGACY register layout (QueueNum@0x30, QueuePFN@0x40) -- and QEMU
exposes version 1 (monitor: xp/4wx 0x10001000 -> magic "virt",
version 0x1, id 2, vendor 0x554d4551). The probe checks version 1
now (a v2 device must be REJECTED, not driven with legacy
offsets); the old probe had been deleted for exactly this failure
and the no-disk boot never noticed.

Verification: riscv 204-check green (the fs/initcode/console/time
moves ride on every one of them); loongarch boots the generic
kernel, initcode forks/waits/reaps through the real syscall ABI
(disk-less: virtio gated off, ext4 mount fails cleanly, initcode
reports and exits, panic: init exiting -- the expected end state
for a disk-less boot).

# LoongArch port, batch 10-7 (`feat/loongarch`): the external IRQ tree + console input

First finding kills the original batch plan: QEMU's loongarch virt
has NO attachable virtio-mmio device. The 0x16000000 platform bus
looks like riscv's virtio-mmio bus but nothing can ever land there:
sysbus devices are not user-creatable ("-device virtio-mmio:
Parameter 'driver' expects a pluggable device type", verified
against the 8.2 and 9.2 machine code), and the board docs list
storage under PCI/PCIe only. So arch_virtio_disk_expected() stays 0
forever on this board (the empty slot REJECTS reads into ADEM,
b10-6b) and the disk comes with a virtio-pci transport batch
instead. The extioi/pch_pic interrupt tree that batch was going to
need is exactly what this batch builds and proves:

- plicinit (trap.c) drives the QEMU 8.2 tree: device -> pch_pic
  (MMIO 0x10000000, 32 lines) -> extioi (per-cpu IOCSR 0x1400+,
  256 lines) -> ESTAT.IS bit 2 (extioi's default ipmap routes every
  group to pin 0, QEMU wires extioi pin n to cpu gpio n+2).
  Three setup facts from the QEMU sources (hw/intc/):
  1. pch_pic INT_MASK RESETS TO ALL-MASKED -- unmask before
     anything can raise;
  2. pch_pic line n reaches extioi line HTMSI_VEC[n], default 0
     (every line would land on extioi 0) -- program the identity;
  3. extioi ENABLE gates per-line: enable exactly what is
     dispatched (line 2 = the 16550; the gpex INTx lines 16-19 wait
     for the PCI batch).
- trapinithart adds ECFG.LIE bit 2; loongarch_extintr (dispatched
  before the timer/IPI checks in the ecode==0 branch) reads the
  per-cpu extioi COREISR, runs the handler per pending line, then
  write-1-clears it -- the handler first, ack second, matching
  riscv's devintr/plic_complete order.
- uart.c grows uartgetc/uartintr and IER RX-enable: console INPUT
  now works (the shared console layer's echo runs in IRQ context,
  consoleread sleeps/wakes through the generic thread layer).
  Verified with 5 read/write round trips through the real syscall
  ABI (each line echoed once by consoleintr, once by the write).
- arch_kva_to_pa (arch.h contract): DMA descriptors and the legacy
  QUEUE_PFN carry PHYSICAL addresses. Writing kernel VAs "worked"
  on riscv only because QEMU riscv maps RAM at exactly the kernel's
  link base (VA == PA); loongarch strips the DMW1 tag. riscv is the
  identity by construction, and now by documentation.

Two initcode bugs the interactive test flushed out:

- the .dword length table assembled UNALIGNED (initname's 5-byte
  .asciz shifted everything by one): .balign 8 before it. QEMU's
  la464 happens to tolerate unaligned ld.d, but the layout was
  fragile garbage.
- the child's user sp came out as msg1's address (0x118): the
  clone() call left $a1 holding the PREVIOUS syscall's leftover
  (write's msg1 pointer), which do_clone took as its stack
  argument and wrote into the child's trapframe. Every earlier
  demo missed it because the child never touched its stack; the
  first stack read then landed in the guard page and faulted.
  LoongArch syscalls do NOT clear argument registers -- initcode
  now zeroes a0/a1 before clone and documents the rule. (The
  kernel side is correct: `if(stack) tf->sp = stack` did exactly
  what the ABI told it to.)

Verification: riscv 204-check green (the kva->pa contract and
probe ride on every fs test); loongarch boots disk-less with the
full interrupt tree live, initcode's child exercises
open/fail/reap through the generic syscall layer, and interactive
read/write round trips drive consoleintr/consoleread through the
extioi path.

# LoongArch port, batch 10-8 (`feat/loongarch`): virtio-pci block device

## What landed
- arch.h: the disk transport contract -- `arch_virtio_init()` (find
  and ready the transport; replaced the boolean
  arch_virtio_disk_expected probe gate), `vt_r8/16/32` +
  `vt_w8/16/32` (register access by VT_* number, width owned by the
  transport), `vt_queue_size(want)` (queue-size settlement: mmio
  legacy takes the ask capped by the device max, pci legacy is
  fixed/read-only) and `vt_isr_ack()`. arch_kva_to_pa stays.
- arch/riscv/virtio.c: the mmio transport (moved out of the driver):
  magic/version-1/device-id probe, 32-bit register map,
  read-INTERRUPT_STATUS/write-INTERRUPT_ACK isr clear.
- arch/loongarch/pci.c: the pci transport. QEMU's loongarch virt has
  no attachable virtio-mmio (b10-7), so storage is PCI -- and with
  no firmware the kernel must do its own ECAM scan + BAR assignment:
  scan bus 0 for the transitional device (1af4:1001), size BAR0
  (write-ones probe), assign the port range at the board's I/O
  window (CPU VA 0x18004000 == port 0x4000), set COMMAND IO|MASTER.
  The legacy pci register map (HOST_FEATURES 0x00 ... ISR 0x13
  read-to-clear) implements vt_*; GUEST_PAGESZ writes are ignored
  (pci legacy is fixed 4K); QUEUE_NUM is read-only (device-fixed
  256) so vt_queue_size just returns it.
- fs/virtio_disk.c: rewritten onto the transport contract. The
  virtqueue is now sized by what vt_queue_size RETURNS (mmio 32,
  pci 256): legacy layout (desc, then avail, then used
  page-aligned) computed from qsize; bookkeeping arrays capped at
  VQ_MAX 256. The queue stays one physically contiguous region (a
  static 3-page array: legacy QUEUE_PFN is a single 32-bit frame
  number, and every descriptor address is physical via
  arch_kva_to_pa).
- arch/loongarch/trap.c + loongarch.h: extioi lines 16-19 (the
  gpex host's INTx A-D after the standard slot swizzle) enabled and
  dispatched to virtio_disk_intr.
- Makefile: loongarch QEMU args -- virtio-blk-pci-transitional +
  -net none (keeps the disk at slot 1 INTA); the drive attach moved
  to the common QEMUOPTS (riscv unchanged).

## Traps hit
- QEMU 8.2 has no force-legacy property any more (removed); the
  transitional device simply exposes both BAR0 (legacy I/O window)
  and BAR4 (modern), and the guest picks. Our driver speaks legacy
  (BAR0) -- that's what version 1 on the mmio side meant too.
- legacy pci QUEUE_NUM is READ-ONLY (the queue size is the
  device's, default 256) -- the mmio legacy register of the same
  name is writable. Same name, different semantics: the
  vt_queue_size contract absorbs the difference, and the driver
  must lay out the virtqueue for the RETURNED size, not its ask.
- The 3-page virtqueue: qsize 256 needs desc page 0, avail page 1,
  used page 2 (used_off = PGROUNDUP(4096 + 4 + 512) = 8192) --
  2 pages were only enough for qsize <= 128.
- initcode's open path string was "init" (relative), written in
  b10-7 when no disk existed to test against: generic_open resolved
  it against the (empty) cwd and returned ENOENT before any I/O.
  Symptom spotted via TEMP prints: mount "succeeded" with zero
  directory reads. Fix: "/init".
- vfs_mount is a bookkeeping stub (registers the mount point, no
  I/O): install_rootfs "succeeds" without touching the disk, so the
  FIRST real disk access in a boot is the first open() -- do not
  read mount success as "disk works".

## Verification
riscv 204-check regression green (transport rewrite is behavior-
preserving there: same register sequence, same 32-entry ask).
loongarch boots with the disk: ext4 mounts, journal replays (a
write lands during mount), initcode's child walks open/read
through the full generic stack (ext4 -> bio/bdev batch -> virtio
queue -> extioi IRQ completion) and prints "read /init via
ext4+virtio: ELF magic OK"; the image's riscv init then execs
garbage and faults, so "panic: init exiting" is the expected
terminal state.

# LoongArch port, batch 11 (`feat/loongarch`): the user land

## What landed
- the user tree builds for loongarch: sysgen.sh emits two syscall
  stub generators (usys.pl riscv `li a7/ecall`, new usys-la.pl
  `li.d $a7/syscall 0`) from the shared scripts/syscall.tbl (numbers
  follow the Linux loongarch ABI); user/Makefile picks USYSSRC by
  arch; user.ld dropped OUTPUT_ARCH. Two pre-existing bugs fixed on
  the way: `%.prog: %.o` matched stale .o files lying in the source
  tree (silently linking ancient code on riscv, wrong-format objects
  on loongarch -- now `$(BUILD_DIR)/%.o`, stale .o/.d deleted), and
  initcode.S gets per-arch march flags.
- kernel/arch/loongarch/initcode.S is a .incbin of
  build/user/initcode (same construction as riscv's), replacing the
  b10-6 .bin flatten mechanism (vectors.S/kernel/Makefile updated);
  the top-level Makefile builds kernel+user for loongarch (the
  kernel link embeds the blob).
- busybox 1.36.1 static cross-build (scripts/busybox-loong64-static,
  2.1MB): defconfig + CONFIG_STATIC + CONFIG_EXTRA_LDFLAGS
  "-Wl,-Ttext-segment=0x100000". The low base sidesteps glibc's
  default 0x120000000 load address, which this kernel's
  uvmalloc-from-sz exec can't serve (4.6GB of filling from 0; the
  "hole" semantics are a separate batch).
- scripts/mkimg-loongarch.sh: builds sdcard-loong.img from the
  pristine riscv image -- replaces /musl/busybox + /glibc/busybox
  and re-seats all ~90 /bin applets as hardlinks to one
  /bin/busybox (multicall dispatch on argv[0]; hardlinks share the
  inode so the image grows by one binary). TRAP: debugfs's plain
  `ls` prints a multi-column grid -- parsing names out of it with
  awk $NF silently dropped most entries (ls/poweroff stayed riscv
  binaries, exec'd as garbage); `ls -p` prints one record per line.
- sys_clone parses the 4th/5th clone args per arch
  (arch.h ARCH_CLONE_A3_IS_TLS): Linux's riscv ABI is
  CLONE_BACKWARDS_3 (tls in a3, child_tid in a4), loongarch uses
  the generic order (child_tid a3, tls a4). glibc-loongarch's
  posix_spawn passed CLONE_CHILD_SETTID's ctid in a3; parsed as tls
  it zeroed ctid and the SETTID copyout failed with "clone: bad
  path".
- CLONE_VM|CLONE_VFORK (posix_spawn, vfork(2)) is served as a plain
  fork (proc.c): the glibc __spawnix child trampoline only does
  fd/sigmask setup + execve on its own stack, all of which a copy
  provides verbatim; a real vfork() caller is limited to
  execve/_exit by contract. No parent suspension needed (nothing
  shared to race on). CLONE_VM alone (real mm sharing) stays
  rejected until mm refcounting.
- sigret.S: the rt_sigreturn trampoline page, mapped at SIGRETURN in
  every pagetable (arch_proc_pt_map, riscv-style). Without it the
  first signal handler return jumped to the unmapped placeholder VA
  (fetch fault, ecode 3, MAXVA-2*PGSIZE) and killed the process --
  busybox ash died on the first child exit (SIGCHLD handler return).
- sys_statx (new syscall 291): glibc-loongarch routes stat/lstat/
  fstatat/fstat (AT_EMPTY_PATH) through statx -- the arch has no
  legacy stat numbers. ENOSYS made every bare command fail with
  "Function not implemented" (the shell's PATH search stats each
  candidate). Implementation: kstat via the existing fstatat/
  generic_fstat machinery (device files synthesized like sys_fstat),
  converted to the 256-byte uapi struct statx (kernel/include/
  stat.h), stx_mask = STATX_BASIC_STATS.
- exec validates ELF e_machine against arch.h ARCH_ELF_MACHINE
  (EM_RISCV 243 / EM_LOONGARCH 258): the shared image skeleton
  carries the other arch's applets; without the check a riscv
  busybox loaded "fine" and executed as loongarch instructions
  (first trap: ecode 13, break).
- arch_shutdown/arch_reboot (fw.c): the QEMU virt ACPI GED
  register block at 0x100e001c (event-select 0x100e0000 + 4 +
  mem-hotplug 24): write 0x34 to SLEEP_CTL (SLP_EN | SLP_TYP=S5) --
  guest poweroff; write 0x42 to +2 -- guest reset. MMIO goes
  through KERNEL_VA (the DMW1 tag) like the virtio BARs; the raw
  VA faulted ("unexpected kernel exception", badv = the register).
  busybox poweroff -f now turns the machine off (QEMU exits 0).

## Traps hit
- create_proc's alloc_thread failure path leaked p->lock:
  allocproc returns with p->lock held, freeproc doesn't drop it
  (caller contract), and create_proc just `freeproc(p); return 0`.
  The failed fork then returned to userspace holding a spinlock;
  noff stayed 2 forever and the next thread_exit hit
  "panic: sched t locks" (noff=2 into thread_sched). Every do_clone
  failure site pairs freeproc with release(&np->lock) --
  create_proc's internal path was the one missing it.
- kstack_alloc_contig (64 contiguous pages) starved on the SECOND
  fork: every allocation returns its 16 slop pages to the freelist
  HEAD, so a later allocation's 80-page sample hit mostly previous
  slop runs (16 pages each) and found no contiguous 64-run -- with
  ~60k pages free. EAGAIN from fork, "can't fork: Resource
  temporarily unavailable". Fix: a boot-time pool of NTHREADS
  stacks allocated once from the pristine freelist and recycled in
  arch_thread_tf_free (recycling a dying thread's stack is
  single-CPU safe: the stack is only written again when the new
  owning thread first runs, after the dying one swtch'd away;
  revisit with SMP). This also bounds the old design's
  never-freed-stack reservation.
- glibc-loongarch stat == statx (no legacy numbers): any tool that
  stats paths needs 291; faccessat alone is not enough.
- stat.h edits landed after the file's #endif (double include ->
  redefinition errors): when appending to a guarded header, append
  INSIDE the guard.

## Verification
riscv 204-check regression green. loongarch boots init ->
fork+execve glibc busybox ash -> interactive shell: builtins (echo,
redirection, $?), a 10-iteration fork/exec/exit loop, bare-command
PATH dispatch (ls /, cat /hello.txt, uname -a) and poweroff -f (QEMU
exits 0). All b11 TEMP instrumentation removed.

# LoongArch port, batch 12 (`feat/loongarch`): sparse exec (holes) + the walk() leak

## What landed
- exec loads PT_LOAD segments SPARSELY (fs/exec.c): uvmalloc maps
  only the segment's own pages [lo, segend), never the gap below.
  The old from=sz filled [sz, segend) whole -- fine for low-base
  images, but a glibc binary's first PT_LOAD sits at the default
  base 0x120000000: filling meant uvmalloc'ing 4.6GB of page
  tables and zero pages (busybox needed a -Ttext-segment=0x100000
  rebuild to dodge it). The interpreter's segments load sparse too.
  p->sz now means "image top" (highest mapped page incl. stack),
  not "[0, sz) is fully mapped". scripts/busybox-loong64-static
  is the DEFAULT-BASE build now.
- uvmunmap/uvmcopy tolerate holes on BOTH arches (skip
  unmapped pages): riscv's uvmunmap paniced ("walk"/"not mapped")
  and both arches' uvmcopy failed on the first gap; every [0, sz)
  walker (fork's uvmcopy, exit's uvmfree) now skips holes.
- walk() short-circuits BEFORE kalloc (loongarch vm.c): the old
  order kalloc'd unconditionally then returned 0 for alloc==0,
  LEAKING the page. Invisible with compact images; a sparse 4.9GB
  [0, sz) walk burned the whole freelist on the first fork
  ("can't fork: Operation not permitted" -- freepages 56340 -> 0
  inside one clone) and every later kalloc failed.

## Traps hit
- a probe walk allocating: symptom was page exhaustion with NO
  page visibly mapped in the holes (uvmcopy HOLE-MAPPED probes
  found nothing). The leak hid inside walk(), one page per probed
  hole page -- 1.2M probes per fork. riscv's walk already had the
  correct short-circuit order; loongarch's rewrite dropped it.
- testing the default base needs the right IMAGE: an earlier
  "default-base" run silently used the low-base busybox because
  mkimg copies from scripts/busybox-loong64-static, which had not
  been swapped yet.
- busybox ash runs true/false/echo as NOFORK applets in-process
  (no fork, no exec) -- they are useless as exec-path tests; use
  cat/ls/uname to force fork+execve.

## Verification
riscv 204-check regression green. loongarch with a DEFAULT-BASE
(0x120000000) glibc busybox: 10x and 30x fork/exec/exit loops
(~0.5s/iteration incl. two full 4.9GB [0, sz) walks), bare ls/cat/
uname, poweroff -f (QEMU exits 0).

## Candidates
- [0, sz) walks are page-granular: a segment-skip walker (skip a
  whole 1GB L1 span when the mid-table is absent) would cut the
  4.9GB teardown/copy cost; the walk() fix already makes them
  correct.

# b13: the mount batch (multi-disk mount(2))

## What was done
Full chain for mounting a second virtio disk at runtime, per the
unit-parameterized design decided earlier this batch:
- transport: arch_virtio_init(unit) + vt_select(unit) in arch.h;
  riscv virtio.c grew a mmio-base window (VIRTIO_MMIO_STRIDE 0x1000)
  and trap.c/plic.c route + enable all 8 virtio lines
  (0xff << VIRTIO0_IRQ); loongarch pci.c keeps vt_bases[4]
  (VT_BAR_STRIDE 0x100 from port 0x4000), scanning for the unit-th
  1af4:1001 device (extioi 16-19 already fan into virtio_disk_intr).
- driver: virtio_disk.c holds disks[VIRTIO_MAX_UNITS=4] +
  disk_present[]; every helper takes struct disk *d; rw_multiple
  derives the unit from bufs[0]->dev and vt_select()s under
  d->vdisk_lock; virtio_disk_intr walks all present units.
  virtio_disk_init is idempotent (present check first -- a second
  mount(2) of the same disk must not reconfigure a live queue).
- blockdev: blockdevs[BLOCKDEV_MAX_UNITS=4] with a shared iface
  (ph_refctr counts live mounts); bread/bwrite use dev =
  ROOTDEV + unit; ext4_blockdev_get(unit); BLOCKDEV_MAX_UNITS
  moved to blockdev.h.
- ext4: ext4_mount_unit(unit, mount_point) (device_register, mount,
  locks, recover, journal, cache write-back) with a per-unit mount
  guard + name record; ext4_umount_unit is the only sanctioned
  teardown (journal stop, cache flush, ext4_umount, record clear).
  ext4_init() = ext4_mount_unit(0, "/").
- vfs: struct mount_point owns its path copy (mp[MAXPATH], was a
  char* that would dangle on mount(2)'s stack buffer); vfs_unmount
  drops records; mount/unmount take the table lock.
- sys_mount: source must be a block node with rdev major BLOCKMAJOR;
  its minor is the unit. The trailing-'/' normalization lwext4
  requires happens in-kernel (ext4.c rejects "/mnt" with ENOTSUP).
  sys_umount2 routes through ext4_umount_unit and refuses "/".

## Key fixes found on the way
- generic_mknod normalized the dev argument (glibc makedev encoding
  in, kernel (major<<16) form stored) but init passed the kernel
  form directly (1 << 16): console decoded major 256 and /dev/zero
  reads failed - the whole backlog2 device block. init now passes
  glibc's encoding (1 << 8 / 2 << 8). The makedev chain round-trips:
  mknod(makedev(m,n)) -> inode (m<<16)|n -> fstat makedev(m,n).
- struct file gained `minor` (ext4_vfopen stores it); st_rdev for
  device fds still reports f->major.
- lwext4 ext4_get_mount picked the FIRST prefix-matching mount
  point, and s_mp[0] is the root "/": every path routed to the root
  disk. Now longest-prefix match.
- The same function missed that the vfs layer names a mount point
  WITHOUT the trailing slash: "/mnt" (ls of the mount point)
  strncmp-failed against "/mnt/" and fell through to the root fs.
  A mount point now also owns its own slashless name.
- umount(2) of an already-unmounted point used to reach lwext4's
  ext4_umount, which matches s_mp entries by NAME ALONE (mounted
  flag unchecked) and re-ran ext4_fs_fini/bcache_fini on torn-down
  state (later poweroff failed with EIO). ext4_umount_unit's record
  check rejects it with ENOENT up front.
- Second disks must be mkfs'd to lwext4's feature set: default
  mkfs.ext4 adds 64bit + metadata_csum and drops filetype (mount
  fails with ENOTSUP); use
  -O ^64bit,^metadata_csum,has_journal,filetype.

## Verification
- riscv: full 204-check regression ALL GREEN (after the init dev
  fix; the mid-batch run caught the regression 199/5).
- loongarch, two virtio disks: mknod /dev/vd2 b 1 1; mount -t
  ext4 /dev/vd2 /mnt; mkdir sub; write/read back through
  umount + remount (data persists on disk 2); ls of the mount
  point lists the disk's contents (pre-fix it showed the cover
  fs's); double umount fails ENOENT; double mount of a mounted
  unit fails cleanly; poweroff -f exits 0 and the host sees the
  image "clean" with the files intact.

## Candidates (unchanged from b12b, next up)
- CLONE_VM true sharing (mm refcount), SMP, ASID, PHYSTOP 256MB
  vs QEMU 1G.

# b14: the memory batch (loongarch high RAM bank)

## What was done
loongarch ran on QEMU's low 256M window only (PHYSTOP = bank0 end)
while the machine has 1G: hw/loongarch/virt.c splits ram_size into
256M@0 (VIRT_LOWMEM) + the remainder at physical 0x90000000
(VIRT_HIGHMEM_BASE). The generic allocator now frees arch-reported
banks beyond [end, PHYSTOP):
- arch.h: arch_ram_bank(i, *start, *end) -- the arch enumerates
  extra RAM banks as kernel-dereferenceable VAs (same space as
  end/PHYSTOP); riscv reports none (its RAM is one region).
- loongarch: HIGHMEM_BASE/HIGHMEM_TOP (768M at phys 0x90000000,
  DMW1-tagged like every allocator page; assumes -m 1G, QEMU's
  floor for this machine).
- mm/kalloc.c: kinit freeranges every reported bank after
  [end, PHYSTOP); kfree accepts pages from those ranges too.
- kinit prints one boot line with the pages the allocator owns:
  loongarch -m 1G now shows ~257k pages (1006 MB), bank0-only was
  ~55k. riscv unchanged.

## Verification
riscv 204-check regression ALL GREEN. loongarch boots with 1006 MB
free and runs the busybox smoke path (ls/cat, poweroff -f exits 0).

# b15: the regression-parity batch (loongarch runs the riscv suite)

## What was done
`ARCH=loongarch scripts/run-regression.sh` now runs the full 21-test /
204-check suite on the loongarch port with the same ALL GREEN bar as
riscv. Infrastructure:
- run-qemu-test.sh: QEMU_ARCH/QEMU_IMAGE/QEMU_BOOT_WAIT (loongarch
  boots ~16s: ext4 journal recovery), virtio-blk-pci vs mmio device.
- run-regression.sh: per-arch cross gcc (Ubuntu ships no bare
  loongarch64-linux-gnu-gcc: the -14 suffix binary), glibc lib
  injection into BOTH /lib and /lib64 (Ubuntu 24's loongarch
  PT_INTERP is /lib64/... while ld.so's baked search path is /lib;
  the pristine images carry neither directory -- debugfs `cd` into
  a missing dir silently fails and later writes land nowhere),
  remove-then-write (debugfs write fails silently on an existing
  target; the inherited riscv libs must not stay), and the loongarch
  pristine image is generated from the rv pristine via
  mkimg-loongarch.sh on first use.
- test sources: dual-arch asm in fp_concur_test (f9/fs1 vs $f25),
  a loongarch template + EM_LOONGARCH in gen_overlap_elfs.py,
  _GNU_SOURCE/sockaddr-cast/sys-wait portability for the gcc-14
  glibc headers, and -mno-lsx -mno-lasx on user code (gcc-14's
  auto-vectorizer emits LSX; EUEN.SXE is off and the kernel does
  not switch vector state: dirent_test died EXCCODE_SXD=16).

## Kernel fixes the loongarch run surfaced (all generic, verified on
## BOTH arches; riscv's run had been hiding them)
- resolve_user_fault moved from arch/riscv/trap.c to mm/mmap.c and
  wired into loongarch's PIL/PIS/PIF/PPI trap path (ecode mapped to
  the scause access encodings; unresolved faults now deliver SIGSEGV
  like riscv instead of hard-killing) and into loongarch's
  copyin/copyout/copyinstr (lazily-mapped user buffers handed to
  read()/recvfrom()). The OOM/map-failure paths return -1; the trap
  path delivers the same default-kill via SIGSEGV.
- loongarch TLB staleness: riscv's satp reload on every user return
  hides stale entries; loongarch ertns into the same address space.
  uvmunmap now drops each freed leaf with invtlb_va (a stale entry
  kept answering an unmapped VA: the stress mmap/munmap loop wrote
  user data onto freelist pages and kalloc later walked a
  0x0101...-junk freelist), and do_mprotect flushes through the new
  arch_tlb_flush_all contract after setperm rewrites leaves.
- the per-process thread limit (NTHREADS_PER_PROC) is enforced in
  generic proc_join_thread (riscv got it implicitly from its 4-slot
  trapframe window; loongarch keeps trapframes on kstacks and was
  bounded only by the global pool -- pthread_test created 5 of 4).
  Both failure paths (limit and trapframe-alloc) now unwind the
  join inside proc_join_thread: do_clone's unconditional
  list_del/drop-count double-decrement underflowed tg->thread_cnt
  (freeproc panic) and, in the pre-list_add form, del'd a
  never-linked node and shredded the group list (crash in
  holding() with a 0xa38 lock).
- do_mprotect splits the covered range into its own VMA before
  setting prot (new vma_split_range): the old code flipped the WHOLE
  vma's prot -- glibc-2.39 ld.so's 16KB PROT_NONE pass over a
  segment hole turned the 1.4MB RX libc mapping PROT_NONE and the
  loader SIGSEGV'd reading the ELF header it had just mapped. This
  is what unblocked dynamic glibc binaries on loongarch (and is
  correct on riscv too; its older glibc just never did partial
  mprotects).

## Verification
riscv 204/204 ALL GREEN. loongarch 204/204 ALL GREEN (same suite,
same markers, incl. dynamic glibc PIE + pthread + fp concurrency +
network over loopback). A standalone dynamically-linked hello
(binary + /lib64 loader + libc/libm in-image) runs and exits 0.

# b16: loongarch SMP (CPUS=2, all-green both 1 and 2 cpus)

## How secondary cpus start here
QEMU's loongarch direct-kernel boot (hw/loongarch/virt.c,
loongarch_direct_kernel_boot) releases EVERY cpu from the ELF entry
at once -- there is no SBI-HSM style hart start. So entry.S routes
by CSR CPUID: cpu0 runs main()'s primary path, the others park on
smp_go and then take the secondary path (boot_hart != -1). smp_go
lives in .data (NOT .bss): secondaries poll it while the primary is
still clearing .bss, and .data is loaded from the ELF image so it
is deterministically 0. Per-cpu boot stacks are indexed by CPUID in
entry.S (NCPU x 16KB at stack0).

## SMP bugs found (each one reproducible with CPUS=2)
- trap_ksp was a single global: each cpu's usertrapret retargeted
  the OTHER cpu's trap stack -- a PLV3 trap on cpu A built its frame
  on cpu B's current thread's stack (panic "release" one run,
  era=kernel-data the next: pure stack shredding). Now per-CPU
  (trap_ksp[NCPU], vectors.S indexes by CSR CPUID).
- refill_stack, same disease: the TLB refill vector's 288-byte save
  area + C-walker stack was one global -- both cpus' refills
  overwrote each other's saved psABI registers, and the ertn
  restored the OTHER cpu's $ra/$t1 (random user-context jumps to
  fixed garbage addresses, era==badv ecode 13). Now
  refill_stack[NCPU][512] (power-of-two slot so the vector's early
  window indexes shift-only); the entry-$t1 is parked in SAVE0
  while the per-cpu base is computed (TLBRSAVE is already used for
  $t0; SAVE0 is free because eentry transferred it into the frame
  before any nested refill can occur).
- Recycled page tables fooled the flush check: fork's child got a
  fresh mm whose pagetable POINTER and tlb_gen (copied from the
  parent) both matched what the other cpu had recorded from a DEAD
  process whose page-table pages the allocator recycled -- the
  per-cpu check skipped the flush and the child executed through
  the dead mapping's stale TLB entries (lifecycle_test: every
  fork+exit child died SIGSEGV at two fixed addresses). mms now
  carry a monotonically unique mmid (assigned at allocproc and
  exec); usertrapret compares mmid + tlb_gen per-cpu.
- Both cpus ran clockintr (riscv already gates it): the global
  `ticks` advanced at 2x rate and every timeout fired early
  (futex_test's 50ms timeout elapsed in 35ms). Now only the boot
  cpu advances the tick; every cpu still preempts user code.
- kstack pool (arch_thread_tf_alloc/free) is SMP-shared now: the
  free-list index is spinlock-protected (alloc on one cpu, free on
  the other).

## Known-broken outside this batch
riscv SMP=2 never worked (predates b16): the boot_hart==-1 primary
check races when OpenSBI releases the harts (the run showed
"hart 1 started / hart 0 starting" -- hart 1 won the primary path
and hart 0 became a secondary that then SBI-HSM-starts nothing).
Plus virtio probe failed under it. Fix planned with the b17
per-ASID batch.

## Verification
loongarch: SMP=1 204/204, SMP=2 204/204 ALL GREEN. riscv SMP=1
204/204 (the generic mmid/tlb_gen/smp_go changes are inert there).

# b17: riscv SMP + per-ASID TLB on both arches

## Correction to b16's "known-broken" note
riscv SMP=2 was never broken. The b16 note came from a hand-run
QEMU command that omitted `bus=virtio-mmio-bus.0`: the
virtio-blk-device then attaches to no MMIO bus, the probe window is
empty (magic reads fine, device id reads 0), and the run collapses
from there. With the regression script's own parameters riscv
SMP=2 boots OpenSBI (boot hart enters the primary path; the parked
harts come up through the SBI HSM start_harts the primary issues)
and the full suite passes unchanged. run-regression.sh now wipes
build/ before building (a build tree left by the other arch poisons
the link with "file in wrong format").

## Per-ASID TLB
Every mm now carries a hardware ASID alongside its mmid:
- loongarch: CSR ASID is written per user return; a DIFFERENT mm
  with a real ASID needs no flush at all (the hardware never
  matches the old mm's entries); same-mm generation changes and
  degraded (asid 0) mms still invtlb_all. The TLB refill walker and
  eentry path are ASID-agnostic as before (refill fills under the
  CSR ASID in force).
- riscv: satp carries the ASID and the trampoline SKIPS the satp
  write (and its implicit full TLB flush) when the value is
  unchanged -- syscalls no longer throw away this address space's
  cached translations on every return. The per-cpu mmid/tlb_gen
  check (ported from the loongarch b16 scheme) flushes when this
  cpu's view went stale (PTEs rewritten elsewhere or the process
  migrated); a switched-to table is flushed by the trampoline's
  csrw+sfence as before. uvmunmap now ends with an explicit
  sfence_vma -- the free flush from every user return is gone.
- The ASID pool: mm_alloc_asid (kernel/proc/proc.c) hands out
  monotonic ids sized from the hardware width (loongarch CSR
  ASID.BITS, riscv's 9-bit Sv39 field); exhaustion degrades to
  asid 0 (the old flush-on-every-switch behavior), so no id is
  ever reused and a stale entry can never answer for a new mm.
  Allocations start at 1; asid 0 is reserved for degraded mms.

## Verification
riscv SMP=1 204/204, SMP=2 204/204; loongarch SMP=1 204/204,
SMP=2 204/204. ALL GREEN across the whole matrix.

# b18: cross-process CLONE_VM truly shares the mm

## The design
The mm is a separate kmalloc'd object now (p->mm was an embedded
struct; ~210 `->mm.` uses became `->mm->` mechanically -- the field
syntax did not change, the pointer hop is in the field access).
Every mm carries a refcnt that counts the processes still owing a
freeproc for it. freeproc's atomic decrement elects exactly ONE
freeproc to do the teardown (writeback + page tables + the object):
- fork-failure paths hit it with the count at 1;
- a CLONE_VM sharer's freeproc just drops its share;
- the last survivor's freeproc tears down.
The teardown stays in freeproc on purpose: it runs AFTER the
per-thread trapframe frees (an earlier cut that tore down at
proc_exit left trapframe leaves in the table and panicked freewalk;
zombie keeps its share, which also is exactly what CLONE_VM
survivors need).

do_clone: CLONE_VM (without CLONE_VFORK, which keeps its documented
fork-copy semantics) now shares the whole mm (pagetable, VMA list,
lock, asid, tlb_gen). The allocproc-made mm is switched out and
freed, the parent's refcnt is bumped, and the child's leader
trapframe is re-targeted (see below). A stack argument is REQUIRED
(--EINVAL otherwise): the child would run on the very pages of the
parent's stack otherwise. clone_vm_test.c (the 22nd regression test)
proves the sharing: the parent SEES the child's write, the parent's
mm is fully alive after the sharer exits, and a sharer's exec
detaches cleanly.

## The two riscv-specific traps
riscv trapframes live in a per-mm VA window (THREAD_TRAPFRAME):
- the sharer's leader trapframe was mapped into the (about-to-be-
  freed) allocproc table. arch_thread_tf_retarget(t, oldpt) frees
  that slot FROM THE OLD TABLE and takes a fresh slot in the shared
  one; the caller rebuilds the register image on the fresh page.
  Order matters both ways: taking the share first (retarget reads
  t->p->mm, already the shared one), and unmapping through the OLD
  table (unmapping through the shared one ripped out the PARENT's
  slot and the parent then returned to user through the child's
  trapframe -- freewalk: leaf, resurrected parents, the works).
- a sharer's exec swaps in a fresh mm: the OLD pagetable pointer
  recorded for the free belongs to the survivors, and the fresh
  mm's pagetable is still 0 at that point -- the free is gated on a
  nonzero oldpagetable now (uvmfree(NULL) walked the ether).

loongarch trapframes ride the kstack: tf_retarget is a no-op there.

## Verification
riscv SMP=1 214/214, SMP=2 214/214; loongarch SMP=1 214/214,
SMP=2 214/214. ALL GREEN (204 checks + clone_vm_test's 10).

# b19 (roadmap C1): variadic panic + printf length modifiers

The kernel printf understood %d/%x/%p/%s only, and panic() took a
bare string (b16's debugging hit this: spinlock names had to be
printed with a separate printf). kernel/lib/printf.c now:

- parses an optional `l`/`ll` length modifier: %ld %lu %lx %lld
  %llu %llx, plus plain %u and %i, and %zu (consumes a trailing
  `u`, matching the common %zu spelling).
- printint works on int64/uint64 (a %lu of 2^32 used to print 0).
- the format loop moved into a static vprintf(fmt, ap); printf is
  a thin wrapper; panic(const char *fmt, ...) formats through it
  (defs.h and printf.h updated -- lwext4's build sees both).

Boot-time self-test verified every specifier on riscv
(d/i/u/lu/llu/x/lx/llx/zu/p/s) plus panic("...%d %s %lu", ...)
before the change was reverted. Verification: riscv SMP=1/2 and
loongarch SMP=1/2 each 214/214, ALL GREEN.

# b20 (roadmap A1): CLONE_FILES / CLONE_FS -- shared fd table and cwd

The two clone flags were empty stubs in do_clone. Both share targets
followed the mm/sigs pattern out of b18: heap objects with atomic
reference counts, one elected teardown.

- struct fdtable (kernel/proc/fdt.c): the old embedded
  p->ofile[NOFILE] + ofile_cnt. CLONE_FILES shares it (fdt_share,
  one atomic bump); fork/clone without the flag get a dup'd copy
  (fdt_copy, exactly the old filedup loop). fdt_put drops a
  reference; the LAST one closes the table -- record locks die with
  it, keyed by the last sharer's pid. proc_exit drops the table
  (NOT freeproc): a zombie keeps no open files, so a pipe reader
  sees EOF the moment the last holder exits, not when the zombie is
  reaped. freeproc still puts for the never-ran fork/clone failure
  paths (their fresh tables are empty).
- struct cwdinfo gained a refcount: CLONE_FS shares it (chdir in
  one process moves every sharer); it is dropped in freeproc alone
  (harmless for a zombie to hold). ~54 `p->ofile[..]` uses across
  6 files became `p->fdt->ofile[..]` mechanically; ofile_cnt is the
  table's cnt (with a shared table the RLIMIT_NOFILE cap applies
  to the table, like Linux's files_struct).
- close-on-exec on a SHARED table closes the CLOEXEC fds for every
  sharer (Linux semantics); a sharer's exec does not unshare.

## the getcwd bug the new test flushed out
sys_getcwd rejected size > MAXPATH outright -- a perfectly legal
big caller buffer (glibc passes 512, busybox 4096) failed the
syscall, and glibc then fell back to its userspace walk-up
algorithm, which produced garbage ('' for /bin) on this kernel.
It also returned the buffer ADDRESS instead of the Linux-convention
byte count, and copyout()d `size` bytes from the MAXPATH-sized path
array (a kernel-side overread). Now: -ERANGE when len+1 > size,
-EFAULT on copyout failure, copies exactly len+1 bytes, returns
len+1.

clone_flags_test (the 23rd regression test) proves the semantics:
the child's close() kills the parent's fd, the child's open() is
readable by the parent, the child's chdir() moves the parent, and
without the flags none of that happens (copy). Verification: riscv
SMP=1/2 and loongarch SMP=1/2 each 231/231, ALL GREEN.

# b21 (roadmap A3): madvise(2)

sys_madvise (233 in the table, kernel/mm/mmap.c) was ENOSYS before;
glibc's malloc and the dynamic loader probe it.

- MADV_DONTNEED: zaps the range's pages through the same
  vma_unmap_pages munmap uses -- dirty MAP_SHARED file pages are
  written back, shmem pages are only detached (the object owns
  them, the content survives), private anon/file pages are freed.
  The next access refaults: zeros for anonymous memory, the FILE's
  content for a private file mapping (private modifications are
  discarded, Linux's semantics).
- MADV_WILLNEED: prefaults file-backed pages (read faults, one page
  at a time through resolve_user_fault); anonymous memory has
  nothing to read ahead.
- MADV_NORMAL/RANDOM/SEQUENTIAL/FREE: accepted as no-ops on a
  mapped range (there is no read-ahead layer to tune).
- errors: no overlapping VMA -> -ENOMEM (Linux), bad advice /
  unaligned addr / zero len -> -EINVAL.

Also: the regression runner's flat 420s QEMU budget killed the
grown suite (23 tests) mid-sigwake on SMP=2; the budget now scales
with the core count (300 + 120*smp).

madvise_test (the 24th regression test): anon DONTNEED -> zeros and
a still-usable mapping, private-file DONTNEED -> the file content
returns, WILLNEED prefault, ENOMEM/EINVAL error paths. Verification:
riscv SMP=1/2 and loongarch SMP=1/2 each 252/252, ALL GREEN.

# b22 (roadmap B2 + a signal SMP deep-fix): extioi routing + the sigwake hang

## extioi interrupt routing balance (loongarch)
The extioi default coremap routed every device line to cpu0. The
per-cpu plicinithart now claims the PCIe INTx group (the virtio
disk) on the FIRST secondary core that comes online: the boot core
keeps console/timer/scheduler work, the disk IRQ load moves off it
(extioi_route_line patches the byte-per-line cpu bitmap at
EXTIOI_COREMAP -- QEMU targets ctz(byte); the register layout was
verified against QEMU 8.2's hw/intc/loongarch_extioi.c). A CPUS=1
run has no secondary, nobody claims, and the default cpu0 routing
stands. The per-cpu IOCSR COREISR view means the dispatch loop on
the secondary reads its own row unchanged.

## the sigwake hang: two races in the signal path (both arches)
sigwake_test's blocking cases (pipe read/write, sigsuspend,
sigtimedwait) hung the SMP=2 suite intermittently (~40% of boots,
killed by the runner timeout mid-test). Reproduced in isolation
(loops of /sigwake_test on a fresh image) and dumped the harts via
the QEMU monitor unix socket + nm resolution of the stacks:

1. AB-BA DEADLOCK: the child blocked in sys_rt_sigsuspend holds
   t->sig_pending.siglock and acquires t->lock inside thread_sleep;
   the killer (kill -> proc_sendsignal_all_thread) held t_cur->lock
   and acquired the same thread's siglock inside signal_send. Both
   harts spun in acquire() with interrupts off (ticks frozen, the
   one-tick sleep backstops dead too). thread_send_signal's comment
   already forbade holding t->lock for the WAKE half of the send --
   the send half had the same bug all along. Fix: thread_send_signal
   is now called WITHOUT t->lock at all five sites (itimer_tick,
   itimer_cpu_tick, proc_exit's SIGCHLD, proc_sendsignal_all_thread,
   thread_kill); the siglock serializes the queue, t->lock was never
   needed. 48/48 clean loops after this alone.

2. LOST WAKEUP: a signaller that ran between a sleeper's last
   condition check (signal_intr_pending in the pipe loops) and its
   SLEEPING registration saw a non-SLEEPING thread and did nothing;
   the sleeper then slept with a pending signal nobody would
   deliver -- FOREVER on un-timeout sleeps (pipes, sleeplocks).
   thread_sleep now re-checks t->pending_cnt AFTER the SLEEPING
   registration, under t->lock (the Dekker pairing with the
   signaller's pending store before its t->lock acquire: either the
   sleeper sees the count, or the signaller saw TCB_SLEEPING and
   woke it). The abort path detaches from the SLEEPING queue and
   goes back to RUNNING directly -- tcb_q_change_state(TCB_RUNNING)
   pushed the on-cpu thread into a state queue and a second cpu
   dispatched it too (double-run, corrupted contexts, kerneltrap
   page faults at user PCs); the scheduler's own pop->RUNNING
   handoff is the model. 72/72 clean loops after both.

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 252/252,
ALL GREEN, plus an extra riscv SMP=2 full-suite run to watch the
flaky path.

# b23 (roadmap A4): the break moves into mm_struct

p->sz (the break, the top of the image+heap span uvmcopy/growproc
manage) was per-proc: with a CLONE_VM shared mm each sharer kept
its OWN copy, so a brk() in one sharer never moved the other's --
two breaks over one pagetable. The break now lives in the mm
(mm_struct.sz, ~20 uses), so a brk in one sharer moves every
sharer, exactly like the rest of the address space. growproc
serializes the read-modify-write under mm->lock (nothing under it
sleeps); the fork/clone copy paths copy mm->sz; the CLONE_VM path
needs no assignment at all (same mm); fetchaddr bounds, exec and
the teardown read it through p->mm.

clone_vm_test gained a brk-sharing case (child's sbrk moves the
parent's break). Verification: riscv SMP=1/2 and loongarch SMP=1/2
each 256/256, ALL GREEN.

# b24 (roadmap B1): cross-cpu TLB shootdown IPI

mm_tlb_dirty (the marker every unmap/setperm path already raises)
now ends in mm_tlb_shootdown: every other online cpu gets an IPI
(riscv: SBI sPI with the legacy 0.4 send_ipi as fallback;
loongarch: IOCSR IPI device, vector 0, ESTAT bit 12) and the
caller spins -- bounded -- until each target acked, having run
arch_tlb_flush_all in the handler. cpus[].online is set once
each hart finishes its early setup (before that, no IPI is sent
to it: boot-stage secondaries must not be poked mid-init). A
thread spinning in user mode on another cpu now loses its cached
translation the moment the mapper drops it, not at its next trap.

clone_vm_test's new case mmaps a page, clones a CLONE_VM writer
spinning on it INFINITELY (a bounded loop can finish before the
parent's mprotect and turn a stale-TLB bug into a lucky pass),
mprotects it PROT_NONE and requires the writer to die: a stale
entry would keep answering the store (use-after-unmap corruption
of freed pages); the fault kill arrives as a nonzero exit
(thread_exit(-1) -> st=-256, the kernel encodes default-action
signal deaths as exits -- same convention as fault_test).

That case immediately flushed out a real double free:

mprotect(PROT_NONE) on a SHMEM vma dropped the PTE with
kfree(PTE2PA(pte)): the page belongs to the shmem object (detach
keeps content alive), so shmem_put later freed it a SECOND time
-- the twice-linked freelist handed a LIVE page out as a free
one, whose contents (busybox text) surfaced as the corrupt
freelist "next" that crashed kalloc with a page fault at a
userspace address. do_mprotect's drop now mirrors
vma_unmap_pages' ownership rules page by page: SHMEM pages detach
only (the object frees them), dirty MAP_SHARED file pages are
written back first, only mapping-owned pages are freed outright.
The write-back also fixes PROT_NONE on a dirty shared file
mapping silently losing its writes.

kzalloc no longer duplicates kalloc's body: it delegates, so
every page-allocation path is one path (the duplicated copy also
meant any future invariant added to kalloc's pop silently missed
every kzalloc caller).

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 260/260,
ALL GREEN.

# b25 (roadmap B3): the ASID pool is reclaimed, not lost

The hardware ASID allocator was monotonic: past the pool width
(512 on riscv, 2^ASIDBITS on loongarch) every new mm degraded to
asid 0 -- flush on every address-space switch, forever. At
exhaustion the pool is now reclaimed instead: a stop-the-world
built on the b24 shootdown IPI parks every other online cpu
INSIDE the handler with its TLB fully flushed (mm_tlb_stop_world
/ mm_tlb_resume_world in kernel/mm/shootdown.c), the reclaiming
cpu -- with interrupts off, now the only runner in the system --
walks the proc table with NO locks, renumbers every live mm into a
fresh unique 1..N range and bumps each one's tlb_gen, then
resumes the world and restarts the allocator at N+1. Degraded
(asid 0) mms are rescued into the real range by the same pass.

The tlb_gen bump is the load-bearing part: loongarch's
different-mm switch path skips invtlb when the target asid is
real, TRUSTING asid uniqueness -- so a renumbered mm must be
flushed-and-reloaded before any of its threads run user code
again. Every user entry passes usertrapret's (mmid, tlb_gen)
check, and a mismatch there flushes and rewrites satp/CSR.ASID, so
the bump guarantees exactly that. On riscv the trampoline already
sfences on every satp write, making the same renumber safe.

Failure mode kept honest: if any cpu will not park within the
bounded wait (interrupts off for that long), the reclaim aborts
unchanged and the allocation degrades to asid 0 (the pre-b25
behavior); the next exhaustion tries again. asid_lock serializes
reclaimers; a parked cpu can never hold it (parking happens only
inside the reclaim, and only one reclaimer runs).

asid_test (25th): 1200 fork+exit iterations (a fresh mm each)
burn past every pool we ship on, with a private canary page that
must survive every renumber and a CLONE_VM sharer whose shared mm
is renumbered under its feet -- its counter must keep strictly
advancing across the reclaim and the thread must exit cleanly.

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 266/266,
ALL GREEN.

# b26 (roadmap C4): the exec early-failure audit

Three real bugs in exec's failure paths:

1. ftable slot leaked on every exec of an unresolvable path (the
   get_absolute_path early return skipped fileclose -- the same
   leak the vfopen failure below it had already fixed).
2. ftable slot leaked on every SUCCESSFUL dynamic exec: the interp
   file was ext4_vfclose'd but never fileclose'd (the bad path
   always closed both; the success path only one). One NFILE slot
   (system-wide, 1024) burned per glibc-exec.
3. A CRASH WINDOW after the point of no return: failures that
   landed AFTER free_allother_threads_group + transfer_trapframe
   (the last one: argv/envp that overflow the 63-page user stack,
   failing at the final argc push; each fetchstr-capped string is
   <= 4KB, so 80 of them overflow it) dropped the trapframe window
   from the NEW pagetable while the old one no longer mapped it --
   the exec-failure return through usertrapret wrote the trapframe
   at an unmapped VA and took the kernel down. Fixed by ordering:
   every fallible step (the argc push, the sharer's fresh-mm
   kmalloc -- now PRE-allocated) runs BEFORE the thread-kill and
   the transfer; nothing after them can fail. The fresh mm is
   swapped in only after the transfer reads t->p->mm->pagetable
   (installing it first handed the transfer a NULL pagetable --
   kerneltrap in walk_span; clone_vm_test caught this within one
   run of the reorder).

exec's error codes now follow the -errno convention (ENOENT /
ENOEXEC) instead of a bare -1 (= EPERM).

exec_fail_test (26th): missing path (ENOENT), garbage file
(ENOEXEC), truncated ELF (ENOEXEC), stack-overflowing argv (the
pre-fix crash window -- the caller surviving it is the point),
a 25-round failure battery, then canary/files/fork+exec must all
still work.

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 277/277,
ALL GREEN (verified together with the b27 IPI fix below -- the
b26-only tree also passed riscv SMP=1/2 before b27 was written).

# b27: the riscv shootdown IPI never actually delivered

Found while verifying b26: the riscv SMP=2 regression logs carried
THOUSANDS of "tlb shootdown: cpuN ack timeout" Warns -- every
single shootdown timed out (10M, 100M and 2G-spin probes: the ack
NEVER comes; the IPI is lost, not slow). The suite was green
anyway, and that is the interesting part: the timer tick forces
every user thread through usertrapret's (mmid, tlb_gen) check
within one 10ms slice, so the lazy backstop alone covers
everything the suite tests -- a COMPLETELY DEAD cross-cpu IPI path
hid under a fully green 4-matrix, including clone_vm_test's
spinning-writer kill (killed by the tick, not the IPI).

Root cause: sbi_send_ipi used the new-style sPI (SBI_EXT_IPI
0x735049, hart_mask + base 0). On this firmware (OpenSBI 1.3,
QEMU 8.2) that call returns SBI_SUCCESS and delivers NOTHING
(base != 0 returns INVALID_PARAM, static vs stack mask makes no
difference). The legacy 0.1 send_ipi on the same firmware delivers
immediately. The call now uses legacy FIRST (0 on success) and
only tries sPI when the firmware reports an error for the legacy
call (i.e. firmware that dropped 0.1). loongarch's IOCSR IPI path
was probed the same way (mini-boot shootdowns, Warn count 0) and
delivers correctly.

All four matrix runs now finish with ZERO Warn lines.

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 277/277,
ALL GREEN, 0 shootdown Warns; the riscv SMP=2 mini-boot that
previously Warned on every shootdown (2/2 runs) is now clean.

## b29 -- true vfork (A2): CLONE_VM|CLONE_VFORK shares the mm and suspends the parent

do_clone served CLONE_VM|CLONE_VFORK (glibc vfork(2), posix_spawn) as
a plain fork-COPY: semantically safe but it paid a full page-table
copy on every posix_spawn, and glibc's vfork() contract (child runs on
the parent's own stack, parent suspended) was not honored.

Now the pair takes the b18 cross-process CLONE_VM share -- zero
copy -- and two vfork specifics:

- stack==0 is now ALLOWED for CLONE_VM|CLONE_VFORK (rejected before):
  the child runs on the parent's own user stack, which is the
  documented vfork contract; safe only because the parent is
  suspended (below). CLONE_VM without CLONE_VFORK still requires a
  stack (the parent keeps running).
- after the common tail the PARENT SUSPENDS inside do_clone until
  the child execs or exits, exactly wait_one's sleep discipline:
  condition check and sleep under wait_lock, and BOTH wakers -- the
  child's exec detach (exec.c swaps in the fresh mm and
  thread_wakeup_chan(p->parent)) and its exit (proc_exit's existing
  ZOMBIE-under-wait_lock wakeup) -- hold wait_lock across the
  condition change and the wakeup, so no wake can be lost.

The exec-detach wake means a vfork parent resumes with its image
INTACT: the child's exec gives the child a fresh private mm (b18)
and the parent keeps the old shared one (refcnt drops to 1).

Bug hit on the way (the panic that shaped the loop): thread_sleep
does NOT follow the xv6 convention -- it RE-ACQUIRES the passed
lock before returning (both the normal wake path and the b22
signal-abort path end with acquire(lk)). A suspension loop that
re-acquired wait_lock at the top of every iteration double-acquired
on the second pass and panicked ("panic: acquire", caught by the
regression's clone_vm_test). wait_one's shape (acquire once, sleep
in a while, release after) is the required idiom here.

clone_vm_test case 7 drives vfork() itself: the child's writes are
visible in the parent (shared mm, not a copy -- a fork-copy would
fail this), the parent measures ~10 ticks of suspension while the
child sleeps (sleep(1) is 10 ticks in this kernel), the child
execs /bin/true and the parent's memory survives the exec. All the
parent's post-vfork state lives in .data: the child's libc calls
trash the shared user stack, so parent stack frames do not survive
(the classic vfork constraint -- and the test proves the sharing
this way too).

CLONE_VFORK without CLONE_VM stays folded into the fork-copy path
(nothing shared, nothing to suspend for; no wild producer).

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 282/282
(277 + 5 new vfork checks), ALL GREEN, 0 "ack timeout" Warns.

## b30 -- kstack pool sizing (C3): analysis + NTHREADS 64 -> 128

The roadmap item read "loongarch's pool is a hard global NTHREADS=64
stacks". Auditing the actual constraint first:

- every tcb holds AT MOST one kstack (arch_thread_ctx_setup), and
  every path that abandons a tcb goes through free_thread ->
  arch_thread_tf_free, which returns the stack to the pool
  (loongarch) -- the riscv side has nothing to return (static VA
  window). No leak path found (fork-failure bad paths, the
  CLONE_THREAD EAGAIN path, freeproc's group teardown all funnel
  through free_thread).
- therefore the kstack pool can never drain while a tcb is free:
  alloc_thread fails first. Pool size == tcb cap BY CONSTRUCTION --
  "dynamic/on-demand growth" would be dead code. (The b11 lesson
  also stands: on-demand contiguous runs from a fragmented freelist
  starve -- the boot-time pool is the right design.)

The real sizing knob is NTHREADS itself: at NTHREADS == NPROC == 64,
any multithreaded mix hit the thread cap at 16 procs x 4 threads.
Raised NTHREADS to 128 (NTHREADS_PER_PROC stays 4): riscv's static
KSTACK window and eager thread_mapstacks kzalloc scale with it
(~33MB VA below TRAMPOLINE, 32MB permanent physical), loongarch's
b11 boot pool takes 128 contiguous 64-page runs from the pristine
freelist (scales with it too).

Verification: riscv SMP=1/2 and loongarch SMP=1/2 each 282/282,
ALL GREEN, 0 "ack timeout" Warns (both arches boot and run the full
matrix with the doubled reservation).

## b31 -- wait4 unification + set_robust_list

wait4's scan matched `pid == pp->pid` only, so waitpid(-1, st, WNOHANG)
(the glibc ppoll-style polling path) fell into it, never matched
pid == -1, and returned -ECHILD for a LIVE child. wait4 is now the
single reaping implementation: pid == -1 (any child, with or without
options) or > 0 (specific), WNOHANG honored, -ECHILD when no
matching child exists (was a bare -1), -EFAULT on a bad status
pointer. The specific-child wait is the same sleep discipline as
before: any sibling's exit spuriously wakes the waiter, which just
rescans under wait_lock -- correct, one scan of overhead.

set_robust_list(2) was a return-0 stub. Now the head is validated
(len == sizeof(struct robust_list_head)) and stored on the tcb; on
thread_exit (BEFORE the clear_child_tid wake, so a joiner that wakes
on the tid word already sees OWNER_DIED) the kernel walks the user
list: list_op_pending first (the lock being acquired at death time),
then the linked list (bounded, silently aborting on any bad user
pointer), and for every futex word still owned by the dying TID:
OR in FUTEX_OWNER_DIED, preserve WAITERS, futex_wake one. glibc's
PTHREAD_MUTEX_ROBUST mutexes then return EOWNERDEAD to the next
locker (pthread_test: EOWNERDEAD -> pthread_mutex_consistent ->
normal lock/unlock recovery, end to end).

## b32 -- epoll (create1/ctl/pwait): ppoll with a persistent set

The EPOLL* user bits are numeric equals of the POLL* bits, and glibc
implements epoll_wait via epoll_pwait on this ABI (verified against
the static disassembly), so epoll slots onto the existing readiness
machinery: a registration is a filedup'ed struct file + interest
mask in POLL terms; epoll_wait scans fd_revents per registration and
sleeps on the ppoll wake channel in one-tick slices (the exact ppoll
discipline -- poll_wake broadcasts without a lock, the slice is the
backstop). Level-triggered only: EPOLLET is accepted and ignored
(more wakeups, never fewer), EPOLLONESHOT is refused (EINVAL),
epoll-in-epoll is EPERM (nesting needs the callback machinery).

Two bugs hit on the way:

- the EPOLL_CTL op constants were swapped (Linux: ADD=1, DEL=2,
  MOD=3): glibc's MOD reached the kernel's DEL branch, which deleted
  the registration and made every later MOD/DEL return ENOENT. The
  kernel printf trace caught it (the test's unbuffered stdout was
  the other half -- glibc fully buffers, a hang or early death
  swallows every [PASS] line; epoll_test runs setvbuf _IONBF).
- pipeready is PIPE-level (it cannot see which end the file is), so
  a read-only pipe end reported POLLOUT. fd_revents now masks the
  result by the file's own open mode (read-only ends never report
  write-readiness) -- this also fixes ppoll, which had the same
  blind spot (nobody polled a read end for POLLOUT before).

mkdir's syscall number moved 20 -> 8 (internal, stubs regenerate
from the shared table): asm-generic 20 is epoll_create1, and glibc's
epoll_wait/pwait path calls it -- the old custom numbering would
have dispatched epoll_create1 into sys_mkdir. No external producer
calls 20-as-mkdir (glibc/busybox mkdir goes through mkdirat=34).

27th regression test epoll_test (33 checks). Verification: riscv
SMP=1/2 and loongarch SMP=1/2 each 322/322, ALL GREEN, 0 "ack
timeout" Warns.

## b33 -- lmbench on loongarch: wakeup priority (the 200ms lat_udp)

The loongarch port of the lmbench subset ran the whole suite with
sane numbers except lat_udp (200383us -- exactly 2 ticks) and the
throughput benches that ride it (bw_tcp 0.00, bw_udp 0.16 MB/s vs
the riscv baseline 271/171us and 20.3/19.6 MB/s). A bare
`lat_udp -s; sleep 1; lat_udp` measured ~196us; adding the lat_tcp
preamble (a `lat_tcp -s ... lat_tcp -S` pair before it) reproduced
the 200ms -- which made it look like the shutdown path's
kill(getppid()=pid 1, SIGTERM) broke something globally. It did not.

The microsecond probe trail (rdtime.d timestamps in the wake path,
the scheduler pop, and the sleeper resume):

- the datagram enqueue found the sleeper every time (state SLEEPING
  on the right chan), called thread_wakeup_chan, and the push was
  verifiably IN the runnable list -- yet the scheduler popped it
  99000us later, and the pop order at every tick boundary ran the
  benchmp mediator first.
- the mediator (the benchmp parent process) busy-calibrates
  l_overhead -- a gettimeofday spin loop bounded by ENOUGH -- and a
  tick-preempted spinner stays ahead of the freshly woken IPC
  threads in the FIFO runnable queue. Each round-trip leg needs one
  dispatch, each dispatch waits out one 100ms spinner slice: 2 legs
  = 2 ticks = 200ms. The bare-sequence run was fast only by phase
  luck (its calibration finished before the measured window).

Fix: wakeup priority. thread_wakeup_chan now moves the woken thread
into the runnable queue at the HEAD (tcb_q_change_state_front /
queue_push_front_atomic), so an event-woken sleeper is dispatched
before the older, tick-preempted CPU-bound batch. An unconditional
yield-on-wake was tried first (need_resched in usertrapret) but is
wrong: the yielding sender lands at the TAIL before it reaches its
own sleep point, and the spinner burns a full slice anyway (100ms,
exactly one tick -- measured). The natural sleep points of a
ping-pong pair are the yield points; the head insertion is the only
change needed.

lat_udp localhost: 200383us -> 361us (554x). All 27 tests pass on
riscv/loongarch SMP=1/2 (322/322 each), 0 "ack timeout" Warns.

Also: msync (227) returns -ENOSYS from a table stub instead of the
unknown-syscall WARN -- lat_pagefault probes it by design and the
full-suite log carried 70031 WARN lines for it.
