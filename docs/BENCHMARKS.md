# lmbench 3.0-a9 on Re-XVapor

A portable subset of lmbench 3.0-a9, cross-compiled for riscv64 and
statically linked, runs unmodified-in-spirit against the Re-XVapor
kernel under QEMU (`-machine virt`, TCG emulation). The port lives in
`bench/lmbench/`; `scripts/run-bench.sh` builds everything, prepares a
fresh SD-card image and runs the whole suite in one QEMU session.

## Running

```
SMP=1 scripts/run-bench.sh            # writes build/bench-lmbench.log
SMP=2 scripts/run-bench.sh            # 2-cpu kernel build + run
ENOUGH=200000 scripts/run-bench.sh    # calibration target in usecs
BENCH_TIMEOUT=3000 scripts/run-bench.sh
```

The benchmark list runs from an on-image shell script (`/bench/run.sh`)
— the serial console input buffer could not survive 25+ minutes of
queued commands, so only a single `sh /bench/run.sh` line is typed.
`ENOUGH` defaults to 200000 (usecs): raise it for smoother medians,
lower it for quicker runs. The 16MB `/benchdata` working file is
random data, regenerated on every run.

The suite is *not* part of `scripts/run-regression.sh`: benchmarks are
long and self-calibrating. Expect roughly 30–40 minutes at the default
settings under TCG on one CPU.

## Ported benchmarks and results (SMP=1, TCG, QEMU 8.2)

| benchmark                     | result                              |
|-------------------------------|-------------------------------------|
| lat_syscall null              | 11.65 usec                         |
| lat_syscall read              | 16.96 usec                         |
| lat_syscall write             | 13.44 usec                         |
| lat_syscall open/close        | 127.06 usec                        |
| lat_syscall stat              | 76.35 usec                         |
| lat_pipe                      | 259.30 usec                        |
| lat_proc fork                 | 9.99 msec                         |
| lat_proc exec                 | 126.6 msec                        |
| lat_proc shell                | 422.8 msec                        |
| lat_sig catch                 | 21.77 usec                         |
| lat_sig install               | 16.13 usec                         |
| lat_sig prot                  | 33.37 usec                         |
| lat_pagefault                 | 685.0 usec                         |
| lat_mmap (4MB, file-backed)   | 34.7 usec per cycle                |
| bw_mem rd                     | 28.6 GB/sec                        |
| bw_mem wr                     | 44.4 GB/sec                        |
| bw_mem bcopy                  | 7.9 GB/sec                         |
| bw_pipe                       | 0.94 MB/sec                        |
| bw_file_rd (16MB, io_only)    | 16.78 MB/sec                       |
| lat_fs                        | ~8.5 usec per create+delete        |
| mhz                           | 5537 MHz                           |

Numbers are TCG-emulated host-timer readings, not hardware; treat them
as relative figures for the kernel's syscall/vm/ipc paths.

## Port changes (vs. lmbench 3.0-a9 sources)

- **bench.h**: the `<rpc/rpc.h>` / `<rpc/pmap_prot.h>` includes are
  dropped (no RPC on the target); the few rpcgen declarations are kept
  behind `#ifndef NO_PORTMAPMER`-style guards.
- **lib_timing.c**: `select()` is replaced by `poll(2)`-style waiting
  via `pipe_poll()` on `ppoll` (the kernel implements `ppoll`, not
  `select`/`poll`).
- **lib_timing.c `benchmp_interval`**: upstream never assigned the
  local `double result` (it worked on Linux by luck of stack garbage);
  the port initializes it from `usecs_spent()`.
- **lat_pagefault.c**: `msync()` failure is non-fatal (the syscall is
  not implemented; the pages are already read in).
- **lat_sig.c `bench_prot`**: reports the raw protection-fault round
  trip. Upstream subtracts the send/catch baseline, but our `kill()`
  walks the proc table under per-entry locks and costs more than the
  whole fault-delivery round trip, so the subtraction clamped to zero
  and `micro()` printed nothing. The two catch benchmp passes are
  skipped accordingly (this also cuts the benchmark's runtime to a
  third).
- `getopt.c` from lmbench's own lib is linked in.

## Skipped components and why

- **lat_ctx**: needs `MAP_SHARED|MAP_ANONYMOUS` memory shared across
  `fork()`. Re-XVapor's fork copies address spaces eagerly; there is no
  shared anonymous mapping, so the context-switch ping-pong cannot be
  built.
- **All socket benchmarks** (lat_unix, lat_tcp, lat_udp, bw_tcp,
  lat_connect, lat_rpc, ...): no socket syscalls in the kernel.
- **lat_fcntl**: fcntl record locking is not implemented.
- **lat_mem_rd**: functional, but the full latency table walks working
  sets up to 512MB under a 10Hz timer — hours under TCG. Not in the
  default suite; run manually with a smaller size if needed, e.g.
  `lat_mem_rd 8m 128`.
- **lat_syscall fstat mode**: works but is not in the suite (open/close
  and stat already cover the file paths).

## Known-benign runtime noise

- `syscall 103: unknown` (`setitimer`, ENOSYS): glibc's `alarm()` used
  by benchmp timing falls back gracefully. Expect tens of thousands of
  these WARN lines in a full run — filter with
  `grep -av '\[WARN\]'`.
- `syscall 233` (`madvise`) and `435` (`clone3`) probes from glibc:
  ignored, harmless.

## Environment notes

- The tick timer runs at 10Hz (`TICKS_PER_SECOND`), so sleep/timeout
  granularity is 100ms and sub-tick sleeps return early.
- Console writes are slow; anything printing from inside a measured
  loop distorts its numbers (the benchmarks are quiet by design).
- Every run starts from `scripts/sdcard-rv.img.pristine`; a dirty image
  from a previous `poweroff -f` makes `exec` fail with EPERM.
