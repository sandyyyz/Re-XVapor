# first user program (b10-3): linked at user VA 0, flat binary.
# Linux loongarch syscall ABI: nr in $a7, args $a0-$a5, retval $a0.

.globl _start
_start:
        li.d    $sp, 0x2000            # stack top (stack page VA 0x1000-0x2000)
        li.d    $a0, 1                 # write(1, msg, len)
        la.local $a1, msg
        la.local $a2, len
        ld.d    $a2, $a2, 0
        li.d    $a7, 64                # __NR_write
        syscall 0

        li.d    $a0, 42                # exit(42)
        li.d    $a7, 93                # __NR_exit
        syscall 0
1:      b       1b

msg:    .ascii  "hello, user mode\n"
msgend:
/* gas quirk: li.d takes literal constants only (no symbol
 * expressions), and a forward branch over data dies on a reloc
 * overflow -- so the length rides in data, loaded at runtime */
len:    .dword  msgend - msg
