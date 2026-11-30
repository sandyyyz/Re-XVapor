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

Numbers below were measured at the b23 kernel (pre-b24/b25): before
the cross-cpu TLB shootdown IPI and the ASID pool reclaim. Two of
the measured paths changed since:

- mprotect/munmap now raise an IPI to the other core on SMP=2
  (`lat_sig prot`, `lat_mmap` may read slightly higher there);
  SMP=1 is unaffected (no other online cpu to shoot).
- long-running fork/exec churn used to exhaust the ASID pool and
  degrade every mm past it to permanent flush-on-switch (asid 0)
  -- `lat_proc`/`lat_ctx` numbers taken deep into a run were
  measured in that degraded state and should only IMPROVE now
  that the pool is reclaimed (b25).

A re-run of the suite on the current kernel refreshes the table;
the mechanics above (script, calibration, port notes) are
unchanged.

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
| lat_tcp (localhost)           | 265.2 usec        | 271.8 usec        |
| lat_udp (localhost)           | 271.0 usec        | 171.6 usec        |
| lat_connect (localhost)       | 154.7 usec        | 85.2 usec         |
| bw_tcp (localhost)            | 0.84 MB/sec       | 0.21 MB/sec       |
| bw_udp (localhost, 2k msgs)   | 20.3 MB/sec       | 19.6 MB/sec       |
| bw_file_rd (16MB, io_only)    | 16.78 MB/sec      | 16.78 MB/sec      |
| lat_fs (0k create/del/ucov)   | 83/73/96 usec     | 80/70/87 usec     |
| mhz                           | 5607 MHz          | 5483 MHz          |

Numbers are TCG-emulated host-timer readings, not hardware; treat them
as relative figures for the kernel's syscall/vm/ipc paths. `mhz` runs
first in the suite but is flaky there (a timer tick during its
calibration loop aborts it with "System too busy"); the values above
come from back-to-back standalone runs directly after boot.

lat_unix/bw_unix need only socketpair(AF_UNIX, SOCK_STREAM, 0); the
AF_INET localhost benchmarks run on the loopback socket stack added in
backlog batch 9 part 4 (socket/bind/listen/accept/connect, UDP
datagrams, all 127.0.0.1-only -- see docs/FIXES.md). lat_rpc stays
skipped: it needs sunrpc's clnt_create.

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
- **lib_tcp.c / lib_udp.c**: the portmapper (pmap) calls are gone
  (direct ports via negative XACT/DATA/CONNECT constants, which
  lmbench uses to bypass the portmapper); `gethostbyname("localhost")`
  is replaced by a direct loopback `sockaddr_in`. `udp_done()` was
  patched to return `int`.
- **bw_udp.c**: two upstream bugs fixed for the loopback kernel.
  (1) The client sent the control words in host byte order while the
  server read them with `ntohl`, so on little-endian the server
  computed a garbage msize (2048 read as 524288) and `sendto` failed
  with EMSGSIZE; the port sends the control in network order.
  (2) `nbytes = state->move` ran once per call, not per iteration --
  from iteration 2 on the client spammed control datagrams without
  reading any data. On real UDP that only skews the result (the
  unreceived datagrams are dropped); against a loopback socket with
  flow control it deadlocks both sides (each receive queue full, each
  peer blocked in sendto). The port resets `nbytes` per iteration.
  Also: a short (<16-byte) datagram (the `-S` shutdown probe) makes
  the server exit cleanly instead of decoding it as a garbage control
  and looping forever on a bogus msize.
- **bw_udp `-m` is a plain `atoi()` number**: `-m 2k` parses as 2
  BYTES (not 2KB!) and with the default 10MB move degenerates into 5
  million micro-datagrams that never finish. The suite runs
  `bw_udp -m 2048` (also under the kernel's 4064-byte datagram cap).
- `getopt.c` from lmbench's own lib is linked in.

## Skipped components and why

- **lat_rpc** alone stays skipped from the socket suite: it needs
  sunrpc (`clnt_create`). lat_tcp, lat_udp, bw_tcp, bw_udp and
  lat_connect are in the suite since backlog batch 9 part 4 (loopback
  AF_INET: socket/bind/listen/accept(4)/connect/sendto/recvfrom/
  shutdown; UDP datagrams capped at 4064 bytes with a 16-deep receive
  queue -- a full queue blocks the sender instead of dropping, a
  documented deviation from real UDP).
- **lat_ctx**: in the suite. (It needs only pipes -- the earlier
  "needs shared anonymous memory" note was a misread; this lmbench
  release's lat_ctx is a pipe ring, not a shared-memory ring.)
- **lat_fcntl**: in the suite (the kernel grew POSIX record locks:
  F_GETLK/F_SETLK/F_SETLKW, path-keyed, F_SETLKW in one-tick slices).
- **lat_mem_rd**: in the suite at a bounded 8MB working set; the full
  table walks up to 512MB and takes hours under TCG. Run it manually
  with a bigger size if needed.
- **lat_syscall fstat mode**: in the suite.

## loongarch port (b33 kernel, TCG, QEMU 8.2, ENOUGH=200000, SMP=1)

Same suite on the loongarch64 port (`ARCH=loongarch scripts/run-bench.sh`;
`-machine virt`, virtio-blk-pci-transitional, dual /lib64+/lib loader
copies). Measured at the b33 kernel, which carries the wakeup-priority
fix below -- without it lat_udp read 200383 usec (exactly 2 ticks) and
bw_udp 0.16 MB/s: a tick-preempted CPU-bound spinner (the benchmp
mediator's l_overhead gettimeofday calibration) stayed ahead of every
event-woken IPC thread in the FIFO runnable queue, so each round-trip
leg paid one full 100ms slice.

| benchmark                     | loongarch SMP=1   |
|-------------------------------|-------------------|
| mhz                           | 4436 MHz          |
| lat_syscall null              | 1.90 usec         |
| lat_syscall read              | 2.60 usec         |
| lat_syscall write             | 2.42 usec         |
| lat_syscall open/close        | 92.2 usec         |
| lat_syscall fstat             | 56.9 usec         |
| lat_syscall stat              | 65.3 usec         |
| lat_pipe                      | 237.7 usec        |
| lat_unix                      | 243.0 usec        |
| lat_proc fork                 | 10.94 msec        |
| lat_proc exec                 | 176.0 msec        |
| lat_proc shell                | 644.2 msec        |
| lat_sig catch                 | 34.6 usec         |
| lat_sig install               | 3.42 usec         |
| lat_sig prot                  | 9.67 usec         |
| lat_ctx (2/4/8 procs, 128k)   | 40.7/43.3/48.7 usec |
| lat_fcntl                     | 34.4 usec         |
| lat_pagefault                 | 816.6 usec        |
| lat_mmap (4MB, file-backed)   | 21990 (raw row)   |
| lat_mem_rd (32KB / 8MB)       | 2.63 / 7.12 nsec  |
| bw_mem rd (1MB)               | 26.2 GB/sec       |
| bw_mem wr (1MB)               | 24.5 GB/sec       |
| bw_mem bcopy (1MB)            | 7.6 GB/sec        |
| bw_pipe                       | 1.32 MB/sec       |
| bw_unix                       | 1.49 MB/sec       |
| lat_tcp (localhost)           | 241.5 usec        |
| lat_udp (localhost)           | 377.4 usec        |
| lat_connect (localhost)       | 35.8 usec         |
| bw_tcp (localhost)            | 0.91 MB/sec       |
| bw_udp (localhost, 2k msgs)   | 13.0 MB/sec       |
| bw_file_rd (16MB, io_only)    | 16.78 MB/sec      |
| lat_fs (0k create/del/ucov)   | 52/45/53 usec     |

Notes:

- lat_udp after the wakeup-priority fix: 200383 -> 377 usec (530x),
  bw_udp 0.16 -> 13.0 MB/s (81x). The whole-suite runtime dropped
  enough that lat_udp/bw_udp no longer push the run against the
  BENCH_TIMEOUT (the pre-fix suite spent ~35 minutes just waiting
  out spinner slices inside the UDP benches).
- bw_file_rd and lat_fs completed in a follow-up targeted run (the
  7200s whole-suite budget ran out inside lat_fs; rows above are
  the 0k..10k sizes).
- loongarch lat_syscall numbers are *lower* than the b23 riscv rows
  (1.9 vs 11 usec): TCG's loongarch target emulates a leaner trap
  path and the b33 kernel is seven scheduler batches newer -- treat
  cross-arch numbers as independent measurements, not a ranking.
- Known issue (pre-b33, loongarch): lat_fcntl's tempnam/unlink
  cleanup logs `ext4_vunlink error! r=-22` x4 (EINVAL) -- the
  measurement itself is unaffected; the unlink path needs a look.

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
