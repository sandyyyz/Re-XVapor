/* arch/loongarch/fw.c: the arch-operations API declared in
 * include/arch.h.
 *
 * Poweroff/reset go through the ACPI GED (Generic Event Device)
 * register block on the QEMU virt machine: MMIO 0x100e0000 is the
 * 4-byte event-select, +0x4 the 24-byte mem-hotplug window, so the
 * 3 byte-sized control regs live at 0x100e001c:
 *   +0 SLEEP_CTL: write 0x34 = SLP_EN(bit5) | SLP_TYP=5 (S5) --
 *      hw/acpi/generic_event_device.c ged_regs_write ->
 *      qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN)
 *   +2 RESET: write 0x42 (ACPI_GED_RESET_VALUE) -> guest reset.
 * Accesses go through KERNEL_VA (the DMW1 tag), the same style as
 * the virtio-pci BARs in arch/loongarch/pci.c. */
#include "types.h"
#include "arch.h"
#include "memlayout.h"    /* KERNEL_VA: MMIO goes out the DMW1 tag */

#define GED_REGS_BASE   0x100e001cUL
#define GED_SLEEP_CTL   KERNEL_VA(GED_REGS_BASE + 0)   /* byte: SLP_EN|SLP_TYP */
#define GED_RESET       KERNEL_VA(GED_REGS_BASE + 2)   /* byte: 0x42 resets */

void
arch_shutdown(int code)
{
    (void)code;
    *(volatile uint8_t *)GED_SLEEP_CTL = 0x34;
    /* the write is a request: QEMU shuts the machine down
     * asynchronously; idle until it does */
    for(;;)
        __asm__ volatile("idle 0");
}

void
arch_reboot(void)
{
    *(volatile uint8_t *)GED_RESET = 0x42;
    for(;;)
        __asm__ volatile("idle 0");
}

void
arch_tlb_flush_all(void)
{
    extern void invtlb_all(void);   /* trap.c */
    invtlb_all();
}

void
arch_ipi_cpu(int cpu)
{
    /* IOCSR_IPI_SEND: bits [31:16] target cpu, [4:0] vector --
     * raises TLB_IPI_VECTOR's bit on that cpu's CORE_STATUS, which
     * delivers as ESTAT IS bit 12 (arch/loongarch.h) */
    iocsr_write32(IOCSR_IPI_SEND,
                  ((uint32)cpu << 16) | TLB_IPI_VECTOR);
}

int
arch_ram_bank(int i, uint64 *start, uint64 *end)
{
    /* bank 0 is the high RAM region above the 256M low window:
     * see HIGHMEM_BASE in arch/loongarch.h. There is no bank 1. */
    if(i != 0)
        return 0;
    *start = HIGHMEM_BASE;
    *end = HIGHMEM_TOP;
    return 1;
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
