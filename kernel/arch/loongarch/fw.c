/* arch/loongarch/fw.c: the arch-operations API declared in
 * include/arch.h. Powering off needs the 7A1000 PM controller (or
 * QEMU's acpi Ged); until b10-6 wires it up these halt instead. */
#include "types.h"
#include "arch.h"

void
arch_shutdown(int code)
{
    (void)code;
    for(;;)
        __asm__ volatile("idle 0");
}

void
arch_reboot(void)
{
    for(;;)
        __asm__ volatile("idle 0");
}

int
arch_hart_status(uint64 hart)
{
    /* single-hart bring-up: hart 0 is the boot hart and running */
    return hart == 0 ? ARCH_HART_STARTED : ARCH_HART_UNKNOWN;
}

int
arch_hart_start(uint64 hart, uint64 entry)
{
    /* secondary-hart mailboxes come with the SMP batch */
    (void)hart;
    (void)entry;
    return -1;
}

void
arch_timer_setnext(void)
{
    /* the constant timer is periodic (TCFG_PERIOD) and re-arms
     * itself; nothing to do on tick */
}

int
arch_virtio_disk_expected(void)
{
  /* Always 0 on this board, and for a structural reason: QEMU's
   * loongarch virt never lets a virtio-mmio transport attach to the
   * 0x16000000 platform bus (sysbus devices are not user-creatable;
   * verified against the 8.2 and 9.2 machine code -- docs/FIXES.md
   * b10-7). Storage on this machine is PCI (gpex host at 0x20000000
   * ECAM): the virtio-pci transport batch replaces this probe
   * there. Meanwhile the empty slot REJECTS reads (ADEM), so no
   * probing. */
  return 0;
}
