#!/usr/bin/env bash
# Re-XVapor full regression run:
#   builds the kernel, injects the regression tests into the sdcard
#   image (from a backup copy), boots QEMU and runs everything.
# Usage: scripts/run-regression.sh [sdcard image] [timeout secs]
# ARCH=loongarch runs the same suite on the loongarch port (cross
# toolchain + loongarch busybox image; the fixtures and the
# fp-concurrency asm go through per-arch paths).
set -euo pipefail

ARCH="${ARCH:-riscv}"
IMAGE="${1:-$( [ "$ARCH" = loongarch ] && echo sdcard-loong.img || echo sdcard-rv.img )}"
# SMP mode: SMP=2 builds with secondary-hart support and runs QEMU with
# 2 CPUs (regression on the multi-core scheduling path)
SMPN="${SMP:-1}"
# the budget scales with the core count: the growing suite (23 tests
# now) plus the slower multi-core boots ran out of the flat 420s and
# the runner killed QEMU mid-sigwake
TIMEOUT="${2:-$((300 + 120 * SMPN))}"
ROOT="$(git rev-parse --show-toplevel)"
TESTS=(futex_test lifecycle_test panic_test iovec_test dirent_test backlog2_test sigwait_test exec_overlap_test exec_fail_test stress_test fault_test pthread_test fp_concur_test ppoll_test shmem_test clone_vm_test clone_flags_test madvise_test asid_test dynamic_test socketpair_test itimer_test fcntl_test sigwake_test tcp_test udp_test epoll_test)
BUILD_DIR="$ROOT/user/test/regression/build"
CMD="$(mktemp /tmp/opencode/cmd-reg.XXXXXX)"
LOG="$(mktemp /tmp/opencode/qemu-reg.XXXXXX)"

if [ "$ARCH" = loongarch ]; then
    # no bare loongarch64-linux-gnu-gcc on Ubuntu: the -14 suffix binary
    CC=loongarch64-linux-gnu-gcc-14
    # gcc-14 auto-vectorizes into LSX (EXCCODE_SXD: EUEN.SXE is off
    # and the kernel does not switch vector state) -- keep user tests
    # scalar like the kernel build (-mno-lsx -mno-lasx there)
    ARCHCFLAGS="-mno-lsx -mno-lasx"
    BACKUP="$ROOT/scripts/sdcard-loong.img.pristine"
    GLIBC_DIR=/usr/loongarch64-linux-gnu/lib
    LD_SO=ld-linux-loongarch-lp64d.so.1
    # Ubuntu 24's loongarch gcc bakes PT_INTERP=/lib64/... (the lp64d
    # ABI moved to /lib64; riscv's toolchain still uses /lib)
    LIB64DIR=/lib64
else
    CC=riscv64-linux-gnu-gcc
    ARCHCFLAGS=""
    BACKUP="$ROOT/scripts/sdcard-rv.img.pristine"
    GLIBC_DIR=/usr/riscv64-linux-gnu/lib
    LD_SO=ld-linux-riscv64-lp64d.so.1
    LIB64DIR=/lib
fi

cd "$ROOT"
echo "==> building kernel (ARCH=$ARCH SMP=$SMPN)"
# a build tree left by the OTHER arch poisons the link ("file in
# wrong format") -- always start clean
rm -rf build
if [ "$SMPN" -gt 1 ]; then
    make all ARCH="$ARCH" SMP=1 CPUS="$SMPN" >/dev/null
else
    make all ARCH="$ARCH" >/dev/null
fi

mkdir -p "$BUILD_DIR"
echo "==> building regression tests"
for t in "${TESTS[@]}"; do
    extra=""
    [ "$t" = "pthread_test" ] && extra="-lpthread"
    [ "$t" = "fp_concur_test" ] && extra="-lpthread"
    # dynamic_test is the dynamic-linking regression: glibc PIE against
    # the in-image /lib, exercising PT_INTERP + MAP_FIXED + lazy exec faults
    [ "$t" = "dynamic_test" ] && extra="-lm -static=false"
    if [ "$t" = "dynamic_test" ]; then
        "$CC" $ARCHCFLAGS -O2 -w \
            -o "$BUILD_DIR/$t" "user/test/regression/$t.c" -lm
    else
        "$CC" $ARCHCFLAGS -static -O2 -w $extra \
            -o "$BUILD_DIR/$t" "user/test/regression/$t.c"
    fi
done

# Repeated debugfs rm+write on a live image corrupts ext4 metadata
# (observed: eftype=0 assertion in lwext4, dead binaries). Always
# start from a pristine copy of the stock image instead.
if [ ! -f "$BACKUP" ]; then
    if [ "$ARCH" = loongarch ]; then
        # the loongarch pristine image is the rv pristine image with
        # the loongarch busybox swapped in (mkimg-loongarch.sh does
        # the applet hardlink dance too)
        echo "==> creating pristine loongarch image at $BACKUP"
        scripts/mkimg-loongarch.sh "$BACKUP"
    else
        echo "==> creating pristine image backup at $BACKUP"
        cp "$IMAGE" "$BACKUP"
    fi
fi
echo "==> restoring pristine image + injecting tests"
cp "$BACKUP" "$IMAGE"
# dynamic-linking support: the glibc loader + runtime libs
# (loongarch PT_INTERP is /lib64/... while ld.so searches /lib;
# riscv's PT_INTERP is /lib/...). The pristine images carry NEITHER
# directory (debugfs `cd` into a missing dir silently fails and
# the later writes land nowhere -- loongarch's /lib copy of the
# libs never existed and ld.so could not find libm.so.6)
debugfs -w -R 'mkdir /lib' "$IMAGE" >/dev/null 2>&1
debugfs -w -R "mkdir $LIB64DIR" "$IMAGE" >/dev/null 2>&1
{
    echo "cd $LIB64DIR"
    # debugfs write fails silently on an existing target: the
    # loongarch pristine image inherits the riscv pristine's /lib
    # (riscv loader + libc), so remove every target first or the
    # wrong-arch libs stay and dynamic_test's PT_INTERP open
    # ENOENTs (the loader name does differ, libc.so.6 does not)
    for rmfirst in "$LD_SO" libc.so.6 libm.so.6; do
        debugfs -w -R "rm $LIB64DIR/$rmfirst" "$IMAGE" >/dev/null 2>&1 || true
        debugfs -w -R "rm /lib/$rmfirst" "$IMAGE" >/dev/null 2>&1 || true
    done
    echo "write $GLIBC_DIR/$LD_SO $LD_SO"
    echo "write $GLIBC_DIR/libc.so.6 libc.so.6"
    echo "write $GLIBC_DIR/libm.so.6 libm.so.6"
    # on loongarch the interpreter lives in /lib64 but ld.so's baked
    # search path still looks in /lib: drop the same three files in
    # both directories (hardlink-sized cost on the debugfs side is
    # irrelevant here)
    echo "cd /lib"
    echo "write $GLIBC_DIR/$LD_SO $LD_SO"
    echo "write $GLIBC_DIR/libc.so.6 libc.so.6"
    echo "write $GLIBC_DIR/libm.so.6 libm.so.6"
} > "$ROOT/user/test/inject_lib.cmds"
debugfs -w -f "$ROOT/user/test/inject_lib.cmds" "$IMAGE" >/dev/null 2>&1
# backlog2_test needs a fast symlink at / to exercise readlinkat
debugfs -w -R 'symlink /target.link /hello.txt' "$IMAGE" >/dev/null 2>&1
# exec_overlap_test needs the overlapping-segment ELF fixtures
python3 "$ROOT/user/test/regression/gen_overlap_elfs.py" "$BUILD_DIR" "$ARCH" >/dev/null
debugfs -w -R "write $BUILD_DIR/overlap_sane.elf overlap_sane.elf" "$IMAGE" >/dev/null
debugfs -w -R "write $BUILD_DIR/overlap_inside.elf overlap_inside.elf" "$IMAGE" >/dev/null
for t in "${TESTS[@]}"; do
    # debugfs write FAILS silently if the target already exists: a
    # stale binary in the pristine image would shadow the fresh build
    # (this actually happened: an old futex_test ran for days)
    debugfs -w -R "rm /$t" "$IMAGE" >/dev/null 2>&1
    debugfs -w -R "write $BUILD_DIR/$t $t" "$IMAGE" >/dev/null
done

# Drive the suite from an on-image script, one typed line only: the
# serial input buffer drops queued lines when a slow test (the
# signal/socket suites block for seconds) still runs in the
# foreground -- /udp_test silently vanished until the driver moved
# on-image (the same lesson as run-bench.sh)
REGSH="$(mktemp /tmp/opencode/regsh.XXXXXX)"
{
    echo "#!/bin/sh"
    for t in "${TESTS[@]}"; do echo "/$t"; done
} > "$REGSH"
debugfs -w -R "rm /reg.sh" "$IMAGE" >/dev/null 2>&1
debugfs -w -R "write $REGSH reg.sh" "$IMAGE" >/dev/null
rm -f "$REGSH"

printf 'sh /reg.sh\n' > "$CMD"
# /dev/null sanity: every backgrounded busybox job redirects here
printf 'echo hi > /dev/null\nwc -c < /dev/null\n' >> "$CMD"
printf 'uname -a\nls /\n' >> "$CMD"

echo "==> running QEMU regression (timeout ${TIMEOUT}s, smp=$SMPN)"
if ! QEMU_ARCH="$ARCH" QEMU_IMAGE="$IMAGE" QEMU_SMP="$SMPN" \
        scripts/run-qemu-test.sh "$CMD" "$LOG" "$TIMEOUT"; then
    echo "QEMU runner FAILED - see $LOG"; exit 1
fi

declare -A MARKERS=(
    [futex_test]="ALL FUTEX TESTS PASSED"
    [lifecycle_test]="ALL LIFECYCLE TESTS PASSED"
    [panic_test]="ALL PANIC TESTS SURVIVED"
    [iovec_test]="ALL IOVEC TESTS PASSED"
    [dirent_test]="ALL DIRENT TESTS PASSED"
    [backlog2_test]="ALL BACKLOG2 TESTS PASSED"
    [sigwait_test]="ALL SIGWAIT TESTS PASSED"
    [exec_overlap_test]="ALL OVERLAP TESTS PASSED"
    [stress_test]="ALL STRESS TESTS PASSED"
    [fault_test]="ALL FAULT TESTS PASSED"
    [pthread_test]="ALL PTHREAD TESTS PASSED"
    [fp_concur_test]="ALL FP CONCURRENCY TESTS PASSED"
    [ppoll_test]="ALL PPOLL TESTS PASSED"
    [shmem_test]="ALL SHMEM TESTS PASSED"
    [clone_vm_test]="ALL CLONE_VM TESTS PASSED"
    [clone_flags_test]="ALL CLONE_FLAGS TESTS PASSED"
    [madvise_test]="ALL MADVISE TESTS PASSED"
    [asid_test]="ALL ASID TESTS PASSED"
    [epoll_test]="ALL EPOLL TESTS PASSED"
    [exec_fail_test]="ALL EXEC FAIL TESTS PASSED"
    [dynamic_test]="ALL DYNAMIC TESTS PASSED"
    [socketpair_test]="ALL SOCKETPAIR TESTS PASSED"
    [itimer_test]="ALL ITIMER TESTS PASSED"
    [fcntl_test]="ALL FCNTL TESTS PASSED"
    [sigwake_test]="ALL SIGWAKE TESTS PASSED"
    [tcp_test]="ALL TCP TESTS PASSED"
    [udp_test]="ALL UDP TESTS PASSED"
)
rc=0
for t in "${TESTS[@]}"; do
    if grep -aqF "${MARKERS[$t]}" "$LOG"; then
        echo "PASS  $t"
    else
        echo "FAIL  $t (marker not found)"
        rc=1
    fi
done
FAILS=$(grep -ac '^\[FAIL\]' "$LOG" || true)
PASSES=$(grep -ac '^\[PASS\]' "$LOG" || true)
echo "-----"
echo "individual checks: $PASSES passed, $FAILS failed"
if grep -aq 'panic(' "$LOG"; then echo "KERNEL PANIC PRESENT - see $LOG"; rc=1; fi
[ "$rc" -eq 0 ] && echo "REGRESSION SUITE: ALL GREEN"
exit "$rc"
