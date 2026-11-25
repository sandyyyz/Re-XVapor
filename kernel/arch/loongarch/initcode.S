# first user program (b10-4): init forks, the child execs prog2, the
# parent waits and exits. Linux loongarch syscall ABI (nr in $a7).
# gas quirks: li.d takes literals only; a forward branch over .ascii
# dies on a reloc overflow -- data stays at the end, lengths ride in
# .dwords loaded at runtime.

.globl _start
_start:
        li.d    $sp, 0x2000            # stack top (stack page VA 0x1000-0x2000)

        li.d    $a0, 1                 # write(1, msg1, len1)
        la.local $a1, msg1
        la.local $a2, len1
        ld.d    $a2, $a2, 0
        li.d    $a7, 64                # __NR_write
        syscall 0

        li.d    $a7, 220               # fork()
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

        li.d    $a0, 0                 # exit(0)
        li.d    $a7, 93                 # __NR_exit
        syscall 0
1:      b       1b

child:  la.local $a0, prog2name       # execve("prog2", 0, 0)
        li.d    $a1, 0
        li.d    $a2, 0
        li.d    $a7, 221               # __NR_execve
        syscall 0
        li.d    $a0, 99                 # exec failed
        li.d    $a7, 93
        syscall 0
2:      b       2b

msg1:   .ascii  "init: fork + exec + wait demo\n"
msg1e:
msg2:   .ascii  "init: waiting for child\n"
msg2e:
msg3:   .ascii  "init: child reaped, exiting\n"
msg3e:
prog2name:
        .asciz  "prog2"
status: .space  8
len1:   .dword  msg1e - msg1
len2:   .dword  msg2e - msg2
len3:   .dword  msg3e - msg3
