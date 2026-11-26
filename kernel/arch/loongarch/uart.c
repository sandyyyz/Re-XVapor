/* LS7A1000 UART0: ns16550a at physical 0x1fe001e0, register stride 1,
 * reached through the kernel's DMW1 window. Output is polled
 * (b10-1); RX interrupts feed the shared console layer (b10-7,
 * extioi IRQ_UART).
 */
#include "types.h"
#include "arch/loongarch.h"
#include "memlayout.h"
#include "defs.h"

#define UART_BASE KERNEL_VA(0x1fe001e0ULL)

#define RBR 0x0 /* receive buffer */
#define THR 0x0 /* transmit holding */
#define DLL 0x0 /* divisor low (DLAB=1) */
#define IER 0x1 /* interrupt enable */
#define DLM 0x1 /* divisor high (DLAB=1) */
#define FCR 0x2 /* FIFO control */
#define LCR 0x3 /* line control */
#define MCR 0x4 /* modem control */
#define LSR 0x5 /* line status */

#define LCR_8N1      0x03
#define LCR_DLAB     0x80
#define FCR_FIFO_EN  0x01
#define FCR_FIFO_CLR 0x06
#define LSR_THRE     0x20 /* transmit holding register empty */

static volatile uint8 *
reg(int r)
{
  return (volatile uint8 *)(UART_BASE + r);
}

/* the shared console layer's entry name (defs.h); was uart_init */
void
uartinit(void)
{
  /* 115200 8N1, FIFOs on; the QEMU 16550 works with any sane divisor */
  *reg(IER) = 0x00;
  *reg(LCR) = LCR_DLAB;
  *reg(DLL) = 1;
  *reg(DLM) = 0;
  *reg(LCR) = LCR_8N1;
  *reg(FCR) = FCR_FIFO_EN | FCR_FIFO_CLR;
  /* RX interrupts: the line rides pch_pic 2 -> extioi 2 (IRQ_UART),
   * enabled by plicinit and dispatched from loongarch_trap */
  *reg(IER) = 0x01;
}

void
uartputc_sync(int c)
{
  while ((*reg(LSR) & LSR_THRE) == 0)
    ;
  *reg(THR) = (uint8)c;
}

void
uart_puts(const char *s)
{
  for(; *s; s++) {
    if(*s == '\n')
      uartputc_sync('\r');
    uartputc_sync(*s);
  }
}

/* the console-layer entry points the shared lib/console.c expects
 * (link-time arch surface, like riscv's uart.c). No output IRQ yet
 * (the extioi interrupt controller comes with the block-device
 * batch), so uartputc is just the polled synchronous put --
 * cons.lock already serializes consolewrite. */
void
uartputc(int c)
{
  uartputc_sync(c);
}

/* read one input character from the UART; -1 if none is waiting */
int
uartgetc(void)
{
  if(*reg(LSR) & 0x01)
    return *reg(RBR);
  return -1;
}

/* RX interrupt: drain the FIFO into the shared console layer. The
 * line is extioi IRQ_UART (pch_pic 2), acked by the extioi
 * COREISR write in loongarch_trap after this returns. */
void
uartintr(void)
{
  int c;
  while((c = uartgetc()) != -1)
    consoleintr(c);
}
