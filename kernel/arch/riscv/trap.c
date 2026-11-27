#include "debug.h"
#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "arch.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "thread.h"
#include "arch.h"
#include "vm.h"
#include "mmap.h"
#include "trap.h"
#include "signal.h"

/* ticks/tickslock/clockintr moved to kernel/time.c (b10-6) */

/* hardware ASID width: Sv39 satp defines a 9-bit ASID field (16 in
 * Sv48/Sv57; 9 is the safe common denominator -- mm_alloc_asid
 * sizes the pool from this) */
int
arch_asid_bits(void)
{
  return SATP_ASID_BITS;
}
extern volatile int boot_hart;

extern char trampoline[], uservec[], userret[];
extern char debug_uservec[];
// in kernelvec.S, calls kerneltrap().
void kernelvec();

extern int devintr();

void
trapinit(void)
{
  /* ticks/timeout locks live in time.c (timeinit, called from main);
   * ppollinit moved to main with them -- trapinit is now a no-op,
   * kept for the arch contract */
}

// set up to take exceptions and traps while in the kernel.
void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
}

/* Deliver SIGSEGV for a user page fault. With no handler installed
 * the default action terminates the group (the same net effect the
 * old pgfault_kill had); with a handler installed the program can
 * fix the mapping and resume from the faulting instruction (lmbench
 * lat_sig prot mprotects its page back from the handler). Call
 * WITHOUT p->mm->lock held. */
static void
pgfault_signal(void)
{
  siginfo_t info;
  signal_info_init(SIGSEGV, &info, 1);
  /* current thread is RUNNING: no lock held, no wakeup needed */
  thread_send_signal(mythread(), &info);
}

/* Materialize the page for a user address on behalf of a KERNEL
 * copy (copyout/copyin hitting a lazily-mapped page: user code that
 * never touched its valloc/malloc buffer before handing it to
 * read()/recvfrom()/sendto()). cause: 13 = read, 15 = write (the
 * scause encoding). Returns 0 if the page is now present, -1 if no
 * VMA covers va or the access violates it (callers turn that into
 * EFAULT, the trap path into SIGSEGV). */
/* trap-path page fault: resolve, or SIGSEGV */
static void pgfault_handler() {
  if (resolve_user_fault(PGROUNDDOWN(r_stval()), r_scause()) < 0)
    pgfault_signal();
}

// trampoline已经换栈和页表
//
// handle an interrupt, exception, or system call from user space.
// called from trampoline.S
//
void
usertrap(void)
{
  int which_dev = 0;
// check SPP bit in sstatus
  if((r_sstatus() & SSTATUS_SPP) != 0) {
    printf("\nprocess %d, thread %d\n", myproc()->pid, mythread()->tid);
    printf("sepc=%p stval=%p\n", r_sepc(), r_stval());
    printf("sstatus : 0x%x\n",r_sstatus());
    printf("scause: 0x%x\n", r_scause());
    panic("usertrap: not from user mode");
  }

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);

  struct proc *p = myproc();
  // change to thread 
  struct tcb *t = mythread();
  
  // save user program counter.
  // p->trapframe->epc = r_sepc();
  t->trapframe->epc = r_sepc();
  
  if(r_scause() == 8){
    // system call

    if(thread_killed(t))
      thread_exit(-1);

    // sepc points to the ecall instruction,
    // but we want to return to the next instruction.
    // p->trapframe->epc += 4;
    t->trapframe->epc += 4;

    // an interrupt will change sepc, scause, and sstatus,
    // so enable only now that we're done with those registers.
    intr_on();

    syscall();
  } else if((which_dev = devintr()) != 0){

    if(which_dev == 3) {
      // read/write pagefault,maybe mmap cause
      // printf("thread %d usertrap: page fault at %p\n", t->tid, r_stval());
      pgfault_handler();
    }
  } else {
    // devintr unrecognized
#ifdef __SHOW_UNEXPECTED_UTRAP
    printf("usertrap(): unexpected scause %p pid=%d\n", r_scause(), p->pid);
    printf("            sepc=%p stval=%p\n", r_sepc(), r_stval());
#endif
    // panic("unexpected usertrap");
    list_for_each_entry(t, &p->tg.threads, threads) {
      thread_setkilled(t);
    }
    proc_setkilled(p);
    thread_exit(-1);
  }

  if(thread_killed(t) || proc_killed(p))
    // exit all threads of the process's thread group,
    // and then exit the process
    // every thread will go here
    thread_exit(0);
    // thread_exit(-1);
    
  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2) {
    p->utime++;
    itimer_cpu_tick(p, 1); /* ITIMER_VIRTUAL/PROF on user-mode ticks */
    thread_yield();
  }

  signal_handle(t, 0, NULL); // handle the signal, if any
  /* a delivered signal's default action may have just marked the
   * group dead (SIGSEGV/SIGFPE/... terminate): honor it here, or the
   * faulting instruction would re-execute and fault forever. Exit
   * with a nonzero status: waiters must not see a clean exit. */
  if(thread_killed(t) || proc_killed(p))
    thread_exit(-1);
  // each of the syscall, interrupt, exceptions from userspace will return from here
  // because we have set the t->tramframe->kernel_trap = (uint64)usertrap
  // and set the stvec to uservec before returned to userspace last time
  // next time's trap: uservec->usertrap->usertrapret->userret 
  usertrapret();
}

int inline dodebug() { return 0;}

//
// return to user space
//

void
usertrapret(void)
{
  struct proc *p = myproc();
  struct tcb *t = mythread();
  // we're about to switch the destination of traps from
  // kerneltrap() to usertrap(), so turn off interrupts until
  // we're back in user space, where usertrap() is correct.
  intr_off();

  // send syscalls, interrupts, and exceptions to uservec in trampoline.S
  uint64 trampoline_uservec = TRAMPOLINE + (uservec - trampoline);
  // uint64 trampoline_debug_uservec = TRAMPOLINE + (debug_uservec - trampoline);

  // if(t->tid != 1) {
    w_stvec(trampoline_uservec);
  t->trapframe->kernel_satp = r_satp();         // kernel page table
  t->trapframe->kernel_sp = t->kstack + KSTACK_PAGE * PGSIZE; // thread's kernel stack
  t->trapframe->kernel_trap = (uint64)usertrap;
  t->trapframe->kernel_hartid = r_tp(); // hartid for cpuid()

  // set up the registers that trampoline.S's sret will use
  // to get to user space.
  
  // set S Previous Privilege mode to User.
  unsigned long x = r_sstatus();
  x &= ~SSTATUS_SPP; // clear SPP to 0 for user mode
  x |= SSTATUS_SPIE; // enable interrupts in user mode
  x |= SSTATUS_SUM; // enable user memory access
  w_sstatus(x);

  // set S Exception Program Counter to the saved user pc.
  // w_sepc(p->trapframe->epc);
  w_sepc(t->trapframe->epc);

  // tell trampoline.S the user page table to switch to.
  // because the threads shared the same pagetable
  // b17: satp carries the mm's ASID. The trampoline SKIPS the satp
  // write (and its implicit full TLB flush) when the value is
  // unchanged -- entries of this address space survive syscalls.
  // But when this cpu's view of the mm is stale (the mm changed
  // under a different cpu's hands: unmap/mprotect bumped tlb_gen,
  // or the process migrated and this cpu last flushed for someone
  // else), the trampoline will skip the flush exactly when we need
  // one -- flush here instead (same scheme as loongarch's
  // usertrapret, b16/b17).
  /* the mm's per-cpu flush bookkeeping (see the comment above) */
  {
    static uint64 last_mmid[NCPU], last_gen[NCPU];
    int cid = cpuid();
    uint64 satp = MAKE_ASID_SATP(p->mm->pagetable, p->mm->asid);
    if(last_mmid[cid] != p->mm->mmid || last_gen[cid] != p->mm->tlb_gen) {
      if(r_satp() == satp)
        sfence_vma();      /* same table, stale PTEs underneath */
      /* else: the trampoline's csrw satp + sfence flushes */
      last_mmid[cid] = p->mm->mmid;
      last_gen[cid] = p->mm->tlb_gen;
    }

    // jump to userret in trampoline.S at the top of memory, which 
    // switches to the user page table, restores user registers,
    // and switches to user mode with sret.
    uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
    ((void (*)(uint64, uint64))trampoline_userret)(satp, THREAD_TRAPFRAME(t->tidx));
  }
}

// interrupts and exceptions from kernel code go here via kernelvec,
// on whatever the current kernel stack is.
void 
kerneltrap()
{
  int which_dev = 0;
  uint64 sepc = r_sepc();
  uint64 sstatus = r_sstatus();
  uint64 scause = r_scause();
  

  // struct proc *p = myproc();


  if((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  if(intr_get() != 0)
    panic("kerneltrap: interrupts enabled");

  if((which_dev = devintr()) == 0){
    printf("unknow devintr()\n");
    printf("scause %p\n", scause);
    printf("sepc=%p stval=%p\n", r_sepc(), r_stval());
    printf("t->kstack=%p\n", mythread()->kstack);
    panic("kerneltrap");
  }

  // give up the CPU if this is a timer interrupt.
  // and if there is a thread running on cpu
  if(which_dev == 2 && mythread() != 0 && mythread()->state == TCB_RUNNING) {
    myproc()->ktime++;
    itimer_cpu_tick(myproc(), 0); /* ITIMER_PROF on kernel-mode ticks */
    thread_yield();
  }

  if(which_dev == 3) {
    // read/write page fault
    printf("thread %d kerneltrap: page fault at %p\n", mythread()->tid, r_stval());
    printf("sepc=%p stval=%p\n", r_sepc(), r_stval());
    printf("scause=%p\n", r_scause());
    printf("sstatus=%p\n", r_sstatus());
    printf("satp=%p\n", r_satp());
    printf("t->kstack=%p\n", mythread()->kstack);
    panic("kerneltrap: page fault");
  }

  // the yield() may have caused some traps to occur,
  // so restore trap registers for use by kernelvec.S's sepc instruction.
  w_sepc(sepc);
  w_sstatus(sstatus);
}

// check if it's an external interrupt or software interrupt,
// and handle it.
// returns 2 if timer interrupt,
// 1 if other device,
// 0 if not recognized.
int
devintr()
{
  uint64 scause = r_scause();

  if((scause & 0x8000000000000000L) &&
     (scause & 0xff) == 9){
    // this is a supervisor external interrupt, via PLIC.

    // irq indicates which device interrupted.
    int irq = plic_claim();

    if(irq == UART0_IRQ){
      uartintr();
    } else if(irq >= VIRTIO0_IRQ && irq < VIRTIO0_IRQ + 8){
      /* any virtio-mmio slot's line (the mount batch's extra disks
       * claim the following plic sources); virtio_disk_intr walks
       * every unit's used ring, so the exact line does not matter */
      virtio_disk_intr();
    } else if(irq){
      printf("unexpected interrupt irq=%d\n", irq);
    }

    // the PLIC allows each device to raise at most one
    // interrupt at a time; tell the PLIC the device is
    // now allowed to interrupt again.
    if(irq)
      plic_complete(irq);

    return 1;
  } else if (scause == 0x8000000000000005L) {
      // timer interrupt
      /* only the boot hart advances the global tick and runs the
       * timeout wakeups; every hart still re-arms its own timer
       * below, and threads sleeping on any hart are woken from the
       * global sleep list by the boot hart's clockintr */
      if (cpuid() == boot_hart)
      {
          clockintr();
      }

      // acknowledge the software interrupt by clearing
      // the STIP bit in sip.
      w_sip(r_sip() & ~(1 << 5)); /* was ~1<<5: cleared SSIP too */
      arch_timer_setnext();

      return 2;
  } else if(scause == 0x8000000000000001L) {
      /* supervisor software interrupt: the TLB shootdown IPI
       * (kernel/mm/shootdown.c). Clear SSIP FIRST -- a shootdown
       * arriving after this lands as a fresh interrupt, and the
       * flush+ack below covers everything already counted. */
      w_sip(r_sip() & ~(1 << 1));
      tlb_ipi_intr();
      return 1;
  } else if(scause == 12 || scause == 13 || scause == 15) {
    // instruction / read / write page fault
    return 3;
  }
  else {
    return 0;
  }
}

