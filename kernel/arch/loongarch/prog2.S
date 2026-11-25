# second user program (b10-4): exec target. Linked at user VA 0,
# flat binary, embedded next to initcode in the kernel image.

.globl _start
_start:
        li.d    $sp, 0x2000
        li.d    $a0, 1                 # write(1, msg, len)
        la.local $a1, msg
        la.local $a2, len
        ld.d    $a2, $a2, 0
        li.d    $a7, 64                # __NR_write
        syscall 0

        li.d    $a0, 7                 # exit(7)
        li.d    $a7, 93                # __NR_exit
        syscall 0
1:      b       1b

msg:    .ascii  "prog2: hello from exec\n"
msgend:
len:    .dword  msgend - msg
