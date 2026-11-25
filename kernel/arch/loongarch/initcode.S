# The first user program (b10-6): exercises the GENERIC syscall
# layer end to end -- dev/dup/write (the shared console through the
# file layer), clone/wait4/exit (the shared process layer), and
# execve, which must FAIL cleanly (no root fs without a disk on
# this board yet) and prove the error path returns to user mode.
#
# Flat blob at user VA 0 (vectors.S .incbins it; userinit copies it
# into the code page). Linux 64-bit syscall numbers, the same table
# the riscv kernel carries: dev=2 dup=23 write=64 exit=93
# getpid=172 clone=220 execve=221 wait4=260; args $a0-$a5, retval
# $a0. gas quirks: li.d takes literals only; data stays at the
# end, lengths ride in .dwords loaded at runtime.

.globl _start
_start:
        li.d    $sp, 0x2000            # stack top (initcode page 0,
                                        # stack pages 0x1000-0x2000)

        li.d    $a0, 2                 # dev(O_RDWR, CONSOLE, 0) -> fd 0
        li.d    $a1, 1
        li.d    $a2, 0
        li.d    $a7, 2                 # __NR_dev
        syscall 0

        li.d    $a0, 0                 # dup(0) -> fd 1 (stdout)
        li.d    $a7, 23                # __NR_dup
        syscall 0
        li.d    $a0, 0                 # dup(0) -> fd 2 (stderr)
        li.d    $a7, 23
        syscall 0

        li.d    $a0, 1                 # write(1, msg1, len1)
        la.local $a1, msg1
        la.local $a2, len1
        ld.d    $a2, $a2, 0
        li.d    $a7, 64                # __NR_write
        syscall 0

        li.d    $a7, 172               # getpid() -- plain retval check
        syscall 0

        li.d    $a7, 220               # fork() (clone with no flags)
        syscall 0
        beq     $a0, $zero, child      # $a0 == 0: we are the child

        li.d    $a0, 1                 # parent: write(1, msg2, len2)
        la.local $a1, msg2
        la.local $a2, len2
        ld.d    $a2, $a2, 0
        li.d    $a7, 64
        syscall 0

        li.d    $a0, -1                # wait4(-1, &status, 0, 0)
        la.local $a1, status
        li.d    $a2, 0
        li.d    $a3, 0
        li.d    $a7, 260               # __NR_wait4
        syscall 0

        li.d    $a0, 1                 # write(1, msg3, len3)
        la.local $a1, msg3
        la.local $a2, len3
        ld.d    $a2, $a2, 0
        li.d    $a7, 64
        syscall 0

        li.d    $a0, 99                 # exit(99): the reaper's
        li.d    $a7, 93                 # status lands in $status
        syscall 0
1:      b       1b

child:  la.local $a0, initname         # execve("init", 0, 0): no
        li.d    $a1, 0                 # root fs on this board yet,
        li.d    $a2, 0                 # must fail and return
        li.d    $a7, 221               # __NR_execve
        syscall 0

        li.d    $a0, 1                 # write(1, msg4, len4): the
        la.local $a1, msg4             # error path came back to
        la.local $a2, len4             # user mode
        ld.d    $a2, $a2, 0
        li.d    $a7, 64
        syscall 0

        li.d    $a0, 42                 # exit(42)
        li.d    $a7, 93
        syscall 0
2:      b       2b

msg1:   .ascii  "initcode: generic tree alive on loongarch\n"
msg1e:
msg2:   .ascii  "initcode: parent waiting\n"
msg2e:
msg3:   .ascii  "initcode: child reaped, parent exiting\n"
msg3e:
msg4:   .ascii  "initcode: execve failed as expected (no fs)\n"
msg4e:
initname:
        .asciz  "init"
status: .space  8
len1:   .dword  msg1e - msg1
len2:   .dword  msg2e - msg2
len3:   .dword  msg3e - msg3
len4:   .dword  msg4e - msg4
