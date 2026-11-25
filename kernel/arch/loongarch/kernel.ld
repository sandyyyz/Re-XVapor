OUTPUT_ARCH( "loongarch" )
ENTRY( _entry )

SECTIONS
{
  /* Kernel link address: DMW1 window (0x9000 tag) so all code runs
   * through the direct map from the very first instruction; the
   * physical load address (ELF p_paddr, via AT) is 0x1000000 --
   * RAM bank 0, the conventional Linux load point on this machine,
   * so QEMU's -kernel loader and its boot blob (which enters the
   * ELF entry with the DMW windows configured) treat us like a
   * Linux image. b10-1 VERIFY against the actual loader behavior.
   */
  . = 0x9000000001000000;
  __kernel_load_pa = . - 0x9000000000000000;

  .text : AT(0x1000000)
  {
    *(.text .text.*)
    . = ALIGN(0x1000);
    _eentry = .;
    *(eentry_sec)
    . = ALIGN(0x1000);
    ASSERT(. - _eentry == 0x1000, "error: eentry_vec larger than one page");
    _tlbrentry = .;
    *(tlbrentry_sec)
    . = ALIGN(0x1000);
    ASSERT(. - _tlbrentry == 0x1000, "error: tlbrefill_vec larger than one page");
    PROVIDE(etext = .);
  }

  /* LMA mirrors the VMA (minus the DMW window tag): the window
   * translates vaddr[47:0] -> paddr, so any LMA/VMA skew (the old
   * 0x1000000+SIZEOF chain ignored the page gap between .rodata and
   * .data) loads .data at the wrong paddr and reads zero/garbage */
  .rodata : AT(ADDR(.rodata) - 0x9000000000000000)
  {
    . = ALIGN(16);
    *(.rodata .rodata.*)
    . = ALIGN(16);
    *(.srodata .srodata.*)
  }

  .data : AT(ADDR(.data) - 0x9000000000000000)
  {
    . = ALIGN(16);
    *(.data .data.*)
    . = ALIGN(16);
    *(.sdata .sdata.*)
    . = ALIGN(16);
    __bss_start = .;
    *(.sbss .sbss.*)
    *(.bss .bss.*)
    __bss_end = .;
    /* absorb the linker-created .got before `end`: left orphaned it
     * lands exactly AT end, and the bump allocator's first page-zero
     * pass wipes it -- every GOT-indirect reference then reads a
     * garbage pointer (cost a full debug session) */
    . = ALIGN(16);
    *(.got .got.*)
    . = ALIGN(16);
  }

  PROVIDE(end = .);
}
