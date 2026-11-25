/* The kernel's time base (moved out of arch/riscv/trap.c in b10-6:
 * the tick counter, the timeout/itimer wakeups driven by it, and
 * the ticks lock are all arch-neutral -- each arch's timer
 * interrupt path calls clockintr()). */
#include "types.h"
#include "spinlock.h"
#include "arch.h"
#include "defs.h"
#include "trap.h"
#include "proc.h"
#include "thread.h"

struct spinlock tickslock, timeout_lock;
uint ticks = 0;

uint get_ticksnow(void) {
  uint t;
  acquire(&tickslock);
  t = ticks;
  release(&tickslock);
  return t;
}

/* called by each arch's timer interrupt path (devintr on riscv,
 * the TICLR path in loongarch_trap) */
void
clockintr()
{
  uint now;

  acquire(&tickslock);
  ticks++;
  now = ticks;
  thread_wakeup_chan(&ticks);
  release(&tickslock);

  /*
    I think here is a potential lost wakeup if we don't use a condition lock to constrain the
    futex sleep in futex_wait. if we wakeup timeout here before a potential futex_wait,
    which haven't changed the thread state, we will lost the timeout wakeup.
  */
  acquire(&timeout_lock);
  // wakeup all threads that are sleeping on timeout
  thread_wakeup_timeout(ticks);
  release(&timeout_lock);

  /* ITIMER_REAL expiry: SIGALRM to the armed processes (proc.c). */
  itimer_tick(now);
}

/* one-time init of the time locks (main) */
void
timeinit(void)
{
  initlock(&tickslock, "time");
  initlock(&timeout_lock, "timeout");
}
