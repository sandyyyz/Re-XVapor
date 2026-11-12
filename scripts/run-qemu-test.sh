#!/bin/bash
# Headless QEMU test harness for Re-XVapor.
# Usage: run-qemu-test.sh <command-file> <output-log> [timeout]
# Each line of <command-file> is typed into the busybox shell after boot.
set -u
CMD_FILE="$1"
OUT_LOG="$2"
TMO="${3:-90}"
SMP="${QEMU_SMP:-1}"  # CPU count; 2+ requires a kernel built with SMP=1

rm -f "$OUT_LOG"
{
  sleep 8   # wait for boot + shell
  while IFS= read -r line; do
    echo "$line"
    sleep 3
  done < "$CMD_FILE"
  sleep 2
  echo "poweroff -f"
  sleep 5
} | timeout "$TMO" qemu-system-riscv64 \
    -machine virt -bios default -kernel build/kernel/kernel \
    -m 1G -smp "$SMP" -nographic \
    -drive file=sdcard-rv.img,if=none,format=raw,id=x0 \
    -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0 \
    -no-reboot > "$OUT_LOG" 2>&1

# exit code 0/124 both acceptable (124 = our own poweroff may kill qemu)
echo "--- qemu session ended (log: $OUT_LOG, $(wc -l < "$OUT_LOG") lines) ---"
