# context switch (b10-3): save/restore the callee-saved set
# ($fp, $s0-$s8) plus $ra/$sp, xv6-swtch style. The caller-side C
# frame of the OLD context is the switch point; the new $ra/$sp
# resume inside whatever called swtch on the NEW context.

.globl swtch
swtch:                          # a0 = &old->ctx, a1 = &new->ctx
        st.d    $ra, $a0, 0
        st.d    $sp, $a0, 8
        st.d    $fp, $a0, 16
        st.d    $s0, $a0, 24
        st.d    $s1, $a0, 32
        st.d    $s2, $a0, 40
        st.d    $s3, $a0, 48
        st.d    $s4, $a0, 56
        st.d    $s5, $a0, 64
        st.d    $s6, $a0, 72
        st.d    $s7, $a0, 80
        st.d    $s8, $a0, 88
        # FP state (b11): EUEN.FPE is always on and the kernel
        # never emits FP instructions, so the live f[]/fcsr belong
        # to the interrupted user thread -- spill them like riscv.
        fst.d   $f0,  $a0, 96
        fst.d   $f1,  $a0, 104
        fst.d   $f2,  $a0, 112
        fst.d   $f3,  $a0, 120
        fst.d   $f4,  $a0, 128
        fst.d   $f5,  $a0, 136
        fst.d   $f6,  $a0, 144
        fst.d   $f7,  $a0, 152
        fst.d   $f8,  $a0, 160
        fst.d   $f9,  $a0, 168
        fst.d   $f10, $a0, 176
        fst.d   $f11, $a0, 184
        fst.d   $f12, $a0, 192
        fst.d   $f13, $a0, 200
        fst.d   $f14, $a0, 208
        fst.d   $f15, $a0, 216
        fst.d   $f16, $a0, 224
        fst.d   $f17, $a0, 232
        fst.d   $f18, $a0, 240
        fst.d   $f19, $a0, 248
        fst.d   $f20, $a0, 256
        fst.d   $f21, $a0, 264
        fst.d   $f22, $a0, 272
        fst.d   $f23, $a0, 280
        fst.d   $f24, $a0, 288
        fst.d   $f25, $a0, 296
        fst.d   $f26, $a0, 304
        fst.d   $f27, $a0, 312
        fst.d   $f28, $a0, 320
        fst.d   $f29, $a0, 328
        fst.d   $f30, $a0, 336
        fst.d   $f31, $a0, 344
        movfcsr2gr $t0, $fcsr0         # fcsr0 (fcc lives in there;
        st.d    $t0, $a0, 352         # NOT csr 0x2 -- that is EUEN)

        ld.d    $ra, $a1, 0
        ld.d    $sp, $a1, 8
        ld.d    $fp, $a1, 16
        ld.d    $s0, $a1, 24
        ld.d    $s1, $a1, 32
        ld.d    $s2, $a1, 40
        ld.d    $s3, $a1, 48
        ld.d    $s4, $a1, 56
        ld.d    $s5, $a1, 64
        ld.d    $s6, $a1, 72
        ld.d    $s7, $a1, 80
        ld.d    $s8, $a1, 88
        fld.d   $f0,  $a1, 96
        fld.d   $f1,  $a1, 104
        fld.d   $f2,  $a1, 112
        fld.d   $f3,  $a1, 120
        fld.d   $f4,  $a1, 128
        fld.d   $f5,  $a1, 136
        fld.d   $f6,  $a1, 144
        fld.d   $f7,  $a1, 152
        fld.d   $f8,  $a1, 160
        fld.d   $f9,  $a1, 168
        fld.d   $f10, $a1, 176
        fld.d   $f11, $a1, 184
        fld.d   $f12, $a1, 192
        fld.d   $f13, $a1, 200
        fld.d   $f14, $a1, 208
        fld.d   $f15, $a1, 216
        fld.d   $f16, $a1, 224
        fld.d   $f17, $a1, 232
        fld.d   $f18, $a1, 240
        fld.d   $f19, $a1, 248
        fld.d   $f20, $a1, 256
        fld.d   $f21, $a1, 264
        fld.d   $f22, $a1, 272
        fld.d   $f23, $a1, 280
        fld.d   $f24, $a1, 288
        fld.d   $f25, $a1, 296
        fld.d   $f26, $a1, 304
        fld.d   $f27, $a1, 312
        fld.d   $f28, $a1, 320
        fld.d   $f29, $a1, 328
        fld.d   $f30, $a1, 336
        fld.d   $f31, $a1, 344
        ld.d    $t0, $a1, 352
        movgr2fcsr $fcsr0, $t0        # fcsr0 (csr 0x2 is EUEN!)
        jirl    $zero, $ra, 0

# void fpu_save(struct context *ctx): snapshot the live FP state
# (the interrupted user thread's -- the kernel emits no FP) into a
# fork/clone child's context, which swtch then restores as the
# child's initial FP state.
.globl fpu_save
fpu_save:
        fst.d   $f0,  $a0, 96
        fst.d   $f1,  $a0, 104
        fst.d   $f2,  $a0, 112
        fst.d   $f3,  $a0, 120
        fst.d   $f4,  $a0, 128
        fst.d   $f5,  $a0, 136
        fst.d   $f6,  $a0, 144
        fst.d   $f7,  $a0, 152
        fst.d   $f8,  $a0, 160
        fst.d   $f9,  $a0, 168
        fst.d   $f10, $a0, 176
        fst.d   $f11, $a0, 184
        fst.d   $f12, $a0, 192
        fst.d   $f13, $a0, 200
        fst.d   $f14, $a0, 208
        fst.d   $f15, $a0, 216
        fst.d   $f16, $a0, 224
        fst.d   $f17, $a0, 232
        fst.d   $f18, $a0, 240
        fst.d   $f19, $a0, 248
        fst.d   $f20, $a0, 256
        fst.d   $f21, $a0, 264
        fst.d   $f22, $a0, 272
        fst.d   $f23, $a0, 280
        fst.d   $f24, $a0, 288
        fst.d   $f25, $a0, 296
        fst.d   $f26, $a0, 304
        fst.d   $f27, $a0, 312
        fst.d   $f28, $a0, 320
        fst.d   $f29, $a0, 328
        fst.d   $f30, $a0, 336
        fst.d   $f31, $a0, 344
        movfcsr2gr $t0, $fcsr0
        st.d    $t0, $a0, 352
        jirl    $zero, $ra, 0
