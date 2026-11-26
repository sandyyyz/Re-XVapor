#!/bin/bash
# Headless QEMU test harness for Re-XVapor.
# Usage: run-qemu-test.sh <command-file> <output-log> [timeout]
# Each line of <command-file> is typed into the busybox shell after boot.
# QEMU_ARCH selects the machine (default riscv); QEMU_IMAGE overrides
# the disk image; QEMU_SMP the cpu count (2+ needs a kernel built with
# SMP=1); QEMU_BOOT_WAIT tunes the post-boot settle time.
set -u
CMD_FILE="$1"
OUT_LOG="$2"
TMO="${3:-90}"
ARCH="${QEMU_ARCH:-riscv}"
SMP="${QEMU_SMP:-1}"
BOOT_WAIT="${QEMU_BOOT_WAIT:-8}"

case "$ARCH" in
riscv)
    QEMU=qemu-system-riscv64
    MACH=(-machine virt -bios default)
    DRIVE=(-drive file="${QEMU_IMAGE:-sdcard-rv.img}",if=none,format=raw,id=x0
           -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0)
    ;;
loongarch)
    QEMU=qemu-system-loongarch64
    MACH=(-machine virt)
    DRIVE=(-drive file="${QEMU_IMAGE:-sdcard-loong.img}",if=none,format=raw,id=x0
           -device virtio-blk-pci-transitional,drive=x0)
    # loongarch boots slower: the ext4 journal recovery on the sdcard
    # adds ~8s over the riscv boot
    BOOT_WAIT="${QEMU_BOOT_WAIT:-16}"
    ;;
*)
    echo "run-qemu-test.sh: unknown QEMU_ARCH '$ARCH'"; exit 2 ;;
esac

rm -f "$OUT_LOG"
{
  sleep "$BOOT_WAIT"   # wait for boot + shell
  while IFS= read -r line; do
    echo "$line"
    sleep 3
  done < "$CMD_FILE"
  sleep 2
  echo "poweroff -f"
  sleep 5
} | timeout "$TMO" "$QEMU" \
    "${MACH[@]}" -kernel build/kernel/kernel \
    -m 1G -smp "$SMP" -nographic \
    "${DRIVE[@]}" -net none -no-reboot > "$OUT_LOG" 2>&1

# exit code 0/124 both acceptable (124 = our own poweroff may kill qemu)
echo "--- qemu session ended (log: $OUT_LOG, $(wc -l < "$OUT_LOG") lines) ---"
