#!/bin/bash
# Inject a static riscv64 test binary into the ext4 rootfs image.
# Usage: inject-test.sh <local-binary> <name-on-image>
set -eu
BIN="$1"
NAME="$2"
IMG="${3:-sdcard-rv.img}"
debugfs -w -R "rm /$NAME" "$IMG" 2>/dev/null || true
debugfs -w -R "write $BIN $NAME" "$IMG" 2>&1 | tail -1
