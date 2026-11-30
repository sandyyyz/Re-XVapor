# Syscall reference (generated)

GENERATED from `scripts/syscall.tbl` -- do not edit by hand; run
`make syscalls-doc` after editing the table (the same table
`scripts/sysgen.sh` reads to generate the kernel/user headers).
Grouping lives in `scripts/gen-syscalls-doc.sh`. Semantics notes
and per-syscall war stories are in [FIXES.md](FIXES.md); the ABI
is arch-neutral by construction (numbers shared by kernel and
userland from this one table).

## Process / threads / identity
The clone(2) flag set (CLONE_VM shares the mm, CLONE_FILES the fd table, CLONE_FS the cwd; CLONE_VM|CLONE_VFORK is true vfork: the shared mm plus the parent suspended until the child execs or exits); identity stubs are fixed-value (single-user).
| 1 | `fork` |
| 3 | `wait` |
| 160 | `uname` |
| 124 | `sched_yield` |
| 221 | `execve` |
| 220 | `clone` |
| 172 | `getpid` |
| 173 | `getppid` |
| 260 | `wait4` |
| 96 | `set_tid_address` |
| 99 | `set_robust_list` |
| 261 | `prlimit64` |
| 174 | `getuid` |
| 176 | `getgid` |
| 144 | `setgid` |
| 146 | `setuid` |
| 175 | `geteuid` |
| 94 | `exit_group` |
| 93 | `exit` |
| 178 | `gettid` |
| 154 | `setpgid` |
| 155 | `getpgid` |
| 129 | `kill` |
| 116 | `sys_log` |
| 179 | `sysinfo` |
| 131 | `tgkill` |
| 130 | `tkill` |
| 142 | `reboot` |

## Memory
The mmap family: VMAs, shmem-backed MAP_SHARED, mprotect's ownership rules (shmem detach, file writeback), madvise DONTNEED/WILLNEED, and futex.
| 12 | `sbrk` |
| 222 | `mmap` |
| 215 | `munmap` |
| 214 | `brk` |
| 98 | `futex` |
| 226 | `mprotect` |
| 233 | `madvise` |

## Signals
sigaction/rt_sigprocmask based delivery; sigreturn through the sigret trampoline; rt_sigsuspend/sigtimedwait blocking.
| 133 | `rt_sigsuspend` |
| 134 | `sigaction` |
| 135 | `rt_sigprocmask` |
| 139 | `sigreturn` |
| 137 | `sigtimedwait` |

## File descriptors / IO
openat-era interface; iov batches; sendfile; fcntl locks; ioctl.
| 15 | `open` |
| 56 | `openat` |
| 278 | `getrandom` |
| 29 | `ioctl` |
| 25 | `fcntl` |
| 57 | `close` |
| 63 | `read` |
| 64 | `write` |
| 66 | `writev` |
| 23 | `dup` |
| 24 | `dup3` |
| 48 | `faccessat` |
| 71 | `sendfile` |
| 65 | `readv` |
| 62 | `lseek` |

## Filesystem
dir ops (the *at family), statx, ext4 via lwext4 behind VFS, mount/umount2 multi-disk, sync family.
| 17 | `getcwd` |
| 18 | `unlink` |
| 19 | `link` |
| 78 | `readlinkat` |
| 291 | `statx` |
| 79 | `fstatat` |
| 33 | `mknodat` |
| 34 | `mkdirat` |
| 11 | `mknod` |
| 8 | `mkdir` |
| 61 | `getdents64` |
| 49 | `chdir` |
| 80 | `fstat` |
| 40 | `mount` |
| 39 | `umount2` |
| 37 | `linkat` |
| 35 | `unlinkat` |
| 88 | `utimensat` |
| 43 | `statfs` |
| 276 | `renameat2` |
| 81 | `sync` |
| 267 | `syncfs` |

## Sockets
The localhost TCP/UDP stack over virtio/net-less loopback; socketpair for local IPC.
| 199 | `socketpair` |
| 198 | `socket` |
| 200 | `bind` |
| 201 | `listen` |
| 202 | `accept` |
| 203 | `connect` |
| 204 | `getsockname` |
| 205 | `getpeername` |
| 206 | `sendto` |
| 207 | `recvfrom` |
| 208 | `setsockopt` |
| 209 | `getsockopt` |
| 210 | `shutdown` |
| 242 | `accept4` |

## Time
clock_gettime based; itimers per process (ITIMER_REAL/VIRTUAL/PROF); nanosleep family.
| 13 | `sleep` |
| 14 | `uptime` |
| 153 | `times` |
| 169 | `gettimeofday` |
| 101 | `nanosleep` |
| 102 | `getitimer` |
| 103 | `setitimer` |
| 113 | `clock_gettime` |
| 115 | `clock_nanosleep` |

## Devices / misc
dev ioctls, pipes, ppoll.
| 2 | `dev` |
| 73 | `ppoll` |
| 59 | `pipe` |

## Uncategorized

| 20 | `epoll_create1` |
| 21 | `epoll_ctl` |
| 22 | `epoll_pwait` |
| 227 | `msync` |

Anything listed here needs a category in `scripts/gen-syscalls-doc.sh`.
