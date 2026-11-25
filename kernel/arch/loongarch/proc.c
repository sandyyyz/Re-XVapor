/* LoongArch process layer (b10-4): fork/exec/wait/exit with real
 * page tables (vm.c), sleep/wakeup, timer preemption of user code,
 * and per-address-space ASIDs (TLB entries are G=0 since two
 * processes now share user VAs).
 *
 * Bring-up simplifications, on purpose: no locks (single hart, no
 * kernel preemption), eager copy in fork (no COW), exec only serves
 * the embedded program table, zombies of exited parents never reap.
 */
#include "types.h"
#include "arch/loongarch.h"
#include "memlayout.h"

void uart_puts(const char *);
void uartputc_sync(int);

/* vm.c: the arch-neutral interface (vm.h) + the port allocator */
#include "vm.h"
void kinit(void);
void *kalloc(void);
void kfree(void *);

/* vectors.S blobs */
extern char initcode_bin[], initcode_len[];
extern char prog2_bin[], prog2_len[];

struct trapframe {
  uint64 gpr[32];
  uint64 era;
  uint64 prmd;
  uint64 estat;
};

struct context {
  uint64 ra, sp, fp, s[9];
};

void swtch(struct context *, struct context *);
void userret(struct trapframe *);
static void forkret(void);

enum procstate { UNUSED, RUNNABLE, RUNNING, SLEEPING, ZOMBIE };

struct lproc {
  enum procstate state;
  int pid;
  struct lproc *parent;
  void *chan;              /* sleep channel */
  int xstate;              /* exit status, reaped by wait4 */
  uint64 kstack;            /* kernel stack page (kernel VA) */
  struct trapframe *tf;     /* kstack top - 288: eentry lands here */
  uint64 *pagetable;        /* L2 root (kernel VA) */
  uint64 asid;              /* TLB ASID for this address space */
  struct context ctx;
};

#define NPROC 8
static struct lproc procs[NPROC];
static struct lproc *curproc;
static struct context scheduler_ctx;
void *trap_ksp;                 /* vectors.S: PLV3 traps switch here */

char refill_stack[288] __attribute__((aligned(16)));

static void print_u64(uint64 v);

volatile uint64 ticks;

/* TLBELO (cpu-csr.h TLBENTRY_64): V|D|PLV=3|MAT=coherent, PPN at
 * [47:12]. G=0 now: entries match only this address space's ASID. */
#define TLBELO(pa) (((uint64)(pa) & 0xfffffffff000UL) | 0x1fUL)

static uint64 next_asid = 1;
static int nextpid = 1;

/* refill walker: fill the 4K odd/even pair around badv from the
 * current process's page table. An unmapped half is filled V=0,
 * which converts a retry into a PIL/PIS/PIF fault at EENTRY, never
 * a refill loop. */
void
tlb_fill(uint64 badv)
{
  uint64 base = badv & ~0x1fffUL;
  uint64 e0 = 0, e1 = 0;

  if(curproc && curproc->pagetable) {
    uint64 pa = walkaddr(curproc->pagetable, base);
    if(pa)
      e0 = TLBELO(pa);
    pa = walkaddr(curproc->pagetable, base + 0x1000);
    if(pa)
      e1 = TLBELO(pa);
  }
  csr_write(LOONGARCH_CSR_TLBRELO0, e0);
  csr_write(LOONGARCH_CSR_TLBRELO1, e1);
  /* hardware preloads only TLBREHI.VPPN; the PS field (log2 page
   * size, 12 for 4K) is ours to set (QEMU fill_tlb_entry) */
  uint64 hi = csr_read(LOONGARCH_CSR_TLBREHI);
  csr_write(LOONGARCH_CSR_TLBREHI, (hi & ~0x3fUL) | 12);
  __asm__ volatile("tlbfill");
}

static struct lproc *
alloc_proc(void)
{
  for(struct lproc *p = procs; p < &procs[NPROC]; p++) {
    if(p->state == UNUSED) {
      p->pid = nextpid++;
      p->parent = 0;
      p->chan = 0;
      p->xstate = 0;
      p->pagetable = 0;
      p->asid = 0;
      p->kstack = 0;
      return p;
    }
  }
  return 0;
}

/* the first user process: initcode at user VA 0, one stack page */
static void
user_proc_init(void)
{
  struct lproc *p = alloc_proc();
  p->kstack = (uint64)kalloc();
  p->tf = (struct trapframe *)(p->kstack + PGSIZE - 288);
  p->pagetable = uvmcreate();
  p->asid = next_asid++;

  char *code = kalloc();
  char *ustack = kalloc();
  mappages(p->pagetable, 0, PGSIZE, (uint64)code, PTE_W | PTE_U);
  mappages(p->pagetable, 0x1000, PGSIZE, (uint64)ustack, PTE_W | PTE_U);

  uint64 len = (uint64)(initcode_len - initcode_bin);
  { const char *src = initcode_bin; volatile char *dst = code;
    uint64 n = len;
    while(n--)
      *dst++ = *src++; }

  p->tf->era = 0;
  p->tf->prmd = 0x7;            /* PPLV=3 | PIE=1 */
  p->tf->gpr[3] = 0x2000;       /* $sp (r3!) */
  p->ctx.ra = (uint64)forkret;
  p->ctx.sp = (uint64)p->tf;
  p->state = RUNNABLE;
}

/* first swtch lands here on the process kernel stack */
static void
forkret(void)
{
  userret(curproc->tf);         /* ertn to PLV3, never returns */
}

/* ---- scheduling ---- */

static void
sched(void)
{
  /* caller sets the new state first; the scheduler will pick us up */
  swtch(&curproc->ctx, &scheduler_ctx);
}

static void
yield(void)
{
  curproc->state = RUNNABLE;
  sched();
}

static void
sleep(void *chan)
{
  curproc->chan = chan;
  curproc->state = SLEEPING;
  sched();
  curproc->chan = 0;
}

static void
wakeup(void *chan)
{
  for(struct lproc *p = procs; p < &procs[NPROC]; p++)
    if(p->state == SLEEPING && p->chan == chan)
      p->state = RUNNABLE;
}

static void
free_user(struct lproc *p)
{
  if(p->pagetable)
    uvmfree(p->pagetable, 2 * PGSIZE);   /* code page + stack page */
  if(p->kstack)
    kfree((void *)p->kstack);
  p->pagetable = 0;
  p->kstack = 0;
}

/* ---- embedded program table for exec (b10-4) ---- */

struct uprog {
  const char *name;
  char *bin;
  char *binend;
};

static struct uprog uprogs[] = {
  { "init", initcode_bin, initcode_len },
  { "prog2", prog2_bin, prog2_len },
};

static int
name_eq(const char *user_path, const char *name)
{
  /* direct deref of user memory: the refill walks curproc's table
   * and TLB entries are PLV3, so PLV0 may read them */
  for(int i = 0; name[i]; i++)
    if(user_path[i] != name[i])
      return 0;
  return user_path[0] != 0;
}

/* swap the address space for an embedded program */
static int
do_execve(struct lproc *p, const char *path)
{
  const struct uprog *up = 0;
  for(unsigned i = 0; i < sizeof(uprogs) / sizeof(uprogs[0]); i++)
    if(name_eq(path, uprogs[i].name))
      up = &uprogs[i];
  if(!up)
    return -1;

  uint64 *old = p->pagetable;
  uint64 *pt = uvmcreate();
  char *code = kalloc(), *ustack = kalloc();
  if(!pt || !code || !ustack) {
    if(pt) uvmfree(pt, 0);
    if(code) kfree(code);
    if(ustack) kfree(ustack);
    return -1;
  }
  p->pagetable = pt;
  p->asid = next_asid++;        /* fresh ASID: stale entries unreachable */
  csr_write(LOONGARCH_CSR_ASID, p->asid);   /* and switch the CPU to it now,
   * or refills still fill under the old ASID and the stale old-space
   * VA-0 entry answers the first fetch of the new image */
  mappages(pt, 0, PGSIZE, (uint64)code, PTE_W | PTE_U);
  mappages(pt, 0x1000, PGSIZE, (uint64)ustack, PTE_W | PTE_U);

  uint64 len = (uint64)(up->binend - up->bin);
  { const char *src = up->bin; volatile char *dst = code;
    uint64 n = len;
    while(n--)
      *dst++ = *src++; }

  if(old)
    uvmfree(old, 2 * PGSIZE);

  struct trapframe *tf = p->tf;
  for(int i = 0; i < 32; i++)
    tf->gpr[i] = 0;
  tf->era = 0;
  tf->prmd = 0x7;               /* PPLV=3 | PIE=1 */
  tf->gpr[3] = 0x2000;          /* $sp */
  return 0;
}

/* ---- syscalls: Linux loongarch numbers, args $a0-$a5, retval $a0 --- */

static void
sys_fork(struct trapframe *tf)
{
  struct lproc *np = alloc_proc();
  if(!np) {
    tf->gpr[4] = -1;
    return;
  }
  np->kstack = (uint64)kalloc();
  np->tf = (struct trapframe *)(np->kstack + PGSIZE - 288);
  np->pagetable = uvmcreate();
  if(np->kstack && np->pagetable &&
     uvmcopy(curproc->pagetable, np->pagetable, 2 * PGSIZE) < 0) {
    uvmfree(np->pagetable, 0); /* uvmcopy unmapped its partial leaves */
    np->pagetable = 0;
  }
  if(!np->kstack || !np->pagetable) {
    free_user(np);
    np->state = UNUSED;
    tf->gpr[4] = -1;
    return;
  }
  np->asid = next_asid++;
  np->parent = curproc;

  /* child resumes at the instruction after the ecall with $a0 = 0 */
  for(int i = 0; i < 32; i++)
    np->tf->gpr[i] = tf->gpr[i];
  np->tf->era = tf->era + 4;
  np->tf->prmd = tf->prmd;
  np->tf->estat = tf->estat;
  np->tf->gpr[4] = 0;

  np->ctx.ra = (uint64)forkret;
  np->ctx.sp = (uint64)np->tf;
  np->state = RUNNABLE;
  tf->gpr[4] = np->pid;
}

static void
sys_exit(struct trapframe *tf)
{
  curproc->xstate = (int)tf->gpr[4];
  if(curproc->parent)
    wakeup(curproc->parent);
  curproc->state = ZOMBIE;
  sched();                      /* no return to user */
}

static void
sys_wait4(struct trapframe *tf)
{
  int *ustatus = (int *)tf->gpr[5];   /* wait4(pid, *status, ...) */

  for(;;) {
    int have = 0;
    for(struct lproc *p = procs; p < &procs[NPROC]; p++) {
      if(p->state == UNUSED || p->parent != curproc)
        continue;
      have = 1;
      if(p->state == ZOMBIE) {
        if(ustatus)
          *ustatus = p->xstate;
        int pid = p->pid;
        uart_puts("[reaped pid ");
        print_u64(pid);
        uart_puts(", status ");
        print_u64(p->xstate);
        uart_puts("]\n");
        free_user(p);
        p->state = UNUSED;
        p->pid = 0;
        p->parent = 0;
        tf->gpr[4] = pid;
        return;
      }
    }
    if(!have) {
      tf->gpr[4] = (uint64)-1;
      return;
    }
    sleep(curproc);
  }
}

static void
syscall(struct trapframe *tf)
{
  uint64 num = tf->gpr[11];     /* $a7 */

  switch(num) {
  case 64: {                    /* write(fd, buf, len) */
    const char *buf = (const char *)tf->gpr[5];
    uint64 len = tf->gpr[6];
    for(uint64 i = 0; i < len; i++)
      uartputc_sync(buf[i]);
    tf->gpr[4] = len;
    break;
  }
  case 93:                       /* exit(status) */
    sys_exit(tf);
    for(;;);                    /* no return from exit */
  case 172:                      /* getpid() */
    tf->gpr[4] = curproc->pid;
    break;
  case 220:                      /* clone -> fork semantics */
    sys_fork(tf);
    break;
  case 221:                      /* execve(path, argv, envp) */
    tf->gpr[4] = (uint64)do_execve(curproc, (const char *)tf->gpr[4]);
    break;
  case 260:                      /* wait4(pid, *status, ...) */
    sys_wait4(tf);
    break;
  default:
    uart_puts("\nunknown syscall ");
    print_u64(num);
    uart_puts(", killing\n");
    curproc->state = ZOMBIE;
    sched();
    for(;;);
  }
  tf->era += 4;                 /* skip the ecall */
}

void
loongarch_trap(struct trapframe *tf)
{
  uint64 estat = tf->estat;
  int from_user = (tf->prmd & 0x3) != 0;

  if(estat & ESTAT_IS_TIMER) {
    csr_write(LOONGARCH_CSR_TICLR, 1);
    ticks++;
    /* preempt user code only: the kernel runs trap-to-trap */
    if(from_user) {
      yield();
      return;
    }
    return;
  }
  if(estat & ESTAT_IS_IPI) {
    uart_puts("unexpected IPI\n");
    return;
  }

  uint64 ecode = (estat >> 16) & 0x3f;
  if(from_user) {
    switch(ecode) {
    case 11:                    /* SYSCALL */
      syscall(tf);
      return;
    default:
      uart_puts("\nuser exception, killing\n");
      curproc->state = ZOMBIE;
      sched();
    }
  }

  uart_puts("\nunexpected kernel exception, halting\n");
  uart_puts("era/estat/badv:\n");
  { static const char hex[] = "0123456789abcdef";
    uint64 v[3] = { tf->era, estat, csr_read(LOONGARCH_CSR_BADV) };
    for(int i = 0; i < 3; i++) {
      for(int nib = 60; nib >= 0; nib -= 4)
        uartputc_sync(hex[(v[i] >> nib) & 0xf]);
      uartputc_sync('\n');
    }
  }
  for(;;)
    __asm__ volatile("idle 0");
}

static void
print_u64(uint64 v)
{
  char buf[24];
  int i = 0;
  if(v == 0)
    buf[i++] = '0';
  while(v) {
    buf[i++] = '0' + v % 10;
    v /= 10;
  }
  while(i > 0)
    uartputc_sync(buf[--i]);
}

/* xv6-style round-robin scheduler with a heartbeat while idling */
void
scheduler(void)
{
  static uint64 last;
  kinit();
  user_proc_init();

  for(;;) {
    /* swtch back from a syscall leaves IE=0 (exception entry cleared
     * it): re-enable or the timer never fires again after a reap */
    csr_write(LOONGARCH_CSR_CRMD, csr_read(LOONGARCH_CSR_CRMD) | (1u << 2));
    int ran = 0;
    for(struct lproc *p = procs; p < &procs[NPROC]; p++) {
      if(p->state != RUNNABLE)
        continue;
      p->state = RUNNING;
      curproc = p;
      trap_ksp = (void *)(p->kstack + PGSIZE);
      csr_write(LOONGARCH_CSR_ASID, p->asid);
      swtch(&scheduler_ctx, &p->ctx);
      curproc = 0;
      ran = 1;
    }
    if(!ran) {
      if(ticks - last >= 10) {
        last = ticks;
        uart_puts("kernel idle heartbeat, ticks ");
        print_u64(ticks);
        uart_puts("\n");
      }
      __asm__ volatile("idle 0");
    }
  }
}
