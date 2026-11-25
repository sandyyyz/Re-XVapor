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

  .rodata : AT(0x1000000 + SIZEOF(.text))
  {
    . = ALIGN(16);
    *(.rodata .rodata.*)
    . = ALIGN(16);
    *(.srodata .srodata.*)
  }

  .data : AT(0x1000000 + SIZEOF(.text) + SIZEOF(.rodata))
  {
    . = ALIGN(16);
    *(.data .data.*)
    . = ALIGN(16);
    *(.sdata .sdata.*)
    . = ALIGN(16);
    *(.sbss .sbss.*)
    *(.bss .bss.*)
    . = ALIGN(16);
  }

  PROVIDE(end = .);
}
