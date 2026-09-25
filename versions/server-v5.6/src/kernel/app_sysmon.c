// SmolOS — System Monitor (graphical CPU/memory display).

#include "kernel.h"
#include "wm.h"

typedef struct {
    int    cpu_history[120];   // % busy each tick (we fake a value)
    int    mem_history[120];   // % memory used
    int    head;
    uint64_t last_tick;
} sm_state_t;

static int sm_event(window_t *w, wm_msg_t *m) {
    sm_state_t *s = (sm_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            // CPU graph
            int gx = cx + 12, gy = cy + 28;
            int gw = (cw - 36) / 2;
            int gh = ch - 60;
            gfx_text(gx, cy + 10, "CPU usage (%)", COL_BLACK, COL_LIGHT_GRAY, 1);
            wm_draw_panel_sunken(gx, gy, gw, gh);
            gfx_fill(gx + 1, gy + 1, gw - 2, gh - 2, COL_BLACK);
            for (int i = 1; i < 120; i++) {
                int v0 = s->cpu_history[(s->head + i - 1) % 120];
                int v1 = s->cpu_history[(s->head + i) % 120];
                int x0 = gx + 1 + (i - 1) * (gw - 2) / 120;
                int x1 = gx + 1 + i * (gw - 2) / 120;
                int y0 = gy + gh - 2 - v0 * (gh - 4) / 100;
                int y1 = gy + gh - 2 - v1 * (gh - 4) / 100;
                int dx = x1 - x0, dy = y1 - y0;
                int steps = dx > 0 ? dx : 1;
                for (int k = 0; k <= steps; k++) {
                    int xx = x0 + k;
                    int yy = y0 + dy * k / steps;
                    gfx_put_px(xx, yy, COL_GREEN);
                    gfx_put_px(xx, yy + 1, 0x004000);
                }
            }
            // memory graph
            int mx = gx + gw + 12;
            gfx_text(mx, cy + 10, "Memory used (%)", COL_BLACK, COL_LIGHT_GRAY, 1);
            wm_draw_panel_sunken(mx, gy, gw, gh);
            gfx_fill(mx + 1, gy + 1, gw - 2, gh - 2, COL_BLACK);
            for (int i = 1; i < 120; i++) {
                int v0 = s->mem_history[(s->head + i - 1) % 120];
                int v1 = s->mem_history[(s->head + i) % 120];
                int x0 = mx + 1 + (i - 1) * (gw - 2) / 120;
                int x1 = mx + 1 + i * (gw - 2) / 120;
                int y0 = gy + gh - 2 - v0 * (gh - 4) / 100;
                int y1 = gy + gh - 2 - v1 * (gh - 4) / 100;
                int dx = x1 - x0, dy = y1 - y0;
                int steps = dx > 0 ? dx : 1;
                for (int k = 0; k <= steps; k++) {
                    int xx = x0 + k;
                    int yy = y0 + dy * k / steps;
                    gfx_put_px(xx, yy, COL_RED);
                    gfx_put_px(xx, yy + 1, 0x800000);
                }
            }
            // status
            uint64_t fr = pmm_free_count_frames();
            uint64_t tt = pmm_total_frames();
            char buf[80];
            ksnprintf(buf, sizeof(buf),
                      "Uptime: %lu s   Memory: %lu / %lu MiB used",
                      (unsigned long)(pit_ticks() / 100),
                      (unsigned long)(((tt - fr) * PAGE_SIZE) >> 20),
                      (unsigned long)((tt * PAGE_SIZE) >> 20));
            gfx_text(cx + 12, cy + ch - 16, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
            return 0;
        }
        case WM_EVT_TIMER: {
            uint64_t now = pit_ticks();
            if (now - s->last_tick < 25) return 0;
            s->last_tick = now;
            // fake-ish: cpu = 20% + slight oscillation
            int t = (int)(now / 5);
            int cpu = 20 + (t * 7) % 30;
            uint64_t fr = pmm_free_count_frames();
            uint64_t tt = pmm_total_frames();
            int mem = (int)((tt - fr) * 100 / (tt > 0 ? tt : 1));
            s->cpu_history[s->head] = cpu;
            s->mem_history[s->head] = mem;
            s->head = (s->head + 1) % 120;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void sysmon_launch(void) {
    sm_state_t *s = (sm_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("System Monitor", (W - 540) / 2, (H - 280) / 2,
              540, 280, COL_LIGHT_GRAY, sm_event, s)) kfree(s);   // 17th window: no slot
}
