#ifndef __TIMER_H
#define __TIMER_H

#include "types.h"
#include "arch.h"          /* ARCH_CLOCK_FREQ: the arch tick rate */

#define QEMU 1

/* the tick rate of arch_clock() (riscv: CLINT timebase; loongarch:
 * the constant timer, CPUCFG[4]) */
#define FREQUENCY ARCH_CLOCK_FREQ

#define CLK_FREQ FREQUENCY
#define TICKS_PER_SECOND 10  
#define INTERVAL CLK_FREQ / TICKS_PER_SECOND

#define TIMESPEC2TICKS(ts) ((ts).tv_sec * TICKS_PER_SECOND + (ts).tv_nsec * TICKS_PER_SECOND / 1000000000)
#define TICKS2TIMESPEC(ticks, ts) \
  do { \
    (ts).tv_sec = (ticks) / TICKS_PER_SECOND; \
    (ts).tv_nsec = ((ticks) % TICKS_PER_SECOND) * 1000000000 / TICKS_PER_SECOND; \
  } while(0)
  
#define TIME2SEC(time) (time / FREQUENCY)
#define TIME2NS(time) (time * 1000 * 1000 * 1000 / FREQUENCY)
#define S2NS(sec) (sec * 1000 * 1000 * 1000)
#define TIME2TIMESPEC(time)                                                                                            \
    (struct timespec) { .tv_sec = TIME2SEC(time), .tv_nsec = TIME2NS(time) % (1000 * 1000 * 1000) }

struct tms {
    _clock_t  tms_utime;  // user CPU time
    _clock_t  tms_stime;  // system CPU time
    _clock_t  tms_cutime; // user CPU time of terminated child processes
    _clock_t   tms_cstime; // system CPU time of terminated child processes
};


struct timespec {
    _time_t tv_sec; // seconds
    uint64 tv_nsec;  // nanoseconds
};


struct timeval
{
    _time_t tv_sec;       // seconds
    long tv_usec; // microseconds
};

/* setitimer(2) ABI. Only ITIMER_REAL is implemented (ITIMER_VIRTUAL
 * and ITIMER_PROF need accounted CPU-time sampling). */
struct itimerval {
    struct timeval it_interval; /* reload value, zero = one-shot */
    struct timeval it_value;    /* time to next expiration */
};

#define ITIMER_REAL    0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF    2

#endif