// Crash Test — deliberately misbehaves so you can watch the kernel end
// the process while the desktop keeps running. Each button is one
// classic bug.

#include "kernel.h"
#include "wm.h"
#include "syscall.h"

typedef struct { int hover; } ct_state_t;

static const char *labels[] = {
    "Write to address 0",
    "Divide by zero",
    "Overflow the stack",
    "Jump into the kernel",
    "Bad pointer to a syscall",
    "Endless loop (use End Task)",
};
#define N_BTN 6

static int deep(int n) { volatile char pad[512]; pad[0] = (char)n; return n <= 0 ? pad[0] : deep(n - 1) + pad[0]; }

static void do_crash(int i) {
    volatile int zero = 0;
    switch (i) {
        case 0: *(volatile int *)0 = 1; break;
        case 1: kprintf("%d\n", 100 / zero); break;
        case 2: kprintf("%d\n", deep(1 << 20)); break;
        case 3: ((void (*)(void))0x100000)(); break;
        case 4: sys_write(1, (const void *)0x100000, 100); kprintf("crashtest: the kernel rejected the pointer (good)\n"); break;
        case 5: for (;;) {}
    }
}

static int ct_event(window_t *w, wm_msg_t *m) {
    ct_state_t *s = (ct_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    switch (m->type) {
        case WM_EVT_PAINT:
            gfx_fill(cx, cy, cw, ch, COL_XP_FACE);
            gfx_text_bold(cx + 16, cy + 12, "Crash Test", 0x1F3C8C, 2);
            gfx_text_t(cx + 16, cy + 36, "Each button is a bug. The process dies; SmolOS does not.", COL_BLACK, 1);
            for (int i = 0; i < N_BTN; i++)
                wm_draw_button(cx + 16, cy + 60 + i * 32, 240, 26, labels[i], s->hover == i);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            for (int i = 0; i < N_BTN; i++) {
                int by = cy + 60 + i * 32;
                if (m->button == 1 && m->x >= cx + 16 && m->x < cx + 256 && m->y >= by && m->y < by + 26) {
                    s->hover = i; wm_invalidate(w);
                    kprintf("crashtest: %s\n", labels[i]);
                    do_crash(i);
                    s->hover = -1; wm_invalidate(w);
                }
            }
            return 0;
        case WM_EVT_CLOSE:
            kfree(s);
            return 0;
        default:
            return 0;
    }
}

void crashtest_launch(void) {
    ct_state_t *s = (ct_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->hover = -1;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 300, h = 290;
    if (!wm_create("Crash Test", (W - w) / 2, (H - h) / 2, w, h, COL_LIGHT_GRAY, ct_event, s)) kfree(s);
}
