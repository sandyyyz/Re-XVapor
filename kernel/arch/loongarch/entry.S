# LoongArch kernel entry (b10-1: single-hart bring-up skeleton).
#
# QEMU 8.2 -kernel boot (Linux-style, same ELF layout: entry vaddr
# 0x9000_0000_0100_0000, paddr 0x0100_0000) enters the ELF entry with
# CRMD = DA=1, PG=0: DIRECT address mode, vaddr -> paddr by masking
# to the physical-address width -- the 0x9000 window tag simply
# truncates away, so the whole kernel runs identity-physical. The
# kernel stays in this mode through bring-up (verified empirically:
# the boot banner and CSR dump print from the real kernel).
#
# DMW1 is preloaded here for the switch that comes with the trap/page
# machinery (b10-2/b10-4): CRMD goes to DA=0, PG=1 and the kernel
# window translates through it. IMPORTANT (QEMU 8.2 semantics, from
# target/loongarch/{cpu.h,tlb_helper.c}): DMW windows are consulted
# ONLY when PG=1 -- with PG=0, cpu_mmu_index() returns MMU_IDX_DA(4),
# plv computes to 0 and NO DMW window ever matches (an access then
# falls through to the vaddr[63:48] sanity check and raises ADEM).
# DA=0/PG=0 is NOT a usable "DMW-only" mode on this emulator.
.section .text
.global _entry
_entry:
    # PLV0 only: user mode (PLV3) must not reach the kernel window --
    # b10-3 user isolation relies on it (a PLV3 access to 0x9000... is
    # ADEM via the vaddr[63:48] check, QEMU get_physical_address)
    li.d    $t0, 0x9000000000000011     # DMW1: window | cached | PLV0
    csrwr   $t0, 0x181                  # LOONGARCH_CSR_DMWIN1

    # per-hart boot stack: the generic scheduler + kernel traps run
    # on it (SMP lands later); 4 pages for kernel-path depth
    la.local $sp, stack0
    li.d    $t0, 4096 * 4      # addi.d imm is si12: 4096 overflows
    add.d   $sp, $sp, $t0

    bl      main               # generic init (init/main.c): the
                               # port's bringup() retired in b10-6

spin:
    idle   0
    b      spin

.global stack0
.section .bss
.align 12
stack0:
    .space 4096 * 4
