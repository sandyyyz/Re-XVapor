#include "debug.h"
#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "thread.h"
#include "riscv.h"
#include "vm.h"
#include "mmap.h"
#include "signal.h"
#include "sbi.h"

struct spinlock tickslock, timeout_lock;
uint ticks = 0;
extern volatile int boot_hart;
uint get_ticksnow(void) {
  uint t;
  acquire(&tickslock);
  t = ticks;
  release(&tickslock);
  return t;
}

extern char trampoline[], uservec[], userret[];
extern char debug_uservec[];
// in kernelvec.S, calls kerneltrap().
void kernelvec();

extern int devintr();

void
trapinit(void)
{
  initlock(&tickslock, "time");
  initlock(&timeout_lock, "timeout");
  ppollinit();

}

// set up to take exceptions and traps while in the kernel.
void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
}

/* Kill the whole thread group on an unrecoverable user fault: a bad
 * address (NULL/wild deref, stack overflow into the guard page), a
 * permission violation, or OOM while servicing the fault. Used to be
 * panic("usertrap: page fault") -- i.e. ANY userspace segfault took
 * down the kernel. Call WITHOUT p->mm.lock held. */
static void
pgfault_kill(struct proc *p, const char *why)
{
  struct tcb *t;
  printf("user fault: pid %d killed (%s at %p)\n", p->pid, why, r_stval());
  list_for_each_entry(t, &p->tg.threads, threads) {
    thread_setkilled(t);
  }
  proc_setkilled(p);
  thread_exit(-1);
}

/* Deliver SIGSEGV for a user page fault. With no handler installed
 * the default action terminates the group (the same net effect the
 * old pgfault_kill had); with a handler installed the program can
 * fix the mapping and resume from the faulting instruction (lmbench
 * lat_sig prot mprotects its page back from the handler). Call
 * WITHOUT p->mm.lock held. */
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
int
resolve_user_fault(uint64 va, int cause)
{
  struct vma_struct *vma;
  struct proc *p = myproc();

  acquire(&p->mm.lock);
  if(!(vma = find_vma(p, va))) {
    release(&p->mm.lock);
    return -1;
  }
  /* access-type check against the VMA's permissions: a permission
   * violation (write to a read-only mapping, any access to
   * PROT_NONE) must not try to map the page (mappages would panic
   * "remap" on the already-mapped page): deliver SIGSEGV (SEGV_ACCERR)
   * instead -- the default action kills the group, a handler may
   * mprotect the mapping and resume */
  if((cause == 15 && !(vma->prot & PROT_WRITE)) ||
     (cause == 13 && !(vma->prot & PROT_READ)) ||
     (cause == 12 && !(vma->prot & PROT_EXEC))) {
    release(&p->mm.lock);
    return -1;
  }
  /* page already present + access allowed by the VMA: a permission
   * fault on a mapped page (PTE disagrees with the VMA, e.g. after
   * mprotect) -- only a signal is a safe answer */
  {
    pte_t *pte = walk(p->mm.pagetable, va, 0);
    if(pte != 0 && (*pte & PTE_V)) {
      release(&p->mm.lock);
      return -1;
    }
  }
  /* shared anonymous mapping with a dropped PTE (e.g. mprotect
   * PERM_DROP): remap the shmem's page for this offset -- a fresh
   * zero page would break the sharing */
  if(vma->type == VMA_SHMEM && vma->shmem) {
    uint64 idx = (va - vma->vm_start) / PGSIZE;
    if(idx < vma->shmem->npages) {
      if(mappages(p->mm.pagetable, va, PGSIZE,
                  (uint64)shmem_page(vma->shmem, idx),
                  PROT2PTE_FLAGS(vma->prot) | PTE_U) < 0) {
        release(&p->mm.lock);
        pgfault_kill(p, "shmem remap failed");
      }
      release(&p->mm.lock);
      return 0;
    }
  }
  char* mem;
  if(!(mem = kzalloc())) {
    release(&p->mm.lock);
    pgfault_kill(p, "out of memory");
  }
  /* map with the VMA's protection only: the old code OR-ed PTE_X into
   * every page (W^X violation: PROT_READ|PROT_WRITE mappings became
   * executable) */
  int perm = PROT2PTE_FLAGS(vma->prot) | PTE_U;
  struct file* fp = vma->file;
  uint64 fileoff = vma->offset + (va - vma->vm_start); /* was just
      va - vm_start, ignoring vma->offset: any non-zero-offset file
      mapping read the wrong bytes */
  int is_file = (vma->type == VMA_FILE) && fp != NULL;
  if (is_file) {
    /* pin the file: fp is used after releasing mm.lock, racing with
     * a concurrent munmap that would otherwise drop the last ref */
    filedup(fp);
  }
  if(mappages(p->mm.pagetable, va, PGSIZE, (uint64)mem, perm) != 0) {
    release(&p->mm.lock);
    kfree(mem);
    pgfault_kill(p, "mappages failed");
  }
  release(&p->mm.lock);
  if(!is_file) {
    // anonymous vma, just return
    return 0;
  }
  size_t rcnt = 0;
  if(fp->fops->read(fp, 1, va, fileoff, PGSIZE, &rcnt) != 0) {
    fileclose(fp, 0);
    pgfault_kill(p, "file read failed");
  }
  fileclose(fp, 0);
  // release(&p->mm.lock);
  return 0;
}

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
  uint64 satp = MAKE_SATP(p->mm.pagetable);

  // write tidx to sscratch for uservec in the future 
  // w_sscratch(t->tidx);

  // jump to userret in trampoline.S at the top of memory, which 
  // switches to the user page table, restores user registers,
  // and switches to user mode with sret.
  // 定位到userret (trampoline.s)
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  
  ((void (*)(uint64, uint64))trampoline_userret)(satp, THREAD_TRAPFRAME(t->tidx));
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

void
clockintr()
{
  uint now;

  acquire(&tickslock);
  ticks++;
  now = ticks;
  thread_wakeup_chan(&ticks);
  // if(ticks % TICKS_PER_SECOND == 0) {
  //   Warn("ticks %d", ticks);
  // }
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
    } else if(irq == VIRTIO0_IRQ){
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
      set_next_trigger();

      return 2;
  } else if(scause == 12 || scause == 13 || scause == 15) {
    // instruction / read / write page fault
    return 3;
  }
  else {
    return 0;
  }
}

