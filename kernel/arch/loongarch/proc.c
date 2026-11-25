/* LoongArch bring-up process layer (b10-3): bump allocator, one user
 * process, xv6-style scheduler, Linux syscall ABI (nr in $a7, args
 * $a0-$a5, retval $a0), and the software TLB refill walker.
 *
 * The user VA map is a flat (va,pa) array for now -- the real
 * multi-level page tables join when the generic vm layer is ported.
 */
#include "types.h"
#include "loongarch.h"
#include "memlayout.h"

void uart_puts(const char *);
void uartputc_sync(int);

extern char initcode_bin[];
extern char initcode_len[];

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

enum procstate { UNUSED, RUNNABLE, RUNNING, ZOMBIE };

struct umap {
  int n;
  struct { uint64 va, pa; } e[8];
};

struct lproc {
  enum procstate state;
  uint64 kstack;          /* page for the kernel stack (kernel VA) */
  struct trapframe *tf;   /* kstack top - 288: eentry lands here */
  struct context ctx;
  struct umap map;
};

#define NPROC 2
static struct lproc procs[NPROC];
static struct lproc *curproc;
static struct context scheduler_ctx;
void *trap_ksp;                 /* vectors.S: PLV3 traps switch here */

char refill_stack[288] __attribute__((aligned(16)));

static void print_u64(uint64 v);

volatile uint64 ticks;

/* bump allocator over RAM bank0 behind the kernel image */
/* end: first free byte of the image (kernel.ld PROVIDE), the bump
 * allocator's origin -- leaving it zero cost a day of trace reading:
 * the first alloc zeroed "pages" at user VA 0 instead */
extern char end[];
static char *alloc_top = end;

static char *
alloc_page(void)
{
  /* bump from `end`, which is not page aligned: round up first, or the
   * "page" handed out straddles two pages and the user mapping of VA 0
   * lands at the page base, not the blob */
  alloc_top = (char *)(((uint64)alloc_top + PGSIZE - 1) & ~(uint64)(PGSIZE - 1));
  char *p = alloc_top;
  /* alloc_top is a KERNEL VA (DMW1 window): compare window-relative,
   * or every page looks out of range and NULL comes back */
  if((uint64)p >= KERNEL_DMW1_VA + PHYSTOP)
    return 0;
  alloc_top += PGSIZE;
  for(char *q = p; q < p + PGSIZE; q++)
    *q = 0;
  return p;
}

/* TLBELO (cpu-csr.h TLBENTRY_64): V|D|PLV=3|MAT=coherent|G, PPN at
 * [47:12]. G=1 dodges ASID bookkeeping while there is one process. */
#define TLBELO(pa) (((uint64)(pa) & 0xfffffffff000UL) | 0x5fUL)

/* refill walker: fill the 4K odd/even pair around badv. An unmapped
 * half is filled V=0, which converts a retry into a PIL/PIS/PIF
 * page fault at EENTRY (QEMU tlb_helper.c), never a refill loop. */
void
tlb_fill(uint64 badv)
{
  uint64 base = badv & ~0x1fffUL;
  struct lproc *p = curproc;
  uint64 e0 = 0, e1 = 0;

  if(p) {
    for(int i = 0; i < p->map.n; i++) {
      if(p->map.e[i].va == base)
        e0 = TLBELO(p->map.e[i].pa);
      if(p->map.e[i].va == base + 0x1000)
        e1 = TLBELO(p->map.e[i].pa);
    }
  }
  csr_write(LOONGARCH_CSR_TLBRELO0, e0);
  csr_write(LOONGARCH_CSR_TLBRELO1, e1);
  /* hardware preloads only TLBREHI.VPPN; the PS field (log2 page
   * size, 12 for 4K) is ours to set (QEMU fill_tlb_entry) */
  uint64 hi = csr_read(LOONGARCH_CSR_TLBREHI);
  csr_write(LOONGARCH_CSR_TLBREHI, (hi & ~0x3fUL) | 12);
  __asm__ volatile("tlbfill");
}

static void
umap_add(struct lproc *p, uint64 va, uint64 pa)
{
  p->map.e[p->map.n].va = va;
  p->map.e[p->map.n].pa = pa;
  p->map.n++;
}

/* the first user process: initcode at user VA 0, one stack page */
static void
user_proc_init(void)
{
  struct lproc *p = &procs[0];
  p->kstack = (uint64)alloc_page();
  p->tf = (struct trapframe *)(p->kstack + PGSIZE - 288);

  char *code = alloc_page();
  char *ustack = alloc_page();

  uint64 len = (uint64)(initcode_len - initcode_bin);
  { const char *src = initcode_bin; volatile char *dst = code;
    uint64 n = len;
    while(n--)
      *dst++ = *src++; }

  umap_add(p, 0, (uint64)code);
  umap_add(p, 0x1000, (uint64)ustack);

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

static void
proc_free(struct lproc *p)
{
  /* pages come from the bump allocator: nothing to free */
  p->state = UNUSED;
  p->map.n = 0;
}

/* user syscalls: Linux loongarch numbers, retval (and args) in $a0 */
static void
syscall(struct trapframe *tf)
{
  uint64 num = tf->gpr[11];     /* $a7 */

  switch(num) {
  case 64: {                    /* write(fd, buf, len) */
    const char *buf = (const char *)tf->gpr[5];
    uint64 len = tf->gpr[6];
    for(uint64 i = 0; i < len; i++)
      uartputc_sync(buf[i]);    /* user VA: TLB-mapped, PLV0 readable */
    tf->gpr[4] = len;
    break;
  }
  case 93:                       /* exit(status) */
    uart_puts("\nuser exit(");
    print_u64(tf->gpr[4]);
    uart_puts("), kernel takes over\n");
    curproc->state = ZOMBIE;
    swtch(&curproc->ctx, &scheduler_ctx);   /* no return to user */
  default:
    uart_puts("\nunknown syscall, killing\n");
    curproc->state = ZOMBIE;
    swtch(&curproc->ctx, &scheduler_ctx);
  }
  tf->era += 4;                 /* skip the ecall */
}

void
loongarch_trap(struct trapframe *tf)
{
  uint64 estat = tf->estat;
  int from_user = (tf->prmd & 0x3) != 0;

  if(estat & ESTAT_IS_TIMER) {
    static int tn;
    if(tn < 3) {
      tn++;
      uart_puts("TICK esp=0x"); print_u64(tf->gpr[3]);
      uart_puts(" prmd=0x"); print_u64(tf->prmd);
      uart_puts(" era=0x"); print_u64(tf->era);
      uart_puts("\n");
    }
    csr_write(LOONGARCH_CSR_TICLR, 1);
    ticks++;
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
      swtch(&curproc->ctx, &scheduler_ctx);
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
      swtch(&scheduler_ctx, &p->ctx);
      curproc = 0;
      ran = 1;
      if(p->state == ZOMBIE) {
        proc_free(p);
        uart_puts("process reaped, idling\n");
      }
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
