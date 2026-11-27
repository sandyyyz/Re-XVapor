/* LoongArch exception/timer/trap layer (b10-2..b10-6).
 *
 * The vectors (vectors.S): EENTRY takes every exception/interrupt
 * except TLB refill; a trap from PLV3 switches to the current
 * thread's kernel stack (trap_ksp) and builds the frozen-layout
 * trapframe there (== t->trapframe, where arch_thread_tf_alloc put
 * it); a kernel trap saves the same frame on the current stack.
 * TLBRENTRY switches to the dedicated refill stack and calls
 * tlb_fill (vm.c). userret returns to PLV3 from a trapframe.
 *
 * The dispatch (loongarch_trap) mirrors arch/riscv/trap.c's
 * usertrap/kerneltrap split, on the generic proc/thread layer:
 * syscalls go to the generic syscall() (same Linux 64-bit numbers
 * the riscv table carries); the timer goes to the generic
 * clockintr() (kernel/time.c) and preempts user code.
 */
#include "types.h"
#include "arch/loongarch.h"
#include "memlayout.h"   /* KSTACK_PAGES */
#include "arch.h"
#include "spinlock.h"
#include "trap.h"
#include "proc.h"
#include "thread.h"
#include "defs.h"
#include "vm.h"
#include "signal.h"

extern char eentry_vec[], tlbrefill_vec[];
extern volatile int boot_hart;   /* init/main.c: riscv trap.c does the same */

/* hardware ASID width: CSR ASID[63:32] is the read-only ASIDBITS
 * (mm_alloc_asid sizes the pool from this) */
int
arch_asid_bits(void)
{
  return (int)(csr_read(LOONGARCH_CSR_ASID) >> 32);
}
extern void userret(struct trapframe *);

/* vectors.S: PLV3 traps switch to this stack before building the
 * frame; usertrapret keeps it aimed at the current thread's kstack.
 * PER-CPU (b16): a single global had one cpu's usertrapret
 * retargeting the other cpu's trap stack. */
void *trap_ksp[NCPU];

/* full TLB flush on address-space switch instead of per-address-
 * space ASIDs (b10-6): the CPU stays on ASID 0 and usertrapret
 * invalidates everything whenever the address space changed since
 * the last ertn. Crude but always correct single-hart; per-ASID
 * entries return with the SMP batch.
 *
 * b16 (SMP): the record is PER-CPU now (a global had cpu A's
 * switches suppressing cpu B's necessary flushes), and it also
 * compares the mm's tlb_gen -- the generation counter every
 * unmap/permission rewrite bumps. invtlb only invalidates the
 * LOCAL cpu's copies, so a process whose mappings changed while it
 * ran elsewhere would resume on this cpu with stale entries unless
 * the generation check catches it. The mm is identified by its
 * monotonic mmid (NOT the pagetable pointer: pages are recycled). Map-inserts (demand fill) do
 * not bump the generation: a VA absent from a table was never
 * cached, so no other cpu can hold a stale entry for it. */
static uint64 last_mmid[NCPU];
static uint64 last_tlb_gen[NCPU];

/* non-static: vm.c's mappages drops the TLB after new user
 * mappings (stale V=0 refill entries -- see there) */
void
invtlb_all(void)
{
  /* invtlb op 0: invalidate all entries regardless of ASID/VA */
  __asm__ volatile("invtlb 0x0, $zero, $zero" ::: "memory");
}

/* drop the TLB entry for one VA (op 1: all ASIDs, matching VA).
 * Unmaps must do this immediately: unlike riscv, whose satp reload
 * on every user return flushes the TLB, an ertn re-enters the same
 * address space here, so a stale entry would keep answering a
 * since-unmapped VA (the freed page then takes user writes while
 * it sits on the freelist -- the stress mmap/munmap loop hit
 * exactly that, corrupting kalloc's freelist to 0x0101... junk) */
void
invtlb_va(uint64 va)
{
  __asm__ volatile("invtlb 0x1, $zero, %0" :: "r"(va) : "memory");
}

/* the `cpucfg rd, rj` instruction reads cpucfg[rj]: runtime-indexed,
 * unlike csrrd whose CSR number is an instruction immediate */
static inline uint64
read_cpucfg(int idx)
{
  uint64 v;
  __asm__ volatile("cpucfg %0, %1" : "=r"(v) : "r"((uint64)idx));
  return v;
}

/* ---- arch contract (main/init) ---- */

void
trapinit(void)
{
  /* nothing to do: the tick/timeout locks live in time.c
   * (timeinit), ppollinit runs from main. Kept for the contract. */
}

/* EENTRY/TLBRENTRY vectors, STLB geometry, timer at 10Hz, then the
 * mode switch: DA=0 PG=1 with PLV0-only DMW1 (QEMU 8.2: DMW
 * translates only with PG=1 -- see entry.S). Everything the kernel
 * touches lives in the DMW1 window; user pages go through the TLB
 * (software refill in vectors.S + tlb_fill in vm.c). */
#define TICKS_PER_SECOND 10

void
trapinithart(void)
{
  csr_write(LOONGARCH_CSR_EENTRY, (uint64)eentry_vec);
  csr_write(LOONGARCH_CSR_TLBRENTRY, (uint64)tlbrefill_vec);

  /* scalar FPU on for user code (glibc startup touches FP well
   * before main): the kernel never emits FP instructions and
   * swtch.S spills the f[]/fcsr per thread, so leaving it always
   * enabled is safe (b11) */
  csr_write(LOONGARCH_CSR_EUEN, EUEN_FPE);

  /* STLB entries take their page size from STLBPS (shared); the
   * refill handler sets TLBREHI.PS=12 (4K) and tlbfill routes to the
   * STLB only when TLBREHI.PS == STLBPS (QEMU helper_tlbfill) */
  csr_write(LOONGARCH_CSR_STLBPS, 12);

  /* timer: CPUCFG[4] = constant-counter frequency (QEMU: 100 MHz).
   * QEMU 8.2 constant_timer computes the period from raw TCFG bits
   * [47:2] -- i.e. 4x the InitVal field value -- so divide by 4 to
   * get the intended rate (see docs/FIXES.md b10-4). */
  uint64 freq = read_cpucfg(4);
  uint64 init = freq / (TICKS_PER_SECOND * 4);
  csr_write(LOONGARCH_CSR_TCFG, TCFG_EN | (init << 2) | TCFG_PERIOD);
  /* timer + external (extioi pin0) interrupts; ESTAT IS bit 12 is
   * the IPI device (TLB shootdown, b24) */
  csr_write(LOONGARCH_CSR_ECFG, ECFG_LIE_TIMER | ECFG_LIE_HWI0 |
            ECFG_LIE_IPI);

  /* DA=0, PG=1, PLV=0, IE=1, DATF/DATM=coherent */
  csr_write(LOONGARCH_CSR_CRMD, 0xb4);

}

/* The QEMU 8.2 'virt' interrupt tree (arch/loongarch.h for the
 * map): device -> pch_pic (MMIO 0x10000000) -> extioi (IOCSR) ->
 * ESTAT IS bit 2. The pch_pic's default HTMSI vector table sends
 * every line to extioi 0; program the identity so pch_pic line n
 * arrives as extioi line n, then enable exactly the lines we
 * dispatch. The extioi's default ipmap/coremap route everything to
 * cpu0/pin0 -- no routing writes needed. */
void
plicinit(void)
{
  /* pch_pic resets FULLY MASKED (int_mask = ~0): unmask the low
   * bank (this board wires 32 lines) before anything can raise */
  *(volatile uint32 *)PCH_PIC_INT_MASK = 0;

  for(int line = 0; line < 32; line++)
    *(volatile uint8 *)(PCH_PIC_HTMSI_VEC + line) = (uint8)line;

  /* enable: extioi 2 (uart RX) + 16-19 (the gpex host's four INTx
   * lines -- the virtio-pci disk rides one after the slot swizzle) */
  iocsr_write32(EXTIOI_ENABLE(0), (1u << IRQ_UART) |
                (0xfu << IRQ_PCIE0));
}

/* per-cpu: a secondary core coming online claims the PCIe INTx
 * group's device interrupts: the boot core keeps the console,
 * timer and scheduler work, and the disk IRQ load moves off it
 * (b22: the extioi default coremap routes everything to cpu0).
 * On a single-cpu run nobody claims the group and it stays on
 * cpu0, so a CPUS=1 build is unaffected. */
static int intx_claimed;

/* route one extioi line to a cpu: coremap is a byte-per-line cpu
 * bitmap packed 4 lines per 4-byte register -- read-modify-write
 * the word and patch our byte (QEMU targets ctz(byte)) */
static void
extioi_route_line(int line, int cpu)
{
  uint64 addr = EXTIOI_COREMAP(line >> 2);
  uint32 v = iocsr_read32(addr);
  v &= ~(0xffu << ((line & 3) * 8));
  v |= 1u << (cpu + (line & 3) * 8);
  iocsr_write32(addr, v);
}

void
plicinithart(void)
{
  /* per-cpu IPI device: unmask the shootdown vector so CORE_SET
   * bits (raised by other cpus' IOCSR_IPI_SEND) drive ESTAT IS 12 */
  iocsr_write32(IPI_CORE_EN, 1u << TLB_IPI_VECTOR);

  if(cpuid() != 0 && __sync_lock_test_and_set(&intx_claimed, 1) == 0) {
    for(int i = 0; i < 4; i++)
      extioi_route_line(IRQ_PCIE0 + i, cpuid());
  }
}

/* dispatch one round of external interrupts: read this cpu's extioi
 * COREISR, run the handler for each pending line, then ack the line
 * (write-1-clear -- this is also what drops ESTAT IS bit 2). Order:
 * handler first (the virtio ACK deasserts the device line), then
 * the COREISR clear, like riscv's devintr/plic_complete pair. */
static void
loongarch_extintr(void)
{
  uint32 pending = iocsr_read32(EXTIOI_COREISR(0));
  while(pending) {
    int line = __builtin_ctz(pending);
    pending &= ~(1u << line);
    switch(line) {
    case IRQ_UART:
      uartintr();
      break;
    case IRQ_PCIE0 + 0: case IRQ_PCIE0 + 1:
    case IRQ_PCIE0 + 2: case IRQ_PCIE0 + 3:
      virtio_disk_intr();
      break;
    default:
      printf("unexpected ext interrupt: extioi line %d\n", line);
      break;
    }
    iocsr_write32(EXTIOI_COREISR(0), 1u << line);
  }
}

/* ---- return to user ---- */

/* the riscv kernel returns through a trampoline page that also
 * switches page tables; here the kernel VA never stops being
 * mapped (DMW1), so returning is just pointing the CSRs at the
 * frame and jumping to userret. */
void
usertrapret(void)
{
  struct proc *p = myproc();
  struct tcb *t = mythread();

  intr_off();

  /* future PLV3 traps build their frame at the top of this
   * thread's kernel stack */
  trap_ksp[cpuid()] = (void *)(t->kstack + KSTACK_PAGES * PGSIZE);

  /* back to PLV3 with interrupts enabled */
  t->trapframe->prmd = 0x7;      /* PPLV=3 | PIE=1 */

  /* stale TLB entries of the previous address space must never
   * answer this space's user VAs: flush on the switch, and again
   * whenever the mm's PTE generation changed elsewhere (see the
   * comment at last_pagetable) */
  int cid = cpuid();
  if(last_mmid[cid] != p->mm->mmid
     || last_tlb_gen[cid] != p->mm->tlb_gen) {
    /* b17 ASIDs: a REAL (nonzero) asid on a DIFFERENT mm needs no
     * flush -- the hardware never matches the old mm's entries
     * against it. Same mm with a changed generation, or a degraded
     * (asid 0) mm (which shares asid 0 with every other degraded
     * mm), still flushes everything. */
    if(p->mm->asid == 0 || last_mmid[cid] == p->mm->mmid)
      invtlb_all();
    csr_write(LOONGARCH_CSR_ASID, p->mm->asid);
    last_mmid[cid] = p->mm->mmid;
    last_tlb_gen[cid] = p->mm->tlb_gen;
  }

  userret(t->trapframe);         /* ertn, never returns */
}

/* ---- dispatch (called by eentry_vec with the frame on the
 * appropriate stack) ---- */

static void
print_hex(uint64 v)
{
  static const char hex[] = "0123456789abcdef";
  for(int nib = 60; nib >= 0; nib -= 4)
    uartputc_sync(hex[(v >> nib) & 0xf]);
}

/* exceptions: ESTAT.Ecode, bits [21:16] */
/* ESTAT.ECODE numbers (QEMU 8.2 target/loongarch EXCCODE_*; the
 * LoongArch v1.10 spec matches). PIL/PIS/PIF are the demand-fill
 * faults (TLB refill walks miss); the bring-up batches carried the
 * 4/5/6 numbers of an older manual -- a busybox data-page store
 * (ecode 2) fell into "unexpected" instead of the fault path */
#define EC_INT      0            /* interrupt (see ESTAT.IS) */
#define EC_PIL      1            /* page-invalidate load */
#define EC_PIS      2            /* page-invalidate store */
#define EC_PIF      3            /* page-invalidate fetch */
#define EC_PPI      7            /* page privilege inept */
#define EC_ADEF     8            /* fetch address error */
#define EC_SYSCALL  11
#define EC_FPD      15           /* float-point disabled -- never
                                 * fires: EUEN.FPE is always on and
                                 * swtch owns the FP state */

void
loongarch_trap(struct trapframe *tf)
{
  uint64 estat = tf->estat;
  uint64 ecode = (estat >> 16) & 0x3f;
  int from_user = (tf->prmd & 0x3) != 0;
  /* NULL in scheduler/main context: myproc() dereferences
   * c->thread->p, so it must only run when a thread is (from_user
   * traps are thread-bound by construction) */
  struct proc *p = 0;
  struct tcb *t = 0;

  if(from_user) {
    p = myproc();
    t = mythread();
  }

  /* ---- interrupts (ECODE 0): dispatch on the IS summary bits ----
   * The ecode must gate this: a pending-but-undelivered timer (IE
   * was off) stays set in ESTAT.IS, so an EXCEPTION arriving with a
   * pending timer must not take the timer branch -- before the
   * ecode check, a syscall+pending-timer looped forever (era never
   * advanced). */
  if(ecode == EC_INT) {
    if(estat & ESTAT_IS_TIMER) {
      csr_write(LOONGARCH_CSR_TICLR, 1);
      /* only the boot cpu advances the global tick and runs the
       * timeout wakeups (every cpu still re-arms its own timer
       * below and preempts user code): two cpus bumping `ticks`
       * made every timeout fire at 2x rate (b16 -- futex_test's
       * 50ms timeout elapsed in 35ms) */
      if(cpuid() == boot_hart)
        clockintr();            /* generic ticks/timeout/itimer path */

      if(from_user) {
        /* preempt user code (the generic layer's spinlocks keep
         * interrupts off across their critical sections, so a timer
         * can never preempt locked kernel code) */
        p->utime++;
        itimer_cpu_tick(p, 1);  /* ITIMER_VIRTUAL/PROF */
        thread_yield();
        goto user_epilogue;     /* signals may have arrived while
                                 * we were descheduled */
      }
      /* kernel context: yield if this landed in a running thread
       * (like riscv's kerneltrap); the scheduler itself (thread ==
       * NULL) just returns to its loop */
      t = mythread();
      if(t != 0 && t->state == TCB_RUNNING) {
        p = myproc();           /* t set: a thread really runs */
        p->ktime++;
        itimer_cpu_tick(p, 0);  /* ITIMER_PROF */
        thread_yield();
      }
      return;                   /* vectors restores from the frame */
    }
    if(estat & ESTAT_IS_IPI) {
      /* the shootdown IPI (kernel/mm/shootdown.c): drop the CORE
       * status bit FIRST -- a shootdown arriving after this clear
       * re-raises the line as a fresh interrupt, and the flush+ack
       * below covers everything already counted */
      iocsr_write32(IPI_CORE_CLEAR, 1u << TLB_IPI_VECTOR);
      tlb_ipi_intr();
      return;
    }
    if(estat & ESTAT_IS_EXT) {   /* pch_pic/extioi tree */
      loongarch_extintr();
      return;
    }
    printf("unexpected interrupt, estat %p\\n", estat);
    return;
  }

  /* ---- exceptions ---- */
  switch(ecode) {
  case EC_SYSCALL:
    if(!from_user)
      break;                    /* kernel ecall: no such thing here */
    if(thread_killed(t))
      thread_exit(-1);
    tf->era += 4;               /* past the ecall */
    intr_on();
    syscall();                  /* generic dispatch: a7/a0-a5/retval */
    goto user_epilogue;

  case EC_PIL: case EC_PIS: case EC_PIF: case EC_PPI:
  case EC_ADEF: case EC_FPD:
    if(!from_user)
      break;                    /* kernel fault: unrecoverable below */
    /* demand-fill on a lazily-mapped VMA page: materialize it
     * exactly like riscv's pgfault path (the generic resolver),
     * then retry the faulting instruction. EC_PPI (privilege) goes
     * through resolve too: a present PTE there yields -1 below. */
    if(ecode == EC_PIL || ecode == EC_PIS || ecode == EC_PIF ||
       ecode == EC_PPI) {
      /* map the ecode onto the scause access encodings the resolver
       * speaks: 15 = write (PIS), 12 = fetch (PIF), 13 = read */
      int cause = ecode == EC_PIS ? 15 : (ecode == EC_PIF ? 12 : 13);
      uint64 badv = csr_read(LOONGARCH_CSR_BADV);
      if(resolve_user_fault(PGROUNDDOWN(badv), cause) == 0)
        goto user_epilogue;     /* page present: retry the access */
    }
    /* no VMA covers the address, the access violates it, or the
     * materialization failed: SIGSEGV. Without a handler the
     * default action terminates the group (the old direct-kill
     * path); with one, the program can fix the mapping and resume */
    {
      siginfo_t info;
      signal_info_init(SIGSEGV, &info, 1);
      thread_send_signal(t, &info);
    }
    goto user_epilogue;

  default:
    if(!from_user)
      break;                    /* kernel exception: below */
    printf("usertrap: unexpected ecode %d, era %p, badv %p\n",
           (int)ecode, tf->era, csr_read(LOONGARCH_CSR_BADV));
    list_for_each_entry(t, &p->tg.threads, threads)
      thread_setkilled(t);
    proc_setkilled(p);
    thread_exit(-1);
  }

  /* kernel exception (or kernel ecall): unrecoverable (no kernel
   * page faults on this arch -- kernel data is all DMW-mapped).
   * NOTE the QEMU 8.2 quirk (b10-6b): an MMIO access some region
   * REJECTS (an empty platform-bus slot, a bad access size) raises
   * ADEM with BADV=0 -- "rejected read", not a bad address. */
  printf("\nunexpected kernel exception, halting\n");
  printf("era/estat/badv:\n");
  {
    uint64 v[3] = { tf->era, estat, csr_read(LOONGARCH_CSR_BADV) };
    for(int i = 0; i < 3; i++) {
      print_hex(v[i]);
      uartputc_sync('\n');
    }
    printf("ra %p tp %p sp %p fp %p gpr24 %p gpr25 %p\n",
           tf->gpr[1], tf->gpr[2], tf->gpr[3], tf->gpr[22],
           tf->gpr[24], tf->gpr[25]);
    printf("pid %d tid %d cpuid %d\n", p->pid, t->tid, cpuid());
  }
  for(;;)
    __asm__ volatile("idle 0");

  /* thread_exit never returns; this only silences the p/t-unused
   * warning on the goto paths */
user_epilogue:
  if(thread_killed(t) || proc_killed(p))
    thread_exit(0);

  signal_handle(t, 0, NULL);   /* the SIGRETURN trampoline mapping
                                 * comes with the signals batch;
                                 * default actions (term/ignore)
                                 * already work, handler resume does
                                 * not */
  if(thread_killed(t) || proc_killed(p))
    thread_exit(-1);

  usertrapret();
}
