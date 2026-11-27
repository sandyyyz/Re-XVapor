#include "types.h"
#include "param.h"
#include "arch.h"
#include "defs.h"
#include "thread.h"
#include "sched.h"
#include "vfs.h"
#include "ext4fs.h"
#include "uname.h"
#include "futex.h"
#include "trap.h"
#include "arch.h"
#include "proc.h"

extern struct utsname g_uts;
volatile static int started = 0;
/* loongarch: QEMU's direct-kernel boot releases EVERY cpu from the
 * ELF entry at once (no SBI-HSM style hart start); the secondary
 * cores park in entry.S on this flag until the primary finished
 * bring-up. It lives in .data, NOT .bss: secondaries poll it while
 * the primary is still clearing .bss (and .data is loaded from the
 * ELF image, so it is 0 from the start, deterministically). */
__attribute__((section(".data"))) volatile int smp_go = 0;
volatile int boot_hart = -1;
extern char __bss_start, __bss_end; // 引用链接器脚本中定义的符号
extern void _entry();
// start() jumps here in supervisor mode on all CPUs.

static void initfss() {
  init_vfs_mtable(); // init vfs mount table

  if(init_ext4fs() < 0) {
    panic("ext4fs_init failed");
  }
  install_rootfs(); 
}
void clear_bss_section(void)
{
    char *bss = &__bss_start;
    char *bss_end = &__bss_end;

    while (bss < bss_end)
    {
        *bss++ = 0;
    }
}
#ifdef __START_HARTS
static void start_harts()
{
    for (int i = 0; i < NCPU; i++)
    {
        if (arch_hart_status(i) == ARCH_HART_STOPPED)
        {
            arch_hart_start(i, (uint64)_entry);
        } else {
          // printf("hart %d status %d\n", i, sbi_hart_get_status(i));
        }
    }
}
#endif
void
main()
{
   if(boot_hart == -1){
    boot_hart = cpuid();
    clear_bss_section();
    consoleinit();
    printfinit();
    printf("\n");
    printf("reXvapor kernel is booting\n");
    printf("\n");
    kinit();         // physical page allocator
    kvminit();       // create kernel page table
    kvminithart();   // turn on paging

    procinit();      // process table
    tcb_init();
    timeinit();     // ticks/timeout locks (kernel/time.c)
    ppollinit();    // poll subsystem

    INIT_UTS(g_uts); // initialize utsname structur
    futex_hash_init(); // init futex hash table
    trapinit();      // trap vectorsr
    trapinithart();  // install kernel trap vector
    plicinit();      // set up interrupt controller
    plicinithart();  // ask PLIC for device interrupts
    cpus[cpuid()].online = 1;  /* shootdown-eligible (b24) */
    binit();         // buffer cache    fileinit();      // file table
    initfss();      // init all filesystems
    virtio_disk_init(0); // emulated hard disk (root disk, unit 0)
    /* extra disks (unit 1+) come up on demand from mount(2) --
     * sys_mount inits the unit before registering it with ext4 */
    userinit();      // first user process
    __sync_synchronize();
    started = 1;
    printf("hart %d started\n", cpuid());
#ifdef __START_HARTS
    start_harts();
#endif
    __sync_synchronize();
    smp_go = 1;   /* release the parked secondary cores */
    // panic("test");
  } else {
    while(started == 0)
      ;
    __sync_synchronize();
    printf("hart %d starting\n", cpuid());
    kvminithart();    // turn on paging
    trapinithart();   // install kernel trap vector
    plicinithart();   // ask PLIC for device interrupts
    cpus[cpuid()].online = 1;  /* shootdown-eligible (b24) */
  }
  arch_timer_setnext();

  thread_scheduler();        
}

