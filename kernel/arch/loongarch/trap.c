/* LoongArch trap dispatch + constant timer (b10-2).
 *
 * All exceptions/interrupts except TLB refill enter eentry_vec (trap.S)
 * and land here with a full trapframe. TLB refill has its own vector
 * (tlbrefill_vec) until b10-4 grows the real software refill.
 */
#include "types.h"
#include "loongarch.h"
#include "memlayout.h"

void uart_puts(const char *);
void uartputc_sync(int);

volatile uint64 ticks;

struct trapframe {
  uint64 gpr[32];
  uint64 era;
  uint64 prmd;
  uint64 estat;
};

/* the `cpuccfg rd, rj` instruction reads cpucfg[rj]: runtime-indexed,
 * unlike csrrd whose CSR number is an instruction immediate */
static inline uint64
read_cpucfg(int idx)
{
  uint64 v;
  __asm__ volatile("cpucfg %0, %1" : "=r"(v) : "r"((uint64)idx));
  return v;
}

static void
print_hex(const char *name, uint64 v)
{
  uart_puts(name);
  uart_puts(" = 0x");
  for(int nib = 60; nib >= 0; nib -= 4) {
    int d = (v >> nib) & 0xf;
    uartputc_sync(d < 10 ? '0' + d : 'a' + d - 10);
  }
  uart_puts("\n");
}

/* INT11 = constant timer (a local CPU interrupt -- no extioi routing) */
static void
clockintr(struct trapframe *tf)
{
  csr_write(LOONGARCH_CSR_TICLR, 1); /* clear the pending timer bit */
  ticks++;
  (void)tf;
}

void
loongarch_trap(struct trapframe *tf)
{
  uint64 estat = tf->estat;

  /* interrupts: ESTAT.IS[12:0], enabled ones come through CRMD.IE+ECFG */
  if(estat & (ESTAT_IS_TIMER)) {
    clockintr(tf);
    return;
  }
  if(estat & (ESTAT_IS_IPI)) {
    /* no SMP yet (b10-3+): spurious IPIs are not expected either */
    uart_puts("unexpected IPI\n");
    return;
  }

  /* exceptions: ESTAT.Ecode [21:16] */
  uint64 ecode = (estat >> 16) & 0x3f;
  switch(ecode) {
  case 11: /* SYSCALL -- the real dispatch joins in b10-3 */
    uart_puts("syscall trap before first user process?\n");
    tf->era += 4; /* skip the ecall either way */
    return;
  default:
    uart_puts("\nunexpected exception, halting\n");
    print_hex("era  ", tf->era);
    print_hex("estat", estat);
    print_hex("badv ", csr_read(LOONGARCH_CSR_BADV));
    for(;;)
      __asm__ volatile("idle 0");
  }
}

void
tlbrefill_panic(uint64 badv)
{
  uart_puts("\nunexpected TLB refill, halting (b10-4 owns real refills)\n");
  print_hex("badv ", badv);
  for(;;)
    __asm__ volatile("idle 0");
}

/* EENTRY/TLBRENTRY vectors, timer at TICKS_PER_SECOND, then the mode
 * switch: DA=0 PG=1 with DMW1 (QEMU 8.2: DMW translates only with
 * PG=1 -- see entry.S). Everything the kernel touches lives in the
 * DMW1 window, so no refills are expected until user pages exist. */
#define TICKS_PER_SECOND 10

extern char eentry_vec[], tlbrefill_vec[];

void
trap_init(void)
{
  csr_write(LOONGARCH_CSR_EENTRY, (uint64)eentry_vec);
  csr_write(LOONGARCH_CSR_TLBRENTRY, (uint64)tlbrefill_vec);

  /* timer: CPUCFG[4] = constant-counter frequency (QEMU: 100 MHz) */
  uint64 freq = read_cpucfg(4);
  uint64 init = freq / TICKS_PER_SECOND; /* periodic reload */
  csr_write(LOONGARCH_CSR_TCFG, (init << 2) | TCFG_PERIOD | TCFG_EN);
  csr_write(LOONGARCH_CSR_ECFG, ECFG_LIE_TIMER);

  /* DA=0, PG=1, PLV=0, IE=1, DATF/DATM=coherent: page-table mode with
   * the DMW window translating every kernel access */
  csr_write(LOONGARCH_CSR_CRMD, 0xb4);
}

/* bring-up heartbeat: called from the idle loop */
void
heartbeat(void)
{
  static uint64 last;
  for(;;) {
    if(ticks - last >= TICKS_PER_SECOND) {
      last = ticks;
      print_hex("uptime ticks", ticks);
    }
    __asm__ volatile("idle 0"); /* wake on the next timer interrupt */
  }
}
