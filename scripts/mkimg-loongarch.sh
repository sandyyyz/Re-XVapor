#!/usr/bin/env bash
# Build the loongarch sdcard image from the pristine riscv image:
# the directory skeleton (/musl, /glibc, /bin, ...) is shared, but
# the two busybox binaries init execs must be LOONGARCH binaries
# (the pristine image carries riscv ones).
# Usage: scripts/mkimg-loongarch.sh [output image]
set -euo pipefail
ROOT="$(git rev-parse --show-toplevel)"
OUT="${1:-$ROOT/sdcard-loong.img}"
SRC="$ROOT/scripts/sdcard-rv.img.pristine"
BB="$ROOT/scripts/busybox-loong64-static"

[ -f "$SRC" ] || { echo "missing $SRC (run scripts/run-regression.sh once)"; exit 1; }
[ -x "$BB" ] || { echo "missing $BB"; exit 1; }

cp "$SRC" "$OUT"
# debugfs write fails silently if the target exists: rm first
for p in /musl/busybox /glibc/busybox; do
    debugfs -w -R "rm $p" "$OUT" >/dev/null 2>&1 || true
    debugfs -w -R "write $BB $p" "$OUT" >/dev/null
    echo "installed $p ($(stat -c%s "$BB") bytes)"
done

# /bin carries the riscv image's per-applet binaries (8.8MB each):
# replace them all with hardlinks to one loongarch busybox -- the
# multicall binary dispatches on argv[0], and hardlinks share the
# inode, so the image grows by one binary, not 400.
# debugfs' plain `ls` prints a multi-column grid (names lost to
# awk $NF); `ls -p` prints one slash-separated record per entry
applets=$(debugfs -R "ls -p /bin" "$OUT" 2>/dev/null | awk -F/ 'NF>5 {print $6}' | grep -v -E '^(\.|\.\.)$')
for a in $applets; do
    debugfs -w -R "rm /bin/$a" "$OUT" >/dev/null 2>&1 || true
done
debugfs -w -R "write $BB /bin/busybox" "$OUT" >/dev/null
for a in $applets; do
    [ "$a" = "busybox" ] && continue
    debugfs -w -R "link /bin/busybox /bin/$a" "$OUT" >/dev/null 2>&1 || true
done
echo "installed /bin/busybox + $(echo "$applets" | wc -l) applet hardlinks"
