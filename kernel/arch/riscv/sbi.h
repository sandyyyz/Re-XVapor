#ifndef __SBI_H
#define __SBI_H

#include "types.h"
#include "arch/riscv.h"
#include "timer.h"

/* SBI Extension IDs */
#define SBI_EXT_0_1_SET_TIMER 0x0
#define SBI_EXT_0_1_CONSOLE_PUTCHAR 0x1
#define SBI_EXT_0_1_CONSOLE_GETCHAR 0x2
#define SBI_EXT_0_1_CLEAR_IPI 0x3
#define SBI_EXT_0_1_SEND_IPI 0x4
#define SBI_EXT_0_1_REMOTE_FENCE_I 0x5
#define SBI_EXT_0_1_REMOTE_SFENCE_VMA 0x6
#define SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID 0x7
#define SBI_EXT_0_1_SHUTDOWN 0x8
#define SBI_EXT_BASE 0x10
#define SBI_EXT_TIME 0x54494D45
#define SBI_EXT_IPI 0x735049
#define SBI_EXT_RFENCE 0x52464E43
#define SBI_EXT_HSM 0x48534D
#define SBI_EXT_SRST 0x53525354
#define SBI_EXT_PMU 0x504D55
#define SBI_EXT_DBCN 0x4442434E
#define SBI_EXT_SUSP 0x53555350
#define SBI_EXT_CPPC 0x43505043

/* SBI function IDs for BASE extension*/
#define SBI_EXT_BASE_GET_SPEC_VERSION 0x0
#define SBI_EXT_BASE_GET_IMP_ID 0x1
#define SBI_EXT_BASE_GET_IMP_VERSION 0x2
#define SBI_EXT_BASE_PROBE_EXT 0x3
#define SBI_EXT_BASE_GET_MVENDORID 0x4
#define SBI_EXT_BASE_GET_MARCHID 0x5
#define SBI_EXT_BASE_GET_MIMPID 0x6

/* SBI function IDs for TIME extension*/
#define SBI_EXT_TIME_SET_TIMER 0x0

/* SBI function IDs for IPI extension*/
#define SBI_EXT_IPI_SEND_IPI 0x0

/* SBI function IDs for RFENCE extension*/
#define SBI_EXT_RFENCE_REMOTE_FENCE_I 0x0
#define SBI_EXT_RFENCE_REMOTE_SFENCE_VMA 0x1
#define SBI_EXT_RFENCE_REMOTE_SFENCE_VMA_ASID 0x2
#define SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA_VMID 0x3
#define SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA 0x4
#define SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA_ASID 0x5
#define SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA 0x6

/* SBI function IDs for HSM extension */
#define SBI_EXT_HSM_HART_START 0x0
#define SBI_EXT_HSM_HART_STOP 0x1
#define SBI_EXT_HSM_HART_GET_STATUS 0x2
#define SBI_EXT_HSM_HART_SUSPEND 0x3

#define SBI_HSM_STATE_STARTED 0x0
#define SBI_HSM_STATE_STOPPED 0x1
#define SBI_HSM_STATE_START_PENDING 0x2
#define SBI_HSM_STATE_STOP_PENDING 0x3
#define SBI_HSM_STATE_SUSPENDED 0x4
#define SBI_HSM_STATE_SUSPEND_PENDING 0x5
#define SBI_HSM_STATE_RESUME_PENDING 0x6

#define SBI_HSM_SUSP_BASE_MASK 0x7fffffff
#define SBI_HSM_SUSP_NON_RET_BIT 0x80000000
#define SBI_HSM_SUSP_PLAT_BASE 0x10000000

#define SBI_HSM_SUSPEND_RET_DEFAULT 0x00000000
#define SBI_HSM_SUSPEND_RET_PLATFORM SBI_HSM_SUSP_PLAT_BASE
#define SBI_HSM_SUSPEND_RET_LAST SBI_HSM_SUSP_BASE_MASK
#define SBI_HSM_SUSPEND_NON_RET_DEFAULT SBI_HSM_SUSP_NON_RET_BIT
#define SBI_HSM_SUSPEND_NON_RET_PLATFORM (SBI_HSM_SUSP_NON_RET_BIT | SBI_HSM_SUSP_PLAT_BASE)
#define SBI_HSM_SUSPEND_NON_RET_LAST (SBI_HSM_SUSP_NON_RET_BIT | SBI_HSM_SUSP_BASE_MASK)

/* SBI function IDs for SRST extension */
#define SBI_EXT_SRST_RESET 0x0

#define SBI_SRST_RESET_TYPE_SHUTDOWN 0x0
#define SBI_SRST_RESET_TYPE_COLD_REBOOT 0x1
#define SBI_SRST_RESET_TYPE_WARM_REBOOT 0x2
#define SBI_SRST_RESET_TYPE_LAST SBI_SRST_RESET_TYPE_WARM_REBOOT

#define SBI_SRST_RESET_REASON_NONE 0x0
#define SBI_SRST_RESET_REASON_SYSFAIL 0x1

/* SBI function IDs for PMU extension */
#define SBI_EXT_PMU_NUM_COUNTERS 0x0
#define SBI_EXT_PMU_COUNTER_GET_INFO 0x1
#define SBI_EXT_PMU_COUNTER_CFG_MATCH 0x2
#define SBI_EXT_PMU_COUNTER_START 0x3
#define SBI_EXT_PMU_COUNTER_STOP 0x4
#define SBI_EXT_PMU_COUNTER_FW_READ 0x5
#define SBI_EXT_PMU_COUNTER_FW_READ_HI 0x6
#define SBI_EXT_PMU_SNAPSHOT_SET_SHMEM 0x7

/** General pmu event codes specified in SBI PMU extension */
#define SBI_PMU_HW_NO_EVENT 0
#define SBI_PMU_HW_CPU_CYCLES 1
#define SBI_PMU_HW_INSTRUCTIONS 2
#define SBI_PMU_HW_CACHE_REFERENCES 3
#define SBI_PMU_HW_CACHE_MISSES 4
#define SBI_PMU_HW_BRANCH_INSTRUCTIONS 5
#define SBI_PMU_HW_BRANCH_MISSES 6
#define SBI_PMU_HW_BUS_CYCLES 7
#define SBI_PMU_HW_STALLED_CYCLES_FRONTEND8
#define SBI_PMU_HW_STALLED_CYCLES_BACKEND9
#define SBI_PMU_HW_REF_CPU_CYCLES 10

#define SBI_PMU_HW_GENERAL_MAX 11

/**
 * Generalized hardware cache events:
 *
 *       { L1-D, L1-I, LLC, ITLB, DTLB, BPU, NODE } x
 *       { read, write, prefetch } x
 *       { accesses, misses }
 */
#define SBI_PMU_HW_CACHE_L1D 0
#define SBI_PMU_HW_CACHE_L1I 1
#define SBI_PMU_HW_CACHE_LL 2
#define SBI_PMU_HW_CACHE_DTLB 3
#define SBI_PMU_HW_CACHE_ITLB 4
#define SBI_PMU_HW_CACHE_BPU 5
#define SBI_PMU_HW_CACHE_NODE 6

#define SBI_PMU_HW_CACHE_MAX 7

#define SBI_PMU_HW_CACHE_OP_READ 0
#define SBI_PMU_HW_CACHE_OP_WRITE 1
#define SBI_PMU_HW_CACHE_OP_PREFETCH 2

#define SBI_PMU_HW_CACHE_OP_MAX3

#define SBI_PMU_HW_CACHE_RESULT_ACCESS 0
#define SBI_PMU_HW_CACHE_RESULT_MISS 1

#define SBI_PMU_HW_CACHE_RESULT_MAX 2

/**
 * Special "firmware" events provided by the OpenSBI, even if the hardware
 * does not support performance events. These events are encoded as a raw
 * event type in Linux kernel perf framework.
 */
#define SBI_PMU_FW_MISALIGNED_LOAD 0
#define SBI_PMU_FW_MISALIGNED_STORE 1
#define SBI_PMU_FW_ACCESS_LOAD 2
#define SBI_PMU_FW_ACCESS_STORE 3
#define SBI_PMU_FW_ILLEGAL_INSN 4
#define SBI_PMU_FW_SET_TIMER 5
#define SBI_PMU_FW_IPI_SENT 6
#define SBI_PMU_FW_IPI_RECVD 7
#define SBI_PMU_FW_FENCE_I_SENT 8
#define SBI_PMU_FW_FENCE_I_RECVD 9
#define SBI_PMU_FW_SFENCE_VMA_SENT 10
#define SBI_PMU_FW_SFENCE_VMA_RCVD 11
#define SBI_PMU_FW_SFENCE_VMA_ASID_SENT 12
#define SBI_PMU_FW_SFENCE_VMA_ASID_RCVD 13

#define SBI_PMU_FW_HFENCE_GVMA_SENT 14
#define SBI_PMU_FW_HFENCE_GVMA_RCVD 15
#define SBI_PMU_FW_HFENCE_GVMA_VMID_SENT 16
#define SBI_PMU_FW_HFENCE_GVMA_VMID_RCVD 17

#define SBI_PMU_FW_HFENCE_VVMA_SENT 18
#define SBI_PMU_FW_HFENCE_VVMA_RCVD 19
#define SBI_PMU_FW_HFENCE_VVMA_ASID_SENT 20
#define SBI_PMU_FW_HFENCE_VVMA_ASID_RCVD 21
#define SBI_PMU_FW_MAX 22
/*
 * Event codes 22 to 255 are reserved for future use.
 * Event codes 256 to 65534 are reserved for SBI implementation
 * specific custom firmware events.
 */
#define SBI_PMU_FW_RESERVED_MAX 0xFFFE
/*
 * Event code 0xFFFF is used for platform specific firmware
 * events where the event data contains any event specific information.
 */
#define SBI_PMU_FW_PLATFORM 0xFFFF

/** SBI PMU event idx type */
#define SBI_PMU_EVENT_TYPE_HW 0x0
#define SBI_PMU_EVENT_TYPE_HW_CACHE 0x1
#define SBI_PMU_EVENT_TYPE_HW_RAW 0x2
#define SBI_PMU_EVENT_TYPE_FW 0xf
#define SBI_PMU_EVENT_TYPE_MAX 0x10

/** SBI PMU counter type */
#define SBI_PMU_CTR_TYPE_HW 0
#define SBI_PMU_CTR_TYPE_FW 1

/* Helper macros to decode event idx */
#define SBI_PMU_EVENT_IDX_MASK 0xFFFFF
#define SBI_PMU_EVENT_IDX_TYPE_OFFSET 16
#define SBI_PMU_EVENT_IDX_TYPE_MASK (0xF << SBI_PMU_EVENT_IDX_TYPE_OFFSET)
#define SBI_PMU_EVENT_IDX_CODE_MASK 0xFFFF
#define SBI_PMU_EVENT_RAW_IDX 0x20000

#define SBI_PMU_EVENT_IDX_INVALID 0xFFFFFFFF

#define SBI_PMU_EVENT_HW_CACHE_OPS_RESULT 0x1
#define SBI_PMU_EVENT_HW_CACHE_OPS_ID_MASK 0x6
#define SBI_PMU_EVENT_HW_CACHE_OPS_ID_OFFSET 1
#define SBI_PMU_EVENT_HW_CACHE_ID_MASK 0xfff8
#define SBI_PMU_EVENT_HW_CACHE_ID_OFFSET 3

/* Flags defined for config matching function */
#define SBI_PMU_CFG_FLAG_SKIP_MATCH (1 << 0)
#define SBI_PMU_CFG_FLAG_CLEAR_VALUE (1 << 1)
#define SBI_PMU_CFG_FLAG_AUTO_START (1 << 2)
#define SBI_PMU_CFG_FLAG_SET_VUINH (1 << 3)
#define SBI_PMU_CFG_FLAG_SET_VSINH (1 << 4)
#define SBI_PMU_CFG_FLAG_SET_UINH (1 << 5)
#define SBI_PMU_CFG_FLAG_SET_SINH (1 << 6)
#define SBI_PMU_CFG_FLAG_SET_MINH (1 << 7)

/* Flags defined for counter start function */
#define SBI_PMU_START_FLAG_SET_INIT_VALUE (1 << 0)
#define SBI_PMU_START_FLAG_INIT_FROM_SNAPSHOT (1 << 1)

/* Flags defined for counter stop function */
#define SBI_PMU_STOP_FLAG_RESET (1 << 0)
#define SBI_PMU_STOP_FLAG_TAKE_SNAPSHOT (1 << 1)

/* SBI function IDs for DBCN extension */
#define SBI_EXT_DBCN_CONSOLE_WRITE 0x0
#define SBI_EXT_DBCN_CONSOLE_READ 0x1
#define SBI_EXT_DBCN_CONSOLE_WRITE_BYTE 0x2

/* SBI function IDs for SUSP extension */
#define SBI_EXT_SUSP_SUSPEND 0x0

#define SBI_SUSP_SLEEP_TYPE_SUSPEND 0x0
#define SBI_SUSP_SLEEP_TYPE_LAST SBI_SUSP_SLEEP_TYPE_SUSPEND
#define SBI_SUSP_PLATFORM_SLEEP_START 0x80000000

/* SBI function IDs for CPPC extension */
#define SBI_EXT_CPPC_PROBE 0x0
#define SBI_EXT_CPPC_READ 0x1
#define SBI_EXT_CPPC_READ_HI 0x2
#define SBI_EXT_CPPC_WRITE 0x3

#define SBI_CPPC_HIGHEST_PERF 0x00000000
#define SBI_CPPC_NOMINAL_PERF 0x00000001
#define SBI_CPPC_LOW_NON_LINEAR_PERF 0x00000002
#define SBI_CPPC_LOWEST_PERF 0x00000003
#define SBI_CPPC_GUARANTEED_PERF 0x00000004
#define SBI_CPPC_DESIRED_PERF 0x00000005
#define SBI_CPPC_MIN_PERF 0x00000006
#define SBI_CPPC_MAX_PERF 0x00000007
#define SBI_CPPC_PERF_REDUC_TOLERANCE 0x00000008
#define SBI_CPPC_TIME_WINDOW 0x00000009
#define SBI_CPPC_CTR_WRAP_TIME 0x0000000A
#define SBI_CPPC_REFERENCE_CTR 0x0000000B
#define SBI_CPPC_DELIVERED_CTR 0x0000000C
#define SBI_CPPC_PERF_LIMITED 0x0000000D
#define SBI_CPPC_ENABLE 0x0000000E
#define SBI_CPPC_AUTO_SEL_ENABLE 0x0000000F
#define SBI_CPPC_AUTO_ACT_WINDOW 0x00000010
#define SBI_CPPC_ENERGY_PERF_PREFERENCE 0x00000011
#define SBI_CPPC_REFERENCE_PERF 0x00000012
#define SBI_CPPC_LOWEST_FREQ 0x00000013
#define SBI_CPPC_NOMINAL_FREQ 0x00000014
#define SBI_CPPC_ACPI_LAST SBI_CPPC_NOMINAL_FREQ
#define SBI_CPPC_TRANSITION_LATENCY 0x80000000
#define SBI_CPPC_NON_ACPI_LAST SBI_CPPC_TRANSITION_LATENCY

/* SBI base specification related macros */
#define SBI_SPEC_VERSION_MAJOR_OFFSET 24
#define SBI_SPEC_VERSION_MAJOR_MASK 0x7f
#define SBI_SPEC_VERSION_MINOR_MASK 0xffffff
#define SBI_EXT_VENDOR_START 0x09000000
#define SBI_EXT_VENDOR_END 0x09FFFFFF
#define SBI_EXT_FIRMWARE_START 0x0A000000
#define SBI_EXT_FIRMWARE_END 0x0AFFFFFF

/* SBI return error codes */
#define SBI_SUCCESS 0
#define SBI_ERR_FAILED -1
#define SBI_ERR_NOT_SUPPORTED -2
#define SBI_ERR_INVALID_PARAM -3
#define SBI_ERR_DENIED -4
#define SBI_ERR_INVALID_ADDRESS -5
#define SBI_ERR_ALREADY_AVAILABLE -6
#define SBI_ERR_ALREADY_STARTED -7
#define SBI_ERR_ALREADY_STOPPED -8
#define SBI_ERR_NO_SHMEM -9

#define SBI_LAST_ERR SBI_ERR_NO_SHMEM

static inline uint64
sbi_legacy_call(uint64 eid, uint64 arg0, uint64 arg1, uint64 arg2, uint64 arg3)
{
    register uint64 a0 asm("a0") = arg0;
    register uint64 a1 asm("a1") = arg1;
    register uint64 a2 asm("a2") = arg2;
    register uint64 a3 asm("a3") = arg3;
    register uint64 a7 asm("a7") = eid;
    register uint64 ret asm("a0");
    asm volatile("ecall"
                 : "=r"(ret)
                 : "0"(a0), "r"(a1), "r"(a2), "r"(a3), "r"(a7));
    return ret;
}

struct sbiret
{
    uint64 error;
    uint64 value;
};

static inline struct sbiret
sbi_call(uint64 eid, uint64 fid, uint64 arg0, uint64 arg1, uint64 arg2, uint64 arg3, uint64 arg4, uint64 arg5)
{
    struct sbiret ret;
    register uint64 a0 asm("a0") = arg0;
    register uint64 a1 asm("a1") = arg1;
    register uint64 a2 asm("a2") = arg2;
    register uint64 a3 asm("a3") = arg3;
    register uint64 a4 asm("a4") = arg4;
    register uint64 a5 asm("a5") = arg5;
    register uint64 a6 asm("a6") = fid;
    register uint64 a7 asm("a7") = eid;
    register uint64 err asm("a0");
    register uint64 val asm("a1");
    asm volatile("ecall"
                 : "+r"(err), "+r"(val)
                 : "r"(a0), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a6), "r"(a7)
                 : "memory");
    ret.error = err;
    ret.value = val;
    return ret;
}

static inline void
sbi_shutdown(int sysfail)
{
    sbi_call(SBI_EXT_SRST, SBI_EXT_SRST_RESET, SBI_SRST_RESET_TYPE_SHUTDOWN,
             sysfail ? SBI_SRST_RESET_REASON_SYSFAIL : SBI_SRST_RESET_REASON_NONE,
             0, 0, 0, 0);
}

static inline int
sbi_hart_get_status(uint64 hartid)
{
    struct sbiret ret;
    ret = sbi_call(SBI_EXT_HSM, SBI_EXT_HSM_HART_GET_STATUS, hartid,
                   0, 0, 0, 0, 0);
    if (ret.error)
    {
        return ret.error;
    }
    return ret.value;
}

static inline int
sbi_hart_start(uint64 hartid, uint64 start_addr, uint64 opaque)
{
    struct sbiret ret;
    ret = sbi_call(SBI_EXT_HSM, SBI_EXT_HSM_HART_START,
                   hartid, start_addr, opaque,
                   0, 0, 0);
    if (ret.error)
    {
        return ret.error;
    }
    return ret.value;
}

/* raise SSIP on the harts selected by the mask (a physical
 * address of an unsigned-long bitmap, hart i = bit i; base 0).
 * The kernel is identity-mapped, so a kernel address IS the
 * physical one.
 *
 * LEGACY FIRST (empirical, b30): the new-style sPI
 * (SBI_EXT_IPI) call returns SBI_SUCCESS on OpenSBI 1.3/QEMU 8.2
 * but the interrupt NEVER LANDS on the target -- every shootdown
 * silently degraded to the lazy tlb_gen backstop (masked by the
 * timer tick: every user thread traps within 10ms anyway, so the
 * whole suite stayed green with a completely dead IPI path; the
 * ack-timeout Warns on every shootdown were the only symptom).
 * The legacy 0.1 send_ipi on the same firmware delivers
 * immediately (sPI with hart_mask_base!=0 is INVALID_PARAM
 * there, so the base-0 form is the only accepted one -- and the
 * one that does not deliver). Firmware that drops the legacy
 * extension makes it return an error; only then do we try sPI. */
static inline void
sbi_send_ipi(unsigned long *hart_mask)
{
    /* legacy 0.1 calls return 0 on success, negative SBI error
     * otherwise (e.g. NOT_SUPPORTED on firmware that dropped 0.1) */
    uint64 r = sbi_legacy_call(SBI_EXT_0_1_SEND_IPI,
                              (uint64)hart_mask, 0, 0, 0);
    if (r != 0) {
        sbi_call(SBI_EXT_IPI, SBI_EXT_IPI_SEND_IPI,
                 (uint64)hart_mask, 0, 0, 0, 0, 0);
    }
}

static inline void
sbi_set_timer(uint64 value)
{
    sbi_call(SBI_EXT_TIME, SBI_EXT_TIME_SET_TIMER, value,
             0, 0, 0, 0, 0);
}

static inline void
set_next_trigger()
{
    sbi_set_timer(r_time() + INTERVAL);
}

// static inline void sbi_console_putchar(int ch)
// {
//     sbi_call(SBI_EXT_0_1_CONSOLE_PUTCHAR, ch, 0, 0, 0, 0, 0, 0);
// }
static inline void sbi_console_putchar(int ch)
{
    asm volatile(
        "li a7, 1\n\t"  // SBI call number for console_putchar
        "mv a0, %0\n\t" // Move the character into a0 register
        "ecall"         // Make the SBI call
        :
        : "r"(ch)
        : "a0", "a7");
}

static inline void print_string(const char *str)
{
    while (*str)
    {
        sbi_console_putchar((int)*str);
        str++;
    }
}

#endif
