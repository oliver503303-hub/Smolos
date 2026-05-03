/* SmolOS kernel linker script.
 *
 * The kernel is linked at physical 0x100000 (1 MiB). Stage2 loads the
 * raw image into a low-memory buffer (still <1 MiB so BIOS INT 13h can
 * reach it), then in 32-bit protected mode copies the image up to
 * 0x100000 before turning on paging and entering long mode.
 *
 * We stay physically mapped (no higher-half) because stage2 identity-maps
 * the first 4 GiB and the rest of the kernel was written assuming
 * VA == PA. Going higher-half here would force vmm/usermode rewrites
 * that have nothing to do with this relocation.
 *
 * The first thing in the binary is the 40-byte SmolOS kernel header
 * (.kheader). Stage2 verifies its magic + CRC32 before jumping. _start
 * lives in .entry and follows immediately after the header.
 */

ENTRY(_start)

SECTIONS
{
    . = 0x100000;

    .kheader : { *(.kheader) }

    .entry    ALIGN(16) : { *(.entry) }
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
