/* b10-1 loongarch bring-up target: prove the boot path end to end --
 * ELF load, DMW window, first C code, UART. The real kernel entry
 * (start.c: console, clock, vm, proc ...) attaches in b10-2..b10-4
 * as the generic layer becomes arch-neutral.
 */
#include "types.h"
#include "loongarch.h"

void uart_init(void);
void uart_puts(const char *);

void
bringup(void)
{
  uart_init();
  uart_puts("\nreXvapor loongarch64 bring-up (b10-1)\n");
  uart_puts("hart: ");
  {
    /* cpuid is a plain CSR on loongarch -- no SBI round trip */
    uint64 id;
    __asm__ volatile("csrrd %0, 0x20" : "=r"(id));
    if(id < 10)
      uartputc_sync('0' + id);
    else {
      char buf[3];
      int i = 0;
      while(id) { buf[i++] = '0' + id % 10; id /= 10; }
      while(i) uartputc_sync(buf[--i]);
    }
  }
  uart_puts("\nDMW1 window + CRMD mapped-nopg verified\n");

  for(;;)
    __asm__ volatile("idle 0");
}
