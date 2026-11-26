/* the rt_sigreturn trampoline page (b11): signal_frame_setup
 * (ipc/signal.c) points the handler's return address at SIGRETURN
 * (arch/loongarch.h); the handler returns here, the syscall
 * (139 = SYS_sigreturn, scripts/syscall.tbl) restores the
 * interrupted context from the ucontext on the user stack
 * (ipc/signal.c sys_sigreturn). riscv's twin: arch/riscv/sigret.S.
 *
 * The blob starts page-aligned and pads its tail, so the page
 * mapped into every process (arch_proc_pt_map) holds only this. */
    .balign 4096
    .globl __user_rt_sigreturn
__user_rt_sigreturn:
    li.d    $a7, 139        # SYS_sigreturn
    syscall 0
    .balign 4096
