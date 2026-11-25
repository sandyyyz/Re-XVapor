/* b10-1 loongarch bring-up target: prove the boot path end to end --
 * ELF load, DMW window, first C code, UART. The real kernel entry
 * (start.c: console, clock, vm, proc ...) attaches in b10-2..b10-4
 * as the generic layer becomes arch-neutral.
 */
#include "types.h"
#include "loongarch.h"

void uart_init(void);
void uart_puts(const char *);
void uartputc_sync(int);
void trap_init(void);
void heartbeat(void);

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
  {
    /* CSR numbers are instruction immediates: one static call per reg */
    uint64 v;
#define DUMP_CSR(name, csr) \
    uart_puts(name); uart_puts(" = 0x"); v = csr_read(csr); \
    for(int nib = 60; nib >= 0; nib -= 4) { \
      int d = (v >> nib) & 0xf; \
      uartputc_sync(d < 10 ? '0' + d : 'a' + d - 10); \
    } uart_puts("\n")
    DUMP_CSR("CRMD",  0x0);
    DUMP_CSR("PRMD",  0x1);
    DUMP_CSR("ECFG",  0x4);
    DUMP_CSR("EENTRY",0xc);
    DUMP_CSR("DMW0",  0x180);
    DUMP_CSR("DMW1",  0x181);
    DUMP_CSR("DMW2",  0x182);
    DUMP_CSR("DMW3",  0x183);
    DUMP_CSR("ASID",  0x18);
    DUMP_CSR("PGDL",  0x19);
    DUMP_CSR("PGDH",  0x1a);
    DUMP_CSR("PGD",   0x1b);
#undef DUMP_CSR
  }
  uart_puts("switching to PG=1 + DMW1 (b10-2): timer + traps live\n");

  trap_init();

  /* exception-path self test: a kernel-mode ecall must round-trip
   * through eentry_vec, dispatch on Ecode 11 and advance ERA past the
   * ecall (trap.c prints one line) */
  __asm__ volatile("syscall 0");

  heartbeat(); /* never returns: idles, heartbeats on timer ticks */
}
