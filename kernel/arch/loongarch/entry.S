# LoongArch kernel entry (b10-1: single-hart bring-up skeleton).
#
# QEMU's -kernel boot blob enters the ELF entry with the CPU already
# usable for the windowed link address (Linux-style boot, same ELF
# layout: entry vaddr 0x9000_0000_0100_0000, paddr 0x0100_0000). We
# still (re)program the DMW window and CRMD ourselves -- idempotent,
# and independent of whatever the loader chose:
#   DMW1 = 0x9000 window, coherent cached, PLV0|PLV3
#   CRMD = DA=0 PG=0 PLV=0 IE=0 DATF/DATM=coherent
#         (mapped-without-paging: only the DMW windows translate)
.section .text
.global _entry
_entry:
    li.d    $t0, 0x9000000000000019     # DMW1: window | cached | PLV0|PLV3
    csrwr   $t0, 0x181                  # LOONGARCH_CSR_DMWIN1
    li.d    $t0, 0xa0                   # CRMD: DA=0 PG=0, DATF/DATM=01b
    csrwr   $t0, 0x0                    # LOONGARCH_CSR_CRMD

    # per-hart stack; bring-up runs one hart (SMP lands in b10-2+)
    la.local $sp, stack0
    li.d    $t0, 4096
    addi.d  $t1, $zero, 4096
    add.d   $sp, $sp, $t0

    bl      bringup

spin:
    idle   0
    b      spin

.global stack0
.section .bss
.align 12
stack0:
    .space 4096 * 2
