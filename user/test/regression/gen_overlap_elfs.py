#!/usr/bin/env python3
"""Generate the ELF fixtures for exec_overlap_test.

Each fixture is a tiny hand-built RISC-V ET_EXEC with two LOAD
segments that share pages -- the case exec() must accept with OR
semantics (unmap the shared pages, remap with the later segment's
permissions) instead of failing with -ENOEXEC:

  overlap_sane.elf    seg2 (RW) begins mid-way inside seg1's LAST page
                     (the classic adjacent-segments-in-one-page case).
                     Entry lives in an untouched page; the program
                     reads the magic seg2 placed there, writes to it
                     (proving the page was remapped RW), exits 0.

  overlap_inside.elf seg2 (RW) sits fully inside seg1's FIRST page.
                     exec must remap ONLY seg2's own page range: the
                     entry page (still seg1, RX) must survive. A
                     kernel that unmaps up to the image top destroys
                     the entry page and the child faults.

Both programs exit 0 on success and 1 if any check inside them fails.
The code body is assembled by riscv64-linux-gnu-as from a small .s
template; this script only lays out the ELF headers and segments.
"""
import os
import struct
import subprocess
import sys
import tempfile

F = 0x1000
PT_LOAD, PF_X, PF_W, PF_R = 1, 1, 2, 4
MAGIC = 0x12345678

# t0 = data-page base; verify the magic word, write to the page and
# read it back (must be mapped RW by seg2), exit 0/1 via SYS_exit(93).
CODE_TMPL_RISCV = """\
    .option norvc
    lui   t0, {page_hi}
    lw    t1, {magic_off}(t0)
    li    t2, 0x{magic:x}
    bne   t1, t2, 3f
    sw    t2, {magic_off}+4(t0)
    lw    t3, {magic_off}+4(t0)
    bne   t3, t2, 4f
    li    a0, 0
    j     5f
3:  li    a0, 1
    j     5f
4:  li    a0, 2
5:  li    a7, 93
    ecall
    wfi
"""

# loongarch twin: same semantics (verify the magic, prove seg2's page
# is RW with a write+readback, exit 0/1/2). lu12i.w takes the page
# number in bits 12+; ori the low 12 bits of the magic.
CODE_TMPL_LOONGARCH = """\
    lu12i.w $t0, {page_hi}
    ld.w    $t1, $t0, {magic_off}
    lu12i.w $t2, {magic_hi}
    ori     $t2, $t2, {magic_lo}
    bne     $t1, $t2, 1f
    st.w    $t2, $t0, {magic_off4}
    ld.w    $t3, $t0, {magic_off4}
    bne     $t3, $t2, 2f
    ori     $a0, $zero, 0
    b       3f
1:  ori     $a0, $zero, 1
    b       3f
2:  ori     $a0, $zero, 2
3:  ori     $a7, $zero, 93
    syscall 0
    idle    0
"""

ARCH = 'riscv'


def assemble(page_base, magic_off):
    if ARCH == 'riscv':
        src = CODE_TMPL_RISCV.format(page_hi=(page_base >> 12) & 0xFFFFF,
                                     magic_off=magic_off & 0xFFF, magic=MAGIC)
        ascmd = ['riscv64-linux-gnu-as', '-march=rv64ima']
        objcopy = 'riscv64-linux-gnu-objcopy'
    else:
        src = CODE_TMPL_LOONGARCH.format(page_hi=(page_base >> 12) & 0xFFFFF,
                                          magic_off=magic_off & 0xFFF,
                                          magic_off4=(magic_off + 4) & 0xFFF,
                                          magic_hi=(MAGIC >> 12) & 0xFFFFF,
                                          magic_lo=MAGIC & 0xFFF)
        ascmd = ['loongarch64-linux-gnu-as']
        objcopy = 'loongarch64-linux-gnu-objcopy'
    with tempfile.TemporaryDirectory() as d:
        s = os.path.join(d, 'c.s')
        o = os.path.join(d, 'c.o')
        open(s, 'w').write(src)
        subprocess.run(ascmd + ['-o', o, s], check=True)
        return subprocess.run([objcopy, '-O', 'binary',
                               o, '/dev/stdout'], check=True,
                              capture_output=True).stdout


def build(base, seg2_vaddr, seg2_filesz, entry, out_path):
    """seg1: RX at base, filesz 0x3100 (entry page = base+0x1000, code
    at file 0x2000). seg2: RW at seg2_vaddr, magic word at its start."""
    seg1_filesz = 0x3100
    seg2_off = 0x5000
    img = bytearray(0x6000)

    def w(off, data):
        img[off:off + len(data)] = data

    e_ident = b'\x7fELF\x02\x01\x01\x00' + b'\x00' * 8
    machine = 243 if ARCH == 'riscv' else 258  # EM_RISCV / EM_LOONGARCH
    ehdr = struct.pack('<16sHHIQQQIHHHHHH', e_ident,
                       2, machine, 1, entry, 64, 0, 0, 64, 56, 2, 56, 0, 0)
    w(0, ehdr)

    def phdr(off, vaddr, filesz, flags):
        return struct.pack('<IIQQQQQQ', PT_LOAD, flags, off, vaddr,
                           vaddr, filesz, filesz, F)

    w(64, phdr(0x1000, base, seg1_filesz, PF_R | PF_X))
    w(64 + 56, phdr(seg2_off, seg2_vaddr, seg2_filesz, PF_R | PF_W))

    # floadseg copies from PGROUNDDOWN(off) to PGROUNDDOWN(vaddr), so
    # the file byte at seg2_off + (seg2_vaddr % F) lands on the magic.
    code = assemble(seg2_vaddr & ~0xFFF, seg2_vaddr % F)
    assert len(code) <= 0x1000
    w(0x2000, code)  # vaddr base + 0x1000 == entry
    w(seg2_off + (seg2_vaddr % F), struct.pack('<I', MAGIC))
    open(out_path, 'wb').write(bytes(img))


def main():
    global ARCH
    outdir = sys.argv[1] if len(sys.argv) > 1 else '.'
    if len(sys.argv) > 2 and sys.argv[2] in ('riscv', 'loongarch'):
        ARCH = sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    # boundary overlap: seg2 begins inside seg1's last page
    build(0x10000, 0x12080, 0x80, 0x11000,
          os.path.join(outdir, 'overlap_sane.elf'))
    # fully-inside overlap: seg2 inside seg1's first page
    build(0x10000, 0x10100, 0x200, 0x11000,
          os.path.join(outdir, 'overlap_inside.elf'))
    print('generated overlap_sane.elf overlap_inside.elf in', outdir)


if __name__ == '__main__':
    main()
