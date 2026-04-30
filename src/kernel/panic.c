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

    // best-effort blue screen
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (W && H) {
        gfx_fill(0, 0, W, H, COL_BLUE);
        gfx_text(40, 40, "SmolOS - kernel panic", COL_WHITE, COL_BLUE, 3);
        gfx_text(40, 110, msg, COL_WHITE, COL_BLUE, 2);
        gfx_text(40, H - 60,
            "System halted. Power-cycle to reboot.", COL_WHITE, COL_BLUE, 1);
    }
    for (;;) hlt();
}
