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

## Ported benchmarks and results (TCG, QEMU 8.2, ENOUGH=200000)

| benchmark                     | SMP=1             | SMP=2             |
|-------------------------------|-------------------|-------------------|
| lat_syscall null              | 10.96 usec        | 11.08 usec        |
| lat_syscall read              | 13.79 usec        | 13.82 usec        |
| lat_syscall write             | 12.50 usec        | 12.78 usec        |
| lat_syscall open/close        | 124.2 usec        | 130.2 usec        |
| lat_syscall fstat             | 70.7 usec         | 73.2 usec         |
| lat_syscall stat              | 71.0 usec         | 74.8 usec         |
| lat_pipe                      | 256.1 usec        | 259.4 usec        |
| lat_unix                      | 257.9 usec        | 256.5 usec        |
| lat_proc fork                 | 9.16 msec         | 9.27 msec         |
| lat_proc exec                 | 130.7 msec        | 128.4 msec        |
| lat_proc shell                | 436.5 msec        | 450.0 msec        |
| lat_sig catch                 | 46.2 usec         | 45.3 usec         |
| lat_sig install               | 14.5 usec         | 14.8 usec         |
| lat_sig prot                  | 31.0 usec         | 32.0 usec         |
| lat_ctx (2/4/8 procs, 128k)   | 19.5/16.3/16.4 usec | 51.5/25.6/19.3 usec |
| lat_fcntl                     | 55.2 usec         | 57.0 usec         |
| lat_pagefault                 | 697.8 usec        | 757.2 usec        |
| lat_mmap (4MB, file-backed)   | 34.5 usec/cycle   | 40.3 usec/cycle   |
| lat_mem_rd (32KB / 8MB)       | 2.00 / 5.60 nsec | 2.05 / 5.49 nsec |
| bw_mem rd                     | 31.2 GB/sec       | 31.4 GB/sec       |
| bw_mem wr                     | 45.8 GB/sec       | 46.1 GB/sec       |
| bw_mem bcopy                  | 8.1 GB/sec        | 8.2 GB/sec        |
| bw_pipe                       | 0.95 MB/sec       | 0.99 MB/sec       |
| bw_unix                       | 0.97 MB/sec       | 0.95 MB/sec       |
| bw_file_rd (16MB, io_only)    | 16.78 MB/sec      | 16.78 MB/sec      |
| lat_fs (0k create/del/ucov)   | 83/73/96 usec     | 80/70/87 usec     |
| mhz                           | 5607 MHz          | 5483 MHz          |

Numbers are TCG-emulated host-timer readings, not hardware; treat them
as relative figures for the kernel's syscall/vm/ipc paths. `mhz` runs
first in the suite but is flaky there (a timer tick during its
calibration loop aborts it with "System too busy"); the values above
come from back-to-back standalone runs directly after boot.

lat_unix/bw_unix need only socketpair(AF_UNIX, SOCK_STREAM, 0) plus
read/write/close/kill semantics, all of which the kernel implements
(see docs/FIXES.md, backlog batch 9). No TCP/UDP, connect(2),
shutdown(2) or socket options exist -- the rest of the socket suite
stays skipped.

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

- **Network socket benchmarks** (lat_tcp, lat_udp, bw_tcp,
  lat_connect, lat_rpc, ...): no network stack or socket()/connect()
  syscalls. lat_unix/bw_unix are in the suite: they only need
  socketpair(AF_UNIX, SOCK_STREAM) (implemented as a pair of
  cross-connected pipes).
- **lat_ctx**: in the suite. (It needs only pipes -- the earlier
  "needs shared anonymous memory" note was a misread; this lmbench
  release's lat_ctx is a pipe ring, not a shared-memory ring.)
- **lat_fcntl**: in the suite (the kernel grew POSIX record locks:
  F_GETLK/F_SETLK/F_SETLKW, path-keyed, F_SETLKW in one-tick slices).
- **lat_mem_rd**: in the suite at a bounded 8MB working set; the full
  table walks up to 512MB and takes hours under TCG. Run it manually
  with a bigger size if needed.
- **lat_syscall fstat mode**: in the suite.

## Known-benign runtime noise

- `syscall 233` (`madvise`) and `435` (`clone3`) probes from glibc:
  ENOSYS, ignored, harmless. (`setitimer`/`getitimer`/`rt_sigsuspend`
  are implemented since b9-2: glibc's `alarm()` no longer prints a
  WARN per benchmp round -- a full run used to produce ~56k of them.)

## Environment notes

- The tick timer runs at 10Hz (`TICKS_PER_SECOND`), so sleep/timeout
  granularity is 100ms and sub-tick sleeps return early.
- Console writes are slow; anything printing from inside a measured
  loop distorts its numbers (the benchmarks are quiet by design).
- Every run starts from `scripts/sdcard-rv.img.pristine`; a dirty image
  from a previous `poweroff -f` makes `exec` fail with EPERM.
