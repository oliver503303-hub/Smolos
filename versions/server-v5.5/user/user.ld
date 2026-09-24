/* SmolOS user program: static, non-PIE, linked at SMOL_USER_BASE (1 GiB).
 * The kernel's ELF loader maps PT_LOAD segments page by page; keep the
 * segments page-aligned so text and data land in separate frames. */
ENTRY(_start)

SECTIONS
{
    . = 0x40000000;

    .text   : { *(.text .text.*) }
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data   : { *(.data .data.*) }
    .bss    : {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        __bss_end = .;
    }
    . = ALIGN(4096);
    __end = .;

    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
