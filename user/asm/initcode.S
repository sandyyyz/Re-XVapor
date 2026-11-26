/* entry trampoline: the blob is linked -Ttext 0, the kernel drops
 * the CPU at VA 0, this jumps to the C entry (_main in ulib.c wraps
 * main) */
.globl start,_main
start:
#ifdef ARCH_LOONGARCH
      b _main
#else
      j _main
#endif
