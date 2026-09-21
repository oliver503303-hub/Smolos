// SmolOS - PCI Inspector. Lists every PCI function found at boot.

#include "kernel.h"
#include "wm.h"

typedef struct { int sel; int scroll; } pci_state_t;

static int pi_event(window_t *w, wm_msg_t *m) {
    pci_state_t *s = (pci_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            char hdr[80];
            ksnprintf(hdr, sizeof(hdr), "PCI Inspector  -  %d device(s)", pci_count());
            gfx_text(cx + 12, cy + 8, hdr, COL_BLACK, COL_LIGHT_GRAY, 2);

            int hy = cy + 38;
            gfx_text(cx + 12,  hy, "B:S.F",   COL_BLUE, COL_LIGHT_GRAY, 1);
            gfx_text(cx + 60,  hy, "Vendor:Device", COL_BLUE, COL_LIGHT_GRAY, 1);
            gfx_text(cx + 200, hy, "Class",        COL_BLUE, COL_LIGHT_GRAY, 1);
            gfx_text(cx + 360, hy, "Vendor",       COL_BLUE, COL_LIGHT_GRAY, 1);
            wm_draw_separator_h(cx + 8, hy + 14, cw - 16);

            int row_h = 14;
            int ly = hy + 20;
            int rows = (ch - (ly - cy) - 90) / row_h;
            int n = pci_count();
            if (s->sel >= n) s->sel = n - 1;
            if (s->sel < 0) s->sel = 0;
            // Keep the selection on screen: scroll is a device index.
            if (rows < 1) rows = 1;
            if (s->sel < s->scroll) s->scroll = s->sel;
            if (s->sel >= s->scroll + rows) s->scroll = s->sel - rows + 1;
            if (s->scroll < 0) s->scroll = 0;

            wm_draw_panel_sunken(cx + 8, ly - 2, cw - 16, rows * row_h + 4);
            gfx_fill(cx + 9, ly - 1, cw - 18, rows * row_h + 2, COL_WHITE);

            for (int i = 0; i < n && i < rows; i++) {
                const pci_dev_t *d = pci_at(i + s->scroll);
                if (!d) break;
                int row_y = ly + i * row_h;
                int hl = (i + s->scroll == s->sel);
                color_t bg = hl ? 0x000080 : COL_WHITE;
                color_t fg = hl ? COL_WHITE : COL_BLACK;
                if (hl) gfx_fill(cx + 9, row_y - 1, cw - 18, row_h, bg);

                char addr[16], id[24], cls[24];
                ksnprintf(addr, sizeof(addr), "%02x:%02x.%x",
                          d->bus, d->slot, d->fn);
                ksnprintf(id, sizeof(id), "%04x:%04x",
                          d->vendor, d->device);
                ksnprintf(cls, sizeof(cls), "%02x.%02x %s",
                          d->class_, d->subclass, d->name);

                gfx_text(cx + 12,  row_y + 2, addr, fg, bg, 1);
                gfx_text(cx + 60,  row_y + 2, id,   fg, bg, 1);
                gfx_text_clip(cx + 200, row_y + 2, 160, cls, fg, bg, 1);
                gfx_text(cx + 360, row_y + 2,
                         pci_vendor_name(d->vendor), fg, bg, 1);
            }

            // detail panel
            int dy = cy + ch - 84;
            wm_draw_panel_sunken(cx + 8, dy, cw - 16, 76);
            const pci_dev_t *d = pci_at(s->sel);
            if (d) {
                char b[120];
                ksnprintf(b, sizeof(b),
                          "Selected: %s - %04x:%04x  rev %02x  prog_if %02x",
                          pci_vendor_name(d->vendor), d->vendor, d->device,
                          d->revision, d->prog_if);
                gfx_text(cx + 16, dy + 8, b, COL_BLACK, COL_LIGHT_GRAY, 1);
                ksnprintf(b, sizeof(b),
                          "Bus 0x%02x  Slot 0x%02x  Function %u  Class %s",
                          d->bus, d->slot, d->fn, d->name);
                gfx_text(cx + 16, dy + 24, b, COL_DARK_GRAY, COL_LIGHT_GRAY, 1);

                uint32_t bar0 = pci_read32(d->bus, d->slot, d->fn, 0x10);
                uint32_t bar1 = pci_read32(d->bus, d->slot, d->fn, 0x14);
                ksnprintf(b, sizeof(b),
                          "BAR0 %08x  BAR1 %08x", bar0, bar1);
                gfx_text(cx + 16, dy + 40, b, COL_DARK_GRAY, COL_LIGHT_GRAY, 1);
            }
            gfx_text(cx + 16, dy + 56,
                     "j/k to move, hit close (X) when done.",
                     COL_GRAY, COL_LIGHT_GRAY, 1);
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == 'j' || m->ch == 'J') { if (s->sel < pci_count() - 1) s->sel++; wm_invalidate(w); }
            else if (m->ch == 'k' || m->ch == 'K') { if (s->sel > 0) s->sel--; wm_invalidate(w); }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void pciinspect_launch(void) {
    pci_state_t *s = (pci_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 580, h = 380;
    if (!wm_create("PCI Inspector", (W - w) / 2, (H - h) / 2, w, h,
              COL_LIGHT_GRAY, pi_event, s)) kfree(s);   // 17th window: no slot
}
