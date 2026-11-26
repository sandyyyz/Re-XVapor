# The first user program (b10-6b): exercises the GENERIC syscall
# layer end to end -- dev/dup/write (the shared console through the
# file layer), clone/wait4/exit (the shared process layer).
# The child (b10-7) proves the block-device data path: open/read
# the /init ELF header through the ext4 cache + virtio (IRQ-driven
# completion) and check the magic. With no disk attached, open
# fails cleanly instead (the probe gates the driver, ext4 mount
# fails, ENOENT).
#
# Flat blob at user VA 0 (vectors.S .incbins it; userinit copies it
# into the code page). Linux 64-bit syscall numbers, the same table
# the riscv kernel carries: dev=2 dup=23 write=64 exit=93
# getpid=172 clone=220 open=15 read=63 wait4=260; args $a0-$a5,
# retval $a0. Registers are NOT cleared by syscalls: zero every
# argument register you mean to be 0 (a leftover a1 rode into
# do_clone's stack argument once and rewrote the child's user sp
# with msg1's address). gas quirks: li.d takes literals only; data stays at
# the end, lengths ride in .dwords loaded at runtime.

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

        or      $a0, $zero, $zero      # flags = 0 (plain fork)
        or      $a1, $zero, $zero      # stack = 0 (child inherits sp)
        li.d    $a7, 220               # __NR_clone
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

# read /init's first bytes through the whole generic stack (ext4
# cache -> virtio driver -> extioi IRQ completion) and verify the
# ELF magic made it back
child:  # prove the disk data path: read /init's ELF header through
        # the whole generic stack (ext4 cache -> block driver -> IRQ
        # completion) and verify the magic. Without a root fs (probe
        # gated, PCI transport not wired yet) open fails cleanly.
        la.local $s0, rbuf            # scratch buffer in .data

        la.local $a0, initname        # open("/init", O_RDONLY)
        or      $a1, $zero, $zero
        or      $a2, $zero, $zero
        li.d    $a7, 15                # __NR_open
        syscall 0
        or      $s1, $a0, $zero        # fd (or -errno)
        blt     $a0, $zero, nofs      # no root fs: clean failure

        or      $a0, $s1, $zero        # read(fd, buf, 16)
        or      $a1, $s0, $zero
        li.d    $a2, 16
        li.d    $a7, 63                # __NR_read
        syscall 0
        blt     $a0, $zero, nofs

        ld.w    $s2, $s0, 0            # first 4 bytes: ELF magic
        li.d    $s3, 0x464c457f
        bne     $s2, $s3, badmagic

        li.d    $a0, 1                 # write(1, msgok, lenok)
        la.local $a1, msgok
        la.local $a2, lenok
        ld.d    $a2, $a2, 0
        li.d    $a7, 64
        syscall 0
        b       out

badmagic:
        li.d    $a0, 1                 # write(1, msgbad, lenbad)
        la.local $a1, msgbad
        la.local $a2, lenbad
        ld.d    $a2, $a2, 0
        li.d    $a7, 64
        syscall 0
        b       out

nofs:   li.d    $a0, 1                 # write(1, msg4, len4)
        la.local $a1, msg4
        la.local $a2, len4
        ld.d    $a2, $a2, 0
        li.d    $a7, 64
        syscall 0

out:    li.d    $a0, 42                 # exit(42)
        li.d    $a7, 93
        syscall 0
2:      b       2b

msg1:   .ascii  "initcode: generic tree alive on loongarch\n"
msg1e:
msg2:   .ascii  "initcode: parent waiting\n"
msg2e:
msg3:   .ascii  "initcode: child reaped, parent exiting\n"
msg3e:
msg4:   .ascii  "initcode: open /init failed (no root fs)\n"
msg4e:
msgok:  .ascii  "initcode: read /init via ext4+virtio: ELF magic OK\n"
msgoke:
msgbad: .ascii  "initcode: /init read returned wrong magic\n"
msgbade:
initname:
        .asciz  "/init"
rbuf:   .space  32
status: .space  8
        .balign 8
len1:   .dword  msg1e - msg1
len2:   .dword  msg2e - msg2
len3:   .dword  msg3e - msg3
len4:   .dword  msg4e - msg4
lenok:  .dword  msgoke - msgok
lenbad: .dword  msgbade - msgbad
