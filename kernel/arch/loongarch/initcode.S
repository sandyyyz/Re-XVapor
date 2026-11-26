/* The first user program blob (build/user/initcode, built by the
 * user tree for loongarch since b11): the real init (user/init/
 * init.c + the user lib) linked -Ttext 0. Replaces the b10-6b..b10-8
 * bring-up harnesses (generic-syscall probe, then the disk
 * open/read ELF-magic probe) -- init's first exec is now the disk
 * data-path test. The kernel drops the CPU at user VA 0;
 * proc.c consumes the initcode/initcode_len pair exactly like
 * riscv (arch/riscv/initcode.S). */
.section .rodata.initcode
.globl initcode
initcode:
    .incbin "../build/user/initcode"
.globl initcode_len
initcode_len:
    .quad . - initcode
