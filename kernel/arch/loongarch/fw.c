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
  /* b10-6b: no virtio device yet. Reads into the empty platform-bus
   * slot at 0x16000000 are REJECTED by QEMU 8.2 (they raise ADEM
   * instead of returning 0), so probing would crash the boot --
   * see docs/FIXES.md b10-6b. Flips to 1 in the block-device batch,
   * together with the extioi IRQ wiring. */
  return 0;
}
