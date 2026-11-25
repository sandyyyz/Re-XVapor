/* The first user program blob (build/user/initcode, built by the
 * user tree) as link symbols, replacing the 100KB+ generated C
 * array in include/initcode.h (b10-6): proc.c consumes the same
 * initcode/initcode_len pair on both arches; loongarch embeds its
 * own blob the same way in arch/loongarch/vectors.S. */
.section .rodata.initcode
.globl initcode
initcode:
    .incbin "../build/user/initcode"
.globl initcode_len
initcode_len:
    .quad . - initcode
