#!/usr/bin/env bash
# gen-syscalls-doc.sh: regenerate docs/syscalls.md from the ONE
# syscall table (scripts/syscall.tbl) that sysgen.sh also reads.
# The list is generated (single source of truth); the category
# grouping and the per-category blurbs live in this script, so a
# new syscall dropped into the tbl lands in "uncategorized" until
# it is grouped here.
#
# Usage:  scripts/gen-syscalls-doc.sh          # (re)write docs/syscalls.md
#         scripts/gen-syscalls-doc.sh --check  # exit 1 if the file is stale
#         make syscalls-doc                    # same as the first form
set -euo pipefail
ROOT="$(git rev-parse --show-toplevel)"
cd "$ROOT"
tbl=scripts/syscall.tbl
out=docs/syscalls.md

# -- the categories: name-prefix regex -> (title, blurb) --
process='^(fork|clone|execve|wait|wait4|exit|exit_group|getpid|getppid|gettid|setpgid|getpgid|kill|tgkill|tkill|sched_yield|set_tid_address|set_robust_list|prlimit64|uname|sysinfo|reboot|sys_log|getuid|geteuid|getgid|setgid|setuid)$'
mem='^(sbrk|brk|mmap|munmap|mprotect|madvise|futex)$'
signal='^(sigaction|rt_sigprocmask|rt_sigsuspend|sigreturn|sigtimedwait)$'
fd='^(open|openat|close|read|write|readv|writev|pread|lseek|dup|dup3|fcntl|ioctl|getrandom|faccessat|sendfile)$'
fs='^(link|linkat|unlink|unlinkat|mkdir|mkdirat|mknod|mknodat|renameat2|chdir|getcwd|statx|fstat|fstatat|readlinkat|getdents64|utimensat|mount|umount2|statfs|sync|syncfs)$'
sock='^(socket|socketpair|bind|listen|accept|accept4|connect|getsockname|getpeername|sendto|recvfrom|setsockopt|getsockopt|shutdown)$'
time='^(times|gettimeofday|sleep|nanosleep|clock_nanosleep|clock_gettime|getitimer|setitimer|uptime)$'
dev='^(dev|ppoll|pipe)$'

emit() { # emit <regex> <title> <blurb>
  printf '%s\n' "$2"; printf '%s\n' "$3"
  grep -v '^\s*#' "$tbl" | awk -v re="^($1)$" 'NF>=2 && $2 ~ re {printf "| %s | `%s` |\n", $1, $2}'
  printf '\n'
}

gen() {
cat << 'HEADER'
# Syscall reference (generated)

GENERATED from `scripts/syscall.tbl` -- do not edit by hand; run
`make syscalls-doc` after editing the table (the same table
`scripts/sysgen.sh` reads to generate the kernel/user headers).
Grouping lives in `scripts/gen-syscalls-doc.sh`. Semantics notes
and per-syscall war stories are in [FIXES.md](FIXES.md); the ABI
is arch-neutral by construction (numbers shared by kernel and
userland from this one table).

HEADER
emit "$process" "## Process / threads / identity" "The clone(2) flag set (CLONE_VM shares the mm, CLONE_FILES the fd table, CLONE_FS the cwd; CLONE_VM|CLONE_VFORK is true vfork: the shared mm plus the parent suspended until the child execs or exits); identity stubs are fixed-value (single-user)."
emit "$mem" "## Memory" "The mmap family: VMAs, shmem-backed MAP_SHARED, mprotect's ownership rules (shmem detach, file writeback), madvise DONTNEED/WILLNEED, and futex."
emit "$signal" "## Signals" "sigaction/rt_sigprocmask based delivery; sigreturn through the sigret trampoline; rt_sigsuspend/sigtimedwait blocking."
emit "$fd" "## File descriptors / IO" "openat-era interface; iov batches; sendfile; fcntl locks; ioctl."
emit "$fs" "## Filesystem" "dir ops (the *at family), statx, ext4 via lwext4 behind VFS, mount/umount2 multi-disk, sync family."
emit "$sock" "## Sockets" "The localhost TCP/UDP stack over virtio/net-less loopback; socketpair for local IPC."
emit "$time" "## Time" "clock_gettime based; itimers per process (ITIMER_REAL/VIRTUAL/PROF); nanosleep family."
emit "$dev" "## Devices / misc" "dev ioctls, pipes, ppoll."
cat << 'FOOTER'
## Uncategorized

FOOTER
grep -v '^\s*#' "$tbl" | awk -v re="^($process|$mem|$signal|$fd|$fs|$sock|$time|$dev)$" 'NF>=2 && $2 !~ re {printf "| %s | `%s` |\n", $1, $2}'
cat << 'FOOTER2'

Anything listed here needs a category in `scripts/gen-syscalls-doc.sh`.
FOOTER2
}

if [ "${1:-}" = "--check" ]; then
  tmp="$(mktemp)"
  gen > "$tmp"
  if cmp -s "$out" "$tmp"; then
    echo "doccheck: docs/syscalls.md fresh"
  else
    echo "doccheck: FAIL: docs/syscalls.md is stale (run: make syscalls-doc)" >&2
    rm -f "$tmp"
    exit 1
  fi
  rm -f "$tmp"
  exit 0
fi
gen > "$out"
echo "wrote $out"
