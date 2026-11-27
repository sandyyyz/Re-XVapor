# The arch abstraction layer: porting contract

What a new architecture must provide to run the generic kernel.
The contract lives in code -- [kernel/include/arch.h](../kernel/include/arch.h)
(the operations API) and `kernel/include/arch_thread.h` (the
thread model) -- and this doc is the checklist for satisfying it.
The two existing ports (`kernel/arch/riscv`, `kernel/arch/loongarch`)
are the reference implementations; their bring-up narratives are
in [docs/FIXES.md](FIXES.md) batches 10-1..10-8 (loongarch).

## Build integration

- Add `ARCH_<NAME>` to the top-level Makefile's `CFLAGS_ARCH`
  selection (`-DARCH_<NAME>`); the generic tree never includes
  `arch/<name>.h` or firmware headers directly -- it includes
  `arch.h`, which routes by the define.
- `kernel/arch/<name>/kernel.ld` -- the link script; `smp_go` (if
  SMP) must live in `.data`, NOT `.bss`: secondaries poll it while
  the primary is still clearing .bss.
- `kernel/arch/<name>/entry.S` -- release-per-cpu entry routing
  (by CSR CPUID or firmware hart id): cpu0 takes main()'s primary
  path, others park and take the secondary path. Per-cpu boot
  stacks indexed by CPUID.
- The syscall ABI is arch-neutral by construction:
  `scripts/syscall.tbl` is the ONE table shared by kernel and
  userland; `scripts/sysgen.sh` regenerates the headers.

## The arch header (`kernel/include/arch/<name>.h`)

- Page geometry + PTE format macros: `PGSIZE`, `PTE_*`, level
  accessors (`PX`/walk levels), `MAXVA`.
- CSR/register accessors (`r_`/`w_` or `csr_read`/`csr_write`).
- `intr_on/intr_off/intr_get`, `arch_cpu_id()`, `arch_clock()` +
  `ARCH_CLOCK_FREQ` (raw tick counter and its rate).
- `PHYSTOP` -- the physical bound the generic allocator manages
  up to (plus `arch_ram_bank` below for extra banks).
- `VIRTIO0` (virtio-mmio window) if the arch has one.
- `ARCH_ELF_MACHINE` -- exec must reject other-arch binaries with
  ENOEXEC (without the check, the kernel happily executed a riscv
  busybox as loongarch instructions).
- `ARCH_CLONE_A3_IS_TLS` -- clone(2) raw argument order quirk.

## Link-time device contract

The generic boot (init/main.c) and drivers call these by NAME;
each arch links its own implementations:

- `consoleinit` / `consoleread` / `consolewrite` / `consoleintr`
- `trapinit` / `trapinithart` -- trap vectors (per hart)
- `plicinit` / `plicinithart` -- interrupt controller setup

## Arch operations API (kernel/include/arch.h)

| Function | Notes |
|---|---|
| `arch_shutdown(code)` / `arch_reboot()` | firmware calls; shutdown does not return |
| `arch_hart_status` / `arch_hart_start` | SMP bringup (HSM-style; states STARTED/STOPPED/UNKNOWN). Loongarch has no HSM: entry.S routes all cpus at once and `main()` runs the secondary path on `boot_hart != -1` |
| `arch_ram_bank(i, *start, *end)` | extra RAM banks beyond `end..PHYSTOP` (loongarch's high 0x90000000 bank); return 0 past the last |
| `arch_tlb_flush_all()` | flush the current cpu's user TLB after generic-layer PTE rewrites; unmaps drop per-VA entries inside the arch uvmunmap |
| `arch_ipi_cpu(cpu)` | raise the shootdown IPI on one other cpu (b24) |
| `tlb_ipi_intr()` -- generic | each arch's interrupt dispatch clears the hardware source FIRST, then calls this |
| `mm_tlb_shootdown()` / `mm_tlb_stop_world()` / `mm_tlb_resume_world()` -- generic | see [mm-tlb.md](mm-tlb.md) |
| `arch_timer_setnext()` | re-arm the tick (SBI set-timer; a no-op on periodic timers) |
| `arch_virtio_init(unit)` / `vt_select` / `vt_r8..vt_w32` / `vt_queue_size` / `vt_isr_ack` | the virtio transport surface: mmio probe or PCI scan + BAR assignment, register window per unit; the legacy-transport driver (`fs/virtio_disk.c`) is fully generic |
| `arch_kva_to_pa(kva)` | kernel VA -> device/DMA address (riscv: identity; loongarch: strip the DMW1 tag). Descriptors and QUEUE_PFN carry PHYSICAL addresses |

## Thread model (kernel/include/arch_thread.h)

The generic scheduler works on `struct tcb`; the arch maps each
tcb onto machine context:

- `arch_thread_ctx_setup(t)` -- swtch context.
- `arch_thread_tf_alloc(t)` / `tf_retarget(t, oldpt)` /
  `tf_free(t)` / `tf_move(t, newpt)` -- the trapframe window: a
  per-thread user-VA page mapped into the mm (`THREAD_TRAPFRAME`),
  allocatable from a per-arch pool and migratable across
  pagetables (CLONE_VM sharer detach/attach, exec).
- `arch_proc_pt_map(p, pt)` / `arch_proc_pt_unmap(pt, unmap_ttf)`
  -- map/unmap the arch's fixed user-VA regions (riscv: TRAMPOLINE
  + SIGRETURN + trapframe windows) into a pagetable.

Key fixed regions the arch must place (see `memlayout.h` per
port): the trampoline (high VA, shared), the sigreturn trampoline,
per-thread trapframe windows, and per-cpu KSTACKs mapped into the
kernel page table at boot.

## Trap layer

- `usertrap` / `usertrapret` -- the per-arch entry/return with the
  per-cpu `(mmid, tlb_gen)` check (see [mm-tlb.md](mm-tlb.md)).
- `kernelvec` / kernel trap handling.
- Device interrupt dispatch must: route the timer to the generic
  tick (only the boot cpu advances `ticks`), route the shootdown
  IPI to `tlb_ipi_intr()` after clearing the source, route console
  and disk interrupts to the generic drivers.
- Page-fault path: call the generic `resolve_user_fault(va, cause)`
  (or deliver SIGSEGV per its verdict). Refill walkers (software
  TLB arches) are ASID-agnostic and run under the CSR ASID in
  force.

## Bring-up order that worked (loongarch)

1. Build split + skeleton boot (entry, early print).
2. Traps + timer + PLV0 execution.
3. Scheduler + first user process.
4. Page tables + fork/exec/wait.
5. Arch header layer (this contract), vm layer, trap layer,
   device layer -- purge every platform leak from the generic
   tree (`grep -r '<arch>' kernel/` outside `arch/` must be
   empty).
6. Thread-model abstraction + generic tree links.
7. External IRQ tree + console input.
8. virtio block device + user land.
Then: run the FULL regression matrix (`ARCH=<name> SMP=1/2
scripts/run-regression.sh` on both the new arch and the others) --
the suite is arch-neutral; only the toolchain prefix and image
differ (see `scripts/run-regression.sh`).

## Standing bar

A port is done when: the whole suite passes on the new arch at
SMP=1 and SMP=2 (and the other arches are still green), the
generic tree has zero arch branches outside `arch.h`, and
`docs/FIXES.md` has the bring-up batch entries.
