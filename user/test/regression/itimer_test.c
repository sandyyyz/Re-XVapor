/* interval timers: ITIMER_REAL (wall clock, SIGALRM via clockintr),
 * ITIMER_VIRTUAL (user-mode CPU ticks, SIGVTALRM) and ITIMER_PROF
 * (any CPU tick, SIGPROF) via the trap path's utime/ktime
 * accounting. Sub-tick requests fire on the next tick; the timer
 * resolution is 100ms, so requests are multiples of that. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <sys/time.h>

#define CHECK(cond, name) do { \
    if (cond) printf("[PASS] %s\n", name); \
    else { printf("[FAIL] %s\n", name); bad = 1; } \
} while (0)

static volatile int alarms = 0, vtalrms = 0, profs = 0;

static void alarm_handler(int sig) { (void)sig; alarms++; }
static void vtalrm_handler(int sig) { (void)sig; vtalrms++; }
static void prof_handler(int sig) { (void)sig; profs++; }

static void set_it(int which, long ms, long iv,
                   void (*fn)(int), int sig)
{
  struct itimerval it;
  struct sigaction sa;

  memset(&sa, 0, sizeof sa);
  sa.sa_handler = fn;
  sigaction(sig, &sa, NULL);
  it.it_value.tv_sec = ms / 1000;
  it.it_value.tv_usec = (ms % 1000) * 1000;
  it.it_interval.tv_sec = iv / 1000;
  it.it_interval.tv_usec = (iv % 1000) * 1000;
  if (setitimer(which, &it, NULL) != 0) {
    printf("FAIL setitimer which=%d errno %d\n", which, errno);
    exit(1);
  }
}

/* burn ~ms milliseconds of pure user-mode CPU (no syscalls inside
 * the loop, so ITIMER_VIRTUAL's utime accounting advances) */
static void burn_user(long ms)
{
  volatile unsigned long x = 0;
  long i;
  long iters = ms * 30000;
  for (i = 0; i < iters; i++)
    x += i;
  (void)x;
}

int main(void) {
  int bad = 0;
  struct itimerval old;
  int i;

  /* invalid which */
  errno = 0;
  CHECK(setitimer(3, NULL, NULL) == -1 && errno == EINVAL,
        "setitimer invalid which EINVAL");

  /* REAL single-shot: 200ms -> one SIGALRM, then disarmed */
  set_it(ITIMER_REAL, 200, 0, alarm_handler, SIGALRM);
  for (i = 0; i < 60 && alarms == 0; i++)
    usleep(100000); /* 100ms slices: 6s max */
  CHECK(alarms == 1, "ITIMER_REAL single-shot fires once");
  usleep(400000);
  CHECK(alarms == 1, "ITIMER_REAL disarmed after single-shot");

  /* getitimer: arm 500ms, immediately query: 0 < left <= 500ms */
  set_it(ITIMER_REAL, 500, 0, alarm_handler, SIGALRM);
  getitimer(ITIMER_REAL, &old);
  CHECK(old.it_value.tv_sec == 0 && old.it_value.tv_usec > 0 &&
        old.it_value.tv_usec <= 500000,
        "getitimer REAL reports remaining time");

  /* REAL interval: 200ms/200ms -> at least 2 SIGALRMs, then disarm */
  set_it(ITIMER_REAL, 200, 200, alarm_handler, SIGALRM);
  for (i = 0; i < 60 && alarms < 3; i++)
    usleep(100000);
  CHECK(alarms >= 3, "ITIMER_REAL interval rearms");
  memset(&old, 0, sizeof old);
  setitimer(ITIMER_REAL, &old, NULL);
  CHECK(getitimer(ITIMER_REAL, &old) == 0 &&
        old.it_value.tv_usec == 0 && old.it_value.tv_sec == 0,
        "ITIMER_REAL disarmed via zero itimerval");

  /* VIRTUAL: 200ms of USER-mode CPU -> SIGVTALRM. Sleeping does not
   * advance it: a pure-sleep control run must leave it armed. */
  set_it(ITIMER_VIRTUAL, 200, 0, vtalrm_handler, SIGVTALRM);
  usleep(600000); /* 600ms wall, no CPU: nothing may fire */
  CHECK(vtalrms == 0, "ITIMER_VIRTUAL does not fire while sleeping");
  getitimer(ITIMER_VIRTUAL, &old);
  CHECK(old.it_value.tv_usec > 0, "ITIMER_VIRTUAL still armed after sleep");
  /* burn user-mode CPU in chunks until it fires (TCG executes
   * ~800M loop ops/sec: 8M iterations is barely one 100ms tick) */
  for (i = 0; i < 40 && vtalrms == 0; i++)
    burn_user(8000);
  for (i = 0; i < 10 && vtalrms == 0; i++)
    usleep(100000); /* handler runs on return to user mode */
  CHECK(vtalrms == 1, "ITIMER_VIRTUAL fires on user-mode CPU");

  /* VIRTUAL disarm */
  memset(&old, 0, sizeof old);
  setitimer(ITIMER_VIRTUAL, &old, NULL);

  /* PROF: 200ms of mixed user+kernel CPU -> SIGPROF */
  set_it(ITIMER_PROF, 200, 0, prof_handler, SIGPROF);
  for (i = 0; i < 4000 && profs == 0; i++) {
    burn_user(5);      /* user-mode ticks */
    (void)getppid();   /* syscall time (kernel-mode ticks) */
    usleep(1000);
  }
  CHECK(profs == 1, "ITIMER_PROF fires on CPU time");

  if (bad)
    return 1;
  printf("ALL ITIMER TESTS PASSED\n");
  return 0;
}
