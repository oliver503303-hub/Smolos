// SmolOS — HexView. Read-only window that shows a hex+ASCII dump of a
// file. Used by Explorer when a user double-clicks something that
// doesn't look like text (per is_probably_text below).

#include "kernel.h"
#include "wm.h"

#define HV_LINE_H 12
#define HV_COL_W  8

typedef struct {
    char     filename[FS_MAX_NAME];
    int      scroll;        // first visible row
} hv_state_t;

static int hv_count_rows(uint32_t size) {
    return (int)((size + 15) / 16);
}

static void hv_format_row(uint32_t off, const uint8_t *data, uint32_t size,
                          char *out, size_t cap) {
    int p = ksnprintf(out, cap, "%08x  ", off);
    for (uint32_t i = 0; i < 16; i++) {
        if (off + i < size) {
            p += ksnprintf(out + p, cap - p, "%02x ", data[off + i]);
        } else {
            p += ksnprintf(out + p, cap - p, "   ");
        }
        if (i == 7) p += ksnprintf(out + p, cap - p, " ");
    }
    p += ksnprintf(out + p, cap - p, " |");
    for (uint32_t i = 0; i < 16 && off + i < size; i++) {
        uint8_t c = data[off + i];
        if ((size_t)p < cap - 2)
            out[p++] = (c >= 0x20 && c <= 0x7E) ? (char)c : '.';
    }
    if ((size_t)p < cap - 1) out[p++] = '|';
    out[p] = 0;
}

static int hv_event(window_t *w, wm_msg_t *m) {
    hv_state_t *s = (hv_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    fs_file_t *f = fs_find(s->filename);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_BLACK);
            wm_draw_panel_sunken(cx, cy, cw, ch);
            if (!f) {
                gfx_text(cx + 8, cy + 8, "(file vanished)",
                         COL_RED, COL_BLACK, 1);
                return 0;
            }
            int max_rows = (ch - 16) / HV_LINE_H;
            int total_rows = hv_count_rows(f->size);
            char row[80];
            for (int r = 0; r < max_rows; r++) {
                int idx = s->scroll + r;
                if (idx >= total_rows) break;
                hv_format_row((uint32_t)idx * 16, f->data, f->size,
                              row, sizeof(row));
                gfx_text(cx + 6, cy + 6 + r * HV_LINE_H, row,
                         COL_GREEN, COL_BLACK, 1);
            }
            // Scroll status / file info banner at the bottom.
            char banner[80];
            ksnprintf(banner, sizeof(banner),
                      "  %s  -  %u bytes  -  rows %d..%d / %d  (PgUp/PgDn)",
                      s->filename, f->size,
                      s->scroll + 1,
                      s->scroll + max_rows < total_rows
                          ? s->scroll + max_rows : total_rows,
                      total_rows);
            gfx_fill(cx, cy + ch - HV_LINE_H - 2, cw, HV_LINE_H + 2,
                     COL_DARK_GRAY);
            gfx_text(cx + 4, cy + ch - HV_LINE_H, banner,
                     COL_WHITE, COL_DARK_GRAY, 1);
            return 0;
        }
        case WM_EVT_KEY: {
            if (!f) return 0;
            int total_rows = hv_count_rows(f->size);
            int max_rows = (ch - 16) / HV_LINE_H;
            if (m->ch == KEY_UP)         s->scroll--;
            else if (m->ch == KEY_DOWN)  s->scroll++;
            else if (m->ch == KEY_PGUP)  s->scroll -= max_rows;
            else if (m->ch == KEY_PGDN)  s->scroll += max_rows;
            else if (m->ch == KEY_HOME)  s->scroll = 0;
            else if (m->ch == KEY_END)   s->scroll = total_rows - max_rows;
            // Clamp upper bound first: for an empty file total_rows is 0
            // and the old order left scroll at -1.
            if (s->scroll > total_rows - 1) s->scroll = total_rows - 1;
            if (s->scroll < 0) s->scroll = 0;
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void hexview_open_file(const char *name) {
    if (!name) return;
    hv_state_t *s = (hv_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int k = 0;
    while (name[k] && k < (int)sizeof(s->filename) - 1) {
        s->filename[k] = name[k]; k++;
    }
    s->filename[k] = 0;
    char title[WM_TITLE_LEN];
    ksnprintf(title, sizeof(title), "HexView - %s", name);
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create(title, (W - 640) / 2 + 40, (H - 380) / 2 + 30,
              640, 380, COL_BLACK, hv_event, s)) kfree(s);   // 17th window: no slot
}

// Heuristic: a file is "text" if at least 90% of its bytes are
// printable ASCII or common whitespace (TAB / LF / CR). Empty files
// are treated as text. We sample at most 256 bytes so a huge log
// isn't slow to classify.
int file_looks_like_text(const fs_file_t *f) {
    if (!f) return 1;
    if (f->size == 0) return 1;
    uint32_t n = f->size > 256 ? 256 : f->size;
    uint32_t printable = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t c = f->data[i];
        if (c == '\n' || c == '\r' || c == '\t') { printable++; continue; }
        if (c >= 0x20 && c <= 0x7E)               { printable++; continue; }
    }
    return printable * 10 >= n * 9;
}
