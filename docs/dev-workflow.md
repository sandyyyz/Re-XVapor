# Development workflow

How to work on this kernel: the standing bar, the mechanics of
common changes, and where each kind of knowledge lives.

## The standing bar (every batch)

1. **One commit per batch** -- a batch is one coherent unit
   (a feature, a port stage, a fix family) with its own entry in
   [FIXES.md](FIXES.md).
2. **The 4-run regression matrix** -- the batch is not done until
   the whole suite is green on all four combinations:
   ```
   ARCH=riscv     SMP=1 scripts/run-regression.sh
   ARCH=riscv     SMP=2 scripts/run-regression.sh
   ARCH=loongarch SMP=1 scripts/run-regression.sh
   ARCH=loongarch SMP=2 scripts/run-regression.sh
   ```
3. **FIXES.md entry** -- what changed, WHY, which test caught it,
   and the verification numbers (the batch-time NNN/NNN record).
4. **ROADMAP.md** gets its item marked `[DONE bNN]` if the batch
   retires one.
5. `make doccheck` -- the README figures (syscall count, test
   count) and the generated syscall reference must still be
   honest.

## Build and run

```
make all                    # riscv (default); ARCH=loongarch for the other
make all ARCH=loongarch     # rm -rf build first when switching ARCH!
make qemu                   # boot; SMP=1 CPUS=2 for the 2-cpu kernel
```

The build tree is arch-specific: a leftover `build/` from the
other arch poisons the link ("file in wrong format").

## Adding a syscall

1. Add a row to `scripts/syscall.tbl`:
   `number  user_name  kernel_entry` -- a row is only LIVE if the
   third field is present (`[SYS_x] sys_x,` rows in the dispatch
   table; comment rows are allowed). Numbers follow the Linux
   riscv64 ABI so glibc works unmodified.
2. Nothing else to regenerate by hand: the `syscall_gen` target
   (part of `all`) reruns `scripts/sysgen.sh` against the tbl and
   rewrites the kernel dispatch pieces
   (`sysnum.h`/`sysfunc.h`/`sysdecl.h`/`sysname.h`) and the
   userland stub generator (`usys.pl`) -- only when content
   changed.
3. Implement `uint64 sys_<name>(void)` in `kernel/syscall/`
   (fetch args with `argint`/`argaddr`/`argstr` -- they return
   -1 on bad user addresses, no panics from user input).
4. `make syscalls-doc` to refresh the generated reference;
   `make doccheck` must pass (the README count!).

## Adding a regression test

1. Write `user/test/regression/<name>_test.c` -- static-linked,
   self-checking: `[PASS]`/`[FAIL]` lines and a final ALL-<NAME>
   TESTS PASSED marker line (see any existing test).
2. Register it in `scripts/run-regression.sh`: the `TESTS=()`
   array AND the `MARKERS` map (the exact pass marker string).
3. The runner builds the test with the right cross toolchain,
   injects it into a fresh copy of the pristine sdcard image via
   debugfs, boots QEMU and greps the log for the markers.
4. Budget: the runner timeout scales with SMP
   (`300 + 120*SMPN`); a test that can only fail by HANGING is an
   honest failure mode (the runner kills it) -- prefer that over
   bounded loops that can finish before the race they guard
   against even starts (clone_vm_test case 6 is the pattern).
5. `make doccheck` again (the README test count).

## Adding an arch

See [arch-port.md](arch-port.md).

## Debugging tips that actually worked here

- **QEMU monitor over a unix socket** + `x/Ngx 0x<addr>` (address
  WITH the 0x prefix), `nm`/the .asm disassembly to resolve
  symbols. The monitor socket is how the b22 deadlock stacks were
  dumped.
- **Kernel printf is limited**: no width modifiers (`%3d` prints
  literally AND eats no argument -- all later arguments shift).
  Use bare `%d/%x/%p/%s` and the length modifiers from b19
  (`%lu/%llu/%zu`).
- **Never printf under a lock** (see [locking.md](locking.md) R5):
  snapshot under the lock, print outside with push_off.
- **myproc() is NULL in early boot / scheduler context** --
  diagnostic code must guard `mycpu()->thread && mycpu()->thread->p`.
- **A repro loop beats a theory**: catch a flaky SMP hang by
  looping the failing binary on a fresh image
  (`QEMU_IMAGE=... scripts/run-qemu-test.sh` with a scratch
  command file) until it dies, then instrument the corpse.
- **A green suite can mask a dead IPI path** (b27): the timer
  tick forces every user thread through usertrapret's TLB check
  within 10ms, so the lazy backstop alone covers everything the
  suite tests -- riscv's shootdown IPI was completely dead for a
  whole batch cycle under a fully green 4-matrix. CHECK THE WARN
  LINES in every regression log ("ack timeout" counts), not just
  PASS/FAIL.
- **b24's allocator-corruption hunt**: a double free on the
  freelist hands out LIVE pages; the "corrupt next" value was
  literally busybox text found by byte-searching the disk image.
  A free-bitmap + free-ring diagnostic in kalloc found the
  culprit pair in one run (but remember kzalloc must funnel
  through kalloc or the bitmap lies).

## Where knowledge lives

| Question | Doc |
|---|---|
| What changed, when, and why | [FIXES.md](FIXES.md) |
| How TLB consistency works | [mm-tlb.md](mm-tlb.md) |
| Lock rules / lock inventory | [locking.md](locking.md) |
| The arch contract / porting | [arch-port.md](arch-port.md) |
| The syscall list | [syscalls.md](syscalls.md) (generated) |
| Benchmarks | [BENCHMARKS.md](BENCHMARKS.md) |
| What's next | [ROADMAP.md](ROADMAP.md) |
| Early-era design notes (historical) | the 2025-dated notes (see banners) |
