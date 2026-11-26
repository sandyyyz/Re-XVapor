# LoongArch exception vectors (b10-2/b10-3).
#
# Three page-aligned blobs (the ld script ASSERTs one page each):
#   eentry_vec    -> CSR EENTRY: all exceptions + interrupts except TLB
#                   refill. Traps from PLV3 switch to the per-process
#                   kernel stack (trap_ksp) before pushing the frame.
#   tlbrefill_vec -> CSR TLBRENTRY: TLB refill exceptions; walks the
#                   current process map (proc.c) on a dedicated stack.
#   uret blob (userret, non-aligned, same page) returns to PLV3.
#
# Entry state (hardware): ERA=faulting pc, PRMD.PPLV/PIE=previous
# PLV/IE, CRMD.PLV=0 IE=0. ertn reverses all of it. TLB refill keeps
# its own return state in TLBRERA (ISTLBR); ertn handles both.

.section eentry_sec, "ax"
.global eentry_vec
.align 12
eentry_vec:
    # $t0/$t1 are needed as scratch before a frame exists, so park the
    # interrupted context's values in the SAVE0/1 scratch CSRs first.
    # This window touches CSRs and (below) DMW kernel data only, so it
    # cannot itself fault; CRMD.IE=0 on entry, so nothing nests either.
    csrwr   $t0, 0x30            # SAVE0 = interrupted $t0
    csrwr   $t1, 0x31            # SAVE1 = interrupted $t1
    # entry-time sp in $t0: kernel traps keep the kernel stack, traps
    # from PLV3 load trap_ksp (the hardware does not switch stacks)
    or      $t0, $sp, $zero
    csrrd   $t1, 0x1                # PRMD
    andi    $t1, $t1, 0x3           # PPLV
    beqz    $t1, 2f
    # per-CPU (b16): the global trap_ksp had each cpu's
    # usertrapret overwriting the other's stack pointer
    csrrd   $t1, 0x20         # CSR CPUID ($t1's PPLV check is done)
    slli.d  $t1, $t1, 3
    la.local $sp, trap_ksp    # $t0 still holds the entry sp
    add.d   $t1, $t1, $sp
    ld.d    $sp, $t1, 0
2:  addi.d  $sp, $sp, -288
    st.d    $t0, $sp, 24            # gpr[2] = true entry-time sp
    csrrd   $t0, 0x30
    st.d    $t0, $sp, 96            # gpr[12] = interrupted $t0
    csrrd   $t1, 0x31
    st.d    $t1, $sp, 104           # gpr[13] = interrupted $t1
    st.d    $ra,  $sp, 8
    st.d    $tp,  $sp, 16
    st.d    $a0,  $sp, 32
    st.d    $a1,  $sp, 40
    st.d    $a2,  $sp, 48
    st.d    $a3,  $sp, 56
    st.d    $a4,  $sp, 64
    st.d    $a5,  $sp, 72
    st.d    $a6,  $sp, 80
    st.d    $a7,  $sp, 88
    st.d    $t0,  $sp, 96
    st.d    $t1,  $sp, 104
    st.d    $t2,  $sp, 112
    st.d    $t3,  $sp, 120
    st.d    $t4,  $sp, 128
    st.d    $t5,  $sp, 136
    st.d    $t6,  $sp, 144
    st.d    $t7,  $sp, 152
    st.d    $t8,  $sp, 160
    st.d    $s0,  $sp, 168
    st.d    $s1,  $sp, 176
    st.d    $s2,  $sp, 184
    st.d    $s3,  $sp, 192
    st.d    $s4,  $sp, 200
    st.d    $s5,  $sp, 208
    st.d    $s6,  $sp, 216
    st.d    $s7,  $sp, 224
    st.d    $s8,  $sp, 232
    st.d    $fp,  $sp, 240
    csrrd   $t0, 0x6                # ERA
    st.d    $t0, $sp, 256
    csrrd   $t0, 0x1                # PRMD
    st.d    $t0, $sp, 264
    csrrd   $t0, 0x5                # ESTAT
    st.d    $t0, $sp, 272
    addi.d  $a0, $sp, 0
    bl      loongarch_trap
    # restore (ERA/PRMD first: the handler may advance ERA past an
    # ecall); $sp comes from the frame's gpr[2] slot, which holds the
    # true entry-time sp (kernel frame end, or the user sp)
    ld.d    $t0, $sp, 256
    csrwr   $t0, 0x6                # ERA
    ld.d    $t0, $sp, 264
    csrwr   $t0, 0x1                # PRMD
    ld.d    $ra, $sp, 8
    ld.d    $tp, $sp, 16
    ld.d    $a0, $sp, 32
    ld.d    $a1, $sp, 40
    ld.d    $a2, $sp, 48
    ld.d    $a3, $sp, 56
    ld.d    $a4, $sp, 64
    ld.d    $a5, $sp, 72
    ld.d    $a6, $sp, 80
    ld.d    $a7, $sp, 88
    ld.d    $t0, $sp, 96
    ld.d    $t1, $sp, 104
    ld.d    $t2, $sp, 112
    ld.d    $t3, $sp, 120
    ld.d    $t4, $sp, 128
    ld.d    $t5, $sp, 136
    ld.d    $t6, $sp, 144
    ld.d    $t7, $sp, 152
    ld.d    $t8, $sp, 160
    ld.d    $s0, $sp, 168
    ld.d    $s1, $sp, 176
    ld.d    $s2, $sp, 184
    ld.d    $s3, $sp, 192
    ld.d    $s4, $sp, 200
    ld.d    $s5, $sp, 208
    ld.d    $s6, $sp, 216
    ld.d    $s7, $sp, 224
    ld.d    $s8, $sp, 232
    ld.d    $fp, $sp, 240
    # ld rd,rj,off computes the address from the OLD rj, so loading
    # $sp from offset 24 of $sp yields the entry-time sp itself
    ld.d    $sp, $sp, 24
    ertn

# return to PLV3: a0 = trapframe (never returns).
# $t1 carries the frame base; its own slot is loaded with the
# ld rd,rj,off old-rj trick (rd and rj being the same register).
.global userret
userret:
    or      $t1, $a0, $zero
    ld.d    $sp, $t1, 24
    ld.d    $ra, $t1, 8
    ld.d    $tp, $t1, 16
    ld.d    $a0, $t1, 32
    ld.d    $a1, $t1, 40
    ld.d    $a2, $t1, 48
    ld.d    $a3, $t1, 56
    ld.d    $a4, $t1, 64
    ld.d    $a5, $t1, 72
    ld.d    $a6, $t1, 80
    ld.d    $a7, $t1, 88
    ld.d    $t0, $t1, 96
    ld.d    $t2, $t1, 112
    ld.d    $t3, $t1, 120
    ld.d    $t4, $t1, 128
    ld.d    $t5, $t1, 136
    ld.d    $t6, $t1, 144
    ld.d    $t7, $t1, 152
    ld.d    $t8, $t1, 160
    ld.d    $s0, $t1, 168
    ld.d    $s1, $t1, 176
    ld.d    $s2, $t1, 184
    ld.d    $s3, $t1, 192
    ld.d    $s4, $t1, 200
    ld.d    $s5, $t1, 208
    ld.d    $s6, $t1, 216
    ld.d    $s7, $t1, 224
    ld.d    $s8, $t1, 232
    ld.d    $fp, $t1, 240
    ld.d    $t0, $t1, 256
    csrwr   $t0, 0x6                # ERA
    ld.d    $t0, $t1, 264
    csrwr   $t0, 0x1                # PRMD (PPLV=3 | PIE set by caller)
    ld.d    $t0, $t1, 96           # $t0 restored from its own slot
    ld.d    $t1, $t1, 104          # ... and $t1 too (old-rj trick)
    ertn

.section tlbrentry_sec, "ax"
.global tlbrefill_vec
.align 12
tlbrefill_vec:
    # refill can hit with $sp = user sp: the C walker needs a stack,
    # so switch to a dedicated one ($sp MUST be switched -- running
    # tlb_fill on the entry sp pushes the frame onto the unmapped
    # user page, and the nested fault, with ISTLBR=1, re-enters this
    # vector and loops forever). CRMD.IE=0 on entry, so nothing nests
    # while in here; the walker only touches kernel-VA data (DMW1),
    # so no refill nests either.
    # $t0 parks in TLBRSAVE. The C walker clobbers every
    # caller-saved register the psABI allows ($ra, $a0-$a7, $t1-$t8;
    # $t0 rides in the CSR): the early batches saved only
    # ra/a0/a1/sp, and $t1 survived with garbage after the ertn --
    # glibc's __libc_start_main kept its .data.rel.ro pointer in
    # $t1 across the store's own refill and stored to the leftover
    # walkaddr() value (badv -0x40).
    csrwr   $t1, 0x30            # SAVE0 = interrupted $t1 FIRST: the
                                   # per-cpu base math below clobbers $t1
    csrwr   $t0, 0x8b            # TLBRSAVE = interrupted $t0
    csrrd   $t0, 0x20            # CSR CPUID
    slli.d  $t0, $t0, 9          # *512: per-cpu save slot (b16: the
                                   # single global save area had the
                                   # cpus refilling straight through
                                   # each other)
    la.local $t1, refill_stack
    add.d   $t0, $t0, $t1        # $t0 = this cpu's save area
    csrrd   $t1, 0x30            # entry $t1 back for the store below
    st.d    $sp, $t0, 24           # save entry sp (user or kernel)
    st.d    $ra, $t0, 0
    st.d    $a0, $t0, 8
    st.d    $a1, $t0, 16
    st.d    $a2, $t0, 32
    st.d    $a3, $t0, 40
    st.d    $a4, $t0, 48
    st.d    $a5, $t0, 56
    st.d    $a6, $t0, 64
    st.d    $a7, $t0, 72
    st.d    $t1, $t0, 80
    st.d    $t2, $t0, 88
    st.d    $t3, $t0, 96
    st.d    $t4, $t0, 104
    st.d    $t5, $t0, 112
    st.d    $t6, $t0, 120
    st.d    $t7, $t0, 128
    st.d    $t8, $t0, 136
    addi.d  $sp, $t0, 512          # C stack grows down from the top
    csrrd   $a0, 0x89              # TLBRBADV
    bl      tlb_fill               # vm.c: fill TLBRELO0/1 + tlbfill
    csrrd   $t0, 0x20              # CPUID again for the save area
    slli.d  $t0, $t0, 9
    la.local $t1, refill_stack
    add.d   $t0, $t0, $t1
    ld.d    $ra, $t0, 0
    ld.d    $a0, $t0, 8
    ld.d    $a1, $t0, 16
    ld.d    $a2, $t0, 32
    ld.d    $a3, $t0, 40
    ld.d    $a4, $t0, 48
    ld.d    $a5, $t0, 56
    ld.d    $a6, $t0, 64
    ld.d    $a7, $t0, 72
    ld.d    $t1, $t0, 80
    ld.d    $t2, $t0, 88
    ld.d    $t3, $t0, 96
    ld.d    $t4, $t0, 104
    ld.d    $t5, $t0, 112
    ld.d    $t6, $t0, 120
    ld.d    $t7, $t0, 128
    ld.d    $t8, $t0, 136
    ld.d    $sp, $t0, 24           # restore entry sp
    csrrd   $t0, 0x8b              # restore interrupted $t0
    ertn                            # uses TLBRERA, clears ISTLBR
