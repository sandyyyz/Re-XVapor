#!/bin/bash
# lmbench 3.0-a9 (ported subset) runner for Re-XVapor.
#
# Builds the kernel and the benchmark suite, prepares a fresh SD card
# image, runs every ported benchmark in one QEMU session and saves the
# output. Not part of the regression suite: benchmarks are long and
# self-calibrating; see docs/BENCHMARKS.md for the ported set, skipped
# components and known kernel-syscall gaps.
#
# Usage: [ARCH=riscv|loongarch] [SMP=n] [ENOUGH=usecs] [BENCH_TIMEOUT=s] scripts/run-bench.sh [log]
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

ARCH="${ARCH:-riscv}"
case "$ARCH" in
riscv)
    QEMU=qemu-system-riscv64
    QMACH=(-machine virt -bios default)
    QDEV=(-device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0)
    IMAGE=sdcard-rv.img
    # the loader copies are for the odd non-static piece; PT_INTERP is /lib
    LIBDIR=/lib
    LD_SO=ld-linux-riscv64-lp64d.so.1
    GLIBC_DIR=/usr/riscv64-linux-gnu/lib
    BOOT_WAIT=8
    ;;
loongarch)
    QEMU=qemu-system-loongarch64
    QMACH=(-machine virt)
    QDEV=(-device virtio-blk-pci-transitional,drive=x0)
    IMAGE=sdcard-loong.img
    # Ubuntu 24's loongarch gcc bakes PT_INTERP=/lib64 (the lp64d ABI
    # moved); ld.so still searches /lib -- drop the libs in both
    LIBDIR=/lib64
    LD_SO=ld-linux-loongarch-lp64d.so.1
    GLIBC_DIR=/usr/loongarch64-linux-gnu/lib
    # loongarch boots slower: the ext4 journal recovery on the sdcard
    # adds ~8s over the riscv boot
    BOOT_WAIT=16
    ;;
*)
    echo "run-bench.sh: unknown ARCH '$ARCH'"; exit 2 ;;
esac
OUT="${1:-build/bench-lmbench-$ARCH.log}"
SMPN="${SMP:-1}"
ENOUGH="${ENOUGH:-200000}"
TIMEOUT="${BENCH_TIMEOUT:-4500}"
DATA_MB="${DATA_MB:-16}"
BENCH_DIR=bench/lmbench/build

echo "==> building kernel (ARCH=$ARCH SMP=$SMPN)"
if [ "$SMPN" -gt 1 ]; then
    make all ARCH="$ARCH" SMP=1 CPUS="$SMPN" >/dev/null
else
    make all ARCH="$ARCH" >/dev/null
fi

echo "==> building lmbench subset"
make -C bench/lmbench clean ARCH="$ARCH" >/dev/null
make -C bench/lmbench ARCH="$ARCH" >/dev/null

echo "==> preparing image (fresh copy + ${DATA_MB}MB bench data)"
DDATA="$(mktemp /tmp/opencode/benchdata.XXXXXX)"
dd if=/dev/urandom of="$DDATA" bs=1M count="$DATA_MB" status=none
cp "scripts/${IMAGE}.pristine" "$IMAGE"
INJ="$(mktemp /tmp/opencode/bench-inj.XXXXXX)"
SCRIPT="$(mktemp /tmp/opencode/bench-script.XXXXXX)"
{
    echo "#!/bin/sh"
    echo "export ENOUGH=$ENOUGH"
    echo 'export PATH=/bench:$PATH'
    echo 'i=0; while [ $i -lt 5 ]; do mhz && break; i=$((i+1)); done'
    echo 'lat_syscall null'
    echo 'lat_syscall read'
    echo 'lat_syscall write'
    echo 'lat_syscall open /benchdata'
    echo 'lat_syscall fstat /benchdata'
    echo 'lat_syscall stat /benchdata'
    echo 'lat_pipe'
    echo 'lat_unix'
    echo 'lat_proc fork'
    echo 'lat_proc exec'
    echo 'lat_proc shell'
    echo 'lat_sig catch'
    echo 'lat_sig install'
    echo 'lat_sig prot /benchdata'
    echo 'lat_ctx -s 128 2 4 8'
    echo 'lat_fcntl'
    echo 'lat_pagefault /benchdata'
    echo 'lat_mmap 4m /benchdata'
    echo 'lat_mem_rd 8m 128'
    echo 'bw_mem 1m rd'
    echo 'bw_mem 1m wr'
    echo 'bw_mem 1m bcopy'
    echo 'bw_pipe'
    echo 'bw_unix'
    echo 'lat_tcp -s'
    echo 'sleep 1'
    echo 'lat_tcp localhost'
    echo 'lat_tcp -S localhost'
    echo 'lat_udp -s'
    echo 'sleep 1'
    echo 'lat_udp localhost'
    echo 'lat_udp -S localhost'
    echo 'lat_connect -s'
    echo 'sleep 1'
    echo 'lat_connect localhost'
    echo 'lat_connect -S localhost'
    echo 'bw_tcp -s'
    echo 'sleep 1'
    echo 'bw_tcp localhost'
    echo 'bw_tcp -S localhost'
    # bw_udp -m is a plain atoi() number (NOT a bytes() suffix string:
    # "-m 2k" parses as 2 bytes and 5M+ micro-datagrams never finish);
    # 2048 stays under the kernel's 4064-byte datagram cap
    echo 'bw_udp -s'
    echo 'sleep 1'
    echo 'bw_udp -m 2048 localhost'
    echo 'bw_udp -S localhost'
    echo 'bw_file_rd 16m io_only /benchdata'
    echo 'lat_fs'
    echo 'poweroff -f'
} > "$SCRIPT"
{
    echo 'mkdir /bench'
    echo "mkdir $LIBDIR"
    echo "write $GLIBC_DIR/$LD_SO $LIBDIR/$LD_SO"
    echo "write $GLIBC_DIR/libc.so.6 $LIBDIR/libc.so.6"
    echo "write $GLIBC_DIR/libm.so.6 $LIBDIR/libm.so.6"
    if [ "$ARCH" = loongarch ]; then
        # ld.so's baked search path still looks in /lib on loongarch
        echo 'mkdir /lib'
        echo "write $GLIBC_DIR/$LD_SO /lib/$LD_SO"
        echo "write $GLIBC_DIR/libc.so.6 /lib/libc.so.6"
        echo "write $GLIBC_DIR/libm.so.6 /lib/libm.so.6"
    fi
    echo "write $DDATA /benchdata"
    echo "write $BENCH_DIR/hello /tmp/hello"
    echo "write $SCRIPT /bench/run.sh"
    for b in lat_syscall lat_pipe lat_proc lat_sig lat_pagefault lat_mmap \
             lat_mem_rd bw_mem bw_pipe bw_file_rd lat_fs mhz lat_ctx lat_fcntl \
             lat_unix bw_unix lat_tcp lat_udp lat_connect bw_tcp bw_udp; do
        echo "write $BENCH_DIR/$b /bench/$b"
    done
} > "$INJ"
debugfs -w -f "$INJ" "$IMAGE" >/dev/null 2>&1
rm -f "$INJ"

echo "==> running QEMU benchmark session (timeout ${TIMEOUT}s, arch=$ARCH, smp=$SMPN)"
# One typed line only: the benchmark list runs from the on-image script,
# the serial input buffer could never survive 25 minutes of queued lines
printf '%s\n' 'sh /bench/run.sh' > /tmp/opencode/bench-cmd.txt
rm -f "$OUT"
{
  sleep "$BOOT_WAIT"
  cat /tmp/opencode/bench-cmd.txt
  sleep 5
} | timeout "$TIMEOUT" "$QEMU" \
    "${QMACH[@]}" -kernel build/kernel/kernel \
    -m 1G -smp "$SMPN" -nographic \
    -drive file="$IMAGE",if=none,format=raw,id=x0 \
    "${QDEV[@]}" -net none \
    -no-reboot > "$OUT" 2>&1

rm -f "$SCRIPT" "$DDATA" /tmp/opencode/bench-cmd.txt
echo "--- benchmarks done (log: $OUT) ---"
echo "results:"
grep -aE 'Simple|Process|Signal handler|Protection|Pagefaults|Pipe bandwidth|Pipe latency|MHz|^[0-9.]+ +[0-9.]+$|latency using|connection cost|bandwidth using|MB/sec' "$OUT" | head -50
