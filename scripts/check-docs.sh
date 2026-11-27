#!/usr/bin/env bash
# check-docs.sh: keep the hand-written docs honest against the tree.
#
# Docs rot because numbers get synced by hand. This checks every
# statically-checkable figure against its single source of truth:
#
#   docs/README figure        source of truth
#   ------------------------  ------------------------------------
#   syscall count             scripts/syscall.tbl (via sysgen.sh's parsing)
#   regression test count     TESTS=() in scripts/run-regression.sh
#   per-batch checkpoint cnt  left alone: only known after a run, and the
#                             FIXES/README "NNN/NNN" entries are batch-time
#                             records (they describe a point in history)
#
# Also: docs/syscalls.md, if present, must be exactly what
# scripts/gen-syscalls-doc.sh would emit (run "make syscalls-doc" to
# refresh it after editing scripts/syscall.tbl).
#
# Usage: scripts/check-docs.sh    (or: make doccheck)
set -euo pipefail
ROOT="$(git rev-parse --show-toplevel)"
cd "$ROOT"
fail=0
note() { echo "doccheck: $*"; }

# ---- syscall count ----------------------------------------------------
# sysgen.sh's own notion of an entry: a non-comment line whose 3rd field
# starts with sys_
tbl=scripts/syscall.tbl
readarray -t sys_rows < <(grep -v '^\s*#' "$tbl" | awk 'NF>=3 && $3 ~ /^sys_/')
n_sys=${#sys_rows[@]}

# README states it as "NNN 个系统调用" (Chinese) -- check every
# occurrence, EXCEPT batch-time records: lines carrying a batch
# marker like （b15）/(b22) describe a point in history and are
# allowed to hold old numbers
readarray -t hits < <(grep -E '[0-9]+ *个系统调用' README.md | grep -Ev '[（(]b[0-9]' | grep -oE '[0-9]+ *个系统调用' || true)
if [ ${#hits[@]} -eq 0 ]; then
  note "FAIL: README no longer states the syscall count ('NNN 个系统调用')"
  fail=1
else
  for h in "${hits[@]}"; do
    n=$(echo "$h" | grep -oE '[0-9]+')
    if [ "$n" != "$n_sys" ]; then
      note "FAIL: README says '$h' but scripts/syscall.tbl has $n_sys syscalls"
      fail=1
    fi
  done
fi

# ---- regression test count --------------------------------------------
readarray -t tests < <(sed -n 's/^TESTS=(\(.*\))/\1/p' scripts/run-regression.sh \
                        | tr ' ' '\n' | grep -v '^$')
n_tests=${#tests[@]}
if [ "$n_tests" -lt 5 ]; then
  # sanity: the TESTS=() parse failed (script edited?)
  note "FAIL: could not parse TESTS=() out of scripts/run-regression.sh"
  fail=1
fi
readarray -t hits < <(grep -E '[0-9]+ *项( *回归)?测试' README.md | grep -Ev '[（(]b[0-9]' | grep -oE '[0-9]+ *项( *回归)?测试' || true)
if [ ${#hits[@]} -eq 0 ]; then
  note "FAIL: README no longer states the regression test count ('NNN 项测试')"
  fail=1
else
  for h in "${hits[@]}"; do
    n=$(echo "$h" | grep -oE '[0-9]+')
    if [ "$n" != "$n_tests" ]; then
      note "FAIL: README says '$h' but run-regression.sh runs $n_tests tests"
      fail=1
    fi
  done
fi

# the directory should hold one .c per TESTS entry
n_src=$(ls user/test/regression/*_test.c 2>/dev/null | wc -l)
if [ "$n_src" != "$n_tests" ]; then
  note "FAIL: $n_tests in TESTS=() but $n_src *_test.c files under user/test/regression/"
  fail=1
fi

# ---- generated docs are fresh ------------------------------------------
if [ -f docs/syscalls.md ]; then
  scripts/gen-syscalls-doc.sh --check || fail=1
else
  note "note: docs/syscalls.md absent (run: make syscalls-doc)"
fi

# ---- every doc linked from README exists -------------------------------
while read -r doc; do
  [ -e "$doc" ] || { note "FAIL: README links $doc but it does not exist"; fail=1; }
done < <(grep -oE '\]\((docs/[^)#]+)\)' README.md | sed 's/^](//;s/)$//')

if [ "$fail" -eq 0 ]; then
  note "OK: syscall count $n_sys, test count $n_tests, docs fresh"
fi
exit $fail
