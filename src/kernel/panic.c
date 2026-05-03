// SmolOS — kernel panic.

#include "kernel.h"
#include "io.h"

extern void kprintf(const char *, ...);
extern uint32_t gfx_w(void);
extern uint32_t gfx_h(void);
extern void gfx_fill(int, int, int, int, color_t);
extern void gfx_text(int, int, const char *, color_t, color_t, int);

void panic(const char *msg) {
    cli();
    kprintf("\n*** KERNEL PANIC: %s ***\n", msg);

    // v1.0: aubergine "purple screen of death" rather than the Win98 BSOD.
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (W && H) {
        gfx_fill(0, 0, W, H, COL_AUBERGINE);
        gfx_fill(0, 0, W, 8, COL_UBUNTU_ORANGE);
        gfx_fill(0, H - 8, W, 8, COL_UBUNTU_ORANGE);
        gfx_text(40, 40, "SmolOS - kernel panic", COL_WHITE, COL_AUBERGINE, 3);
        gfx_text(40, 110, msg, COL_WHITE, COL_AUBERGINE, 2);
        gfx_text(40, H - 60,
            "System halted. Power-cycle to reboot.", COL_COOL_GREY, COL_AUBERGINE, 1);
    }
    for (;;) hlt();
}
