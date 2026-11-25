/* arch/riscv/fw.c: the arch-operations API declared in include/arch.h,
 * implemented over the SBI firmware interface (sbi.h -- riscv-only
 * since b10-5a; the generic tree no longer sees SBI). */
#include "types.h"
#include "arch.h"
#include "sbi.h"
#include "timer.h"

void
arch_shutdown(int code)
{
    sbi_shutdown(code);
}

void
arch_reboot(void)
{
    sbi_call(SBI_EXT_SRST, SBI_EXT_SRST_RESET,
             SBI_SRST_RESET_TYPE_COLD_REBOOT, 0, 0, 0, 0, 0);
}

int
arch_hart_status(uint64 hart)
{
    int r = sbi_hart_get_status(hart);
    /* sbi_hart_get_status returns SBI HSM states on success and a
     * negative SBI error otherwise; both map 1:1 onto ARCH_HART_* */
    return r;
}

int
arch_hart_start(uint64 hart, uint64 entry)
{
    return sbi_hart_start(hart, entry, 0);
}

void
arch_timer_setnext(void)
{
    /* formerly the set_next_trigger() inline in sbi.h */
    sbi_set_timer(r_time() + INTERVAL);
}

int
arch_virtio_disk_expected(void)
{
  return 1;   /* unassigned MMIO reads return 0: the probe is safe */
}
