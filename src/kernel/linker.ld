/* SmolOS kernel linker script.
 * The kernel is loaded as a flat binary at physical 0x10000 by stage 2,
 * and stage 2 jumps to that address. So _start (in entry.asm, .entry) must
 * be the very first byte of the output.
 */

ENTRY(_start)

SECTIONS
{
    . = 0x10000;

    .entry : { *(.entry) }

    .text     ALIGN(16) : { *(.text*) }
    .userblob ALIGN(16) : { *(.userblob*) }
    .rodata   ALIGN(16) : { *(.rodata*) }
    .data     ALIGN(16) : { *(.data*) }
    .bss      ALIGN(16) : {
        __bss_start = .;
        *(COMMON)
        *(.bss*)
        __bss_end = .;
    }

    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
