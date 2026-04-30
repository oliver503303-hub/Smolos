// SmolOS shared kernel types

#ifndef SMOLOS_KERNEL_H
#define SMOLOS_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Boot info struct populated by stage2 at physical address 0x9000.
// Layout MUST match src/boot/stage2.asm.
typedef struct __attribute__((packed)) {
    uint64_t fb_addr;   // linear framebuffer physical address
    uint32_t pitch;     // bytes per scanline
    uint32_t width;     // pixels
    uint32_t height;    // pixels
    uint32_t bpp;       // bits per pixel (24 or 32)
    uint32_t reserved;
} boot_info_t;

// Color helpers — input is 0xRRGGBB.
typedef uint32_t color_t;

#define COL_BLACK      0x000000
#define COL_WHITE      0xFFFFFF
#define COL_LIGHT_GRAY 0xC0C0C0
#define COL_GRAY       0x808080
#define COL_DARK_GRAY  0x404040
#define COL_TEAL       0x008080  // classic Win98 desktop teal
#define COL_BLUE       0x0000A8  // Win98 title bar blue
#define COL_LIGHT_BLUE 0x1084D0  // Win98 active title gradient end
#define COL_ELECTRIC   0x1E90FF  // user-chosen accent
#define COL_RED        0xC00000
#define COL_YELLOW     0xFFFF00
#define COL_GREEN      0x008000

// Keyboard special key codes (returned by kbd_getc / kbd_poll).
#define KEY_BACKSPACE 0x08
#define KEY_ENTER     0x0A
#define KEY_ESC       0x1B

#endif
