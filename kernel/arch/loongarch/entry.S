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

    # per-hart boot stack (indexed by the CSR CPUID below); 4 pages
    # each for kernel-path depth, NCPU harts in all
    la.local $sp, stack0
    csrrd      $t1, 0x20         # LOONGARCH_CSR_CPUID
    addi.d   $t2, $zero, 1
    add.d    $t1, $t1, $t2
    slli.d   $t2, $t1, 14      # * 16KB (4 pages per hart)
    add.d    $sp, $sp, $t2

    # QEMU direct-kernel boot releases EVERY cpu from the ELF entry
    # at once: cpu0 runs the generic bring-up, the others park on
    # smp_go (.data, set by the primary after started=1) and then
    # take main()'s secondary path (boot_hart != -1). No SBI-HSM
    # style hart start exists on this port. $t1 holds cpuid+1 here.
    addi.d   $t0, $zero, 1     # primary iff cpuid == 0 (id+1 == 1)
    bne      $t0, $t1, secondary

    bl      main               # generic init (init/main.c): the
                               # port's bringup() retired in b10-6

spin:
    idle   0
    b      spin

secondary:
    la.local $t0, smp_go
2:  ld.w     $t2, $t0, 0
    beqz     $t2, 2b           # wait for the primary's release
    bl       main              # boot_hart != -1: secondary path

    b       spin

.global stack0
.section .bss
.align 12
stack0:
    .space 4096 * 4 * 8        # NCPU harts (param.h)
