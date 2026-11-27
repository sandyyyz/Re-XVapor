//
// formatted console output -- printf, panic.
//

#include <stdarg.h>

#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "file.h"
#include "arch.h"
#include "defs.h"
#include "proc.h"

volatile int panicked = 0;
int printf_init = 0; // 0: not initialized, 1: initialized

// lock to avoid interleaving concurrent printf's.
static struct {
  struct spinlock lock;
  int locking;
} pr;

static char digits[] = "0123456789abcdef";

static void
printint(int64 xx, int base, int sign)
{
  char buf[32];
  int i;
  uint64 x;

  if(sign && (sign = xx < 0))
    x = -xx;
  else
    x = xx;

  i = 0;
  do {
    buf[i++] = digits[x % base];
  } while((x /= base) != 0);

  if(sign)
    buf[i++] = '-';

  while(--i >= 0)
    consputc(buf[i]);
}

static void
printptr(uint64 x)
{
  int i;
  consputc('0');
  consputc('x');
  for (i = 0; i < (sizeof(uint64) * 2); i++, x <<= 4)
    consputc(digits[x >> (sizeof(uint64) * 8 - 4)]);
}

// Print to the console. Understands %d/%i/%u/%x with optional `l`/`ll`
// length modifiers (%ld, %lu, %lld, %llu, %lx, %llx), plus %zu, %p, %s, %%.
static void
vprintf(const char *fmt, va_list ap)
{
  int i, c, lmod;
  char *s;

  if (fmt == 0)
    panic("null fmt");

  for(i = 0; (c = fmt[i] & 0xff) != 0; i++){
    if(c != '%'){
      consputc(c);
      continue;
    }
    c = fmt[++i] & 0xff;
    if(c == 0)
      break;
    lmod = 0;
    while(c == 'l'){
      lmod++;
      c = fmt[++i] & 0xff;
    }
    if(c == 0)
      break;
    switch(c){
    case 'd':
    case 'i': {
      int64 v;
      if(lmod >= 2)
        v = va_arg(ap, long long);
      else if(lmod == 1)
        v = va_arg(ap, long);
      else
        v = va_arg(ap, int);
      printint(v, 10, 1);
      break;
    }
    case 'u': {
      uint64 v;
      if(lmod >= 2)
        v = va_arg(ap, unsigned long long);
      else if(lmod == 1)
        v = va_arg(ap, unsigned long);
      else
        v = va_arg(ap, unsigned int);
      printint(v, 10, 0);
      break;
    }
    case 'x': {
      uint64 v;
      if(lmod >= 2)
        v = va_arg(ap, unsigned long long);
      else if(lmod == 1)
        v = va_arg(ap, unsigned long);
      else
        v = va_arg(ap, unsigned int);
      printint(v, 16, 0);
      break;
    }
    case 'z': {
      uint64 v;
      if(lmod >= 2)
        v = va_arg(ap, unsigned long long);
      else if(lmod == 1)
        v = va_arg(ap, unsigned long);
      else
        v = va_arg(ap, size_t);
      printint(v, 10, 0);
      if((fmt[i+1] & 0xff) == 'u')
        i++;
      break;
    }
    case 'p':
      printptr(va_arg(ap, uint64));
      break;
    case 's':
      if((s = va_arg(ap, char*)) == 0)
        s = "(null)";
      for(; *s; s++)
        consputc(*s);
      break;
    case '%':
      consputc('%');
      break;
    default:
      // Print unknown % sequence to draw attention.
      consputc('%');
      consputc(c);
      break;
    }
  }
}

void
printf(const char *fmt, ...)
{
  va_list ap;
  int locking;

  locking = pr.locking;
  if(locking)
    acquire(&pr.lock);

  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);

  if(locking)
    release(&pr.lock);
}

void
panic(const char *fmt, ...)
{
  va_list ap;

  pr.locking = 0;
  printf("panic: ");
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
  printf("\n");
  panicked = 1; // freeze uart output from other CPUs
  arch_shutdown(0);
  for(;;)
  ;
}

void
printfinit(void)
{
  initlock(&pr.lock, "pr");
  pr.locking = 1;
  printf_init = 1;
}
