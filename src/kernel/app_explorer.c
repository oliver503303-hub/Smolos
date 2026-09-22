// SmolOS — Windows Explorer.
//
// Browses the in-memory ramfs as if it were a single drive (C:\).
// Toolbar with Up/Refresh/View buttons, address bar, file list, status
// bar. Double-click on a file launches Notepad on it.

#include "kernel.h"
#include "wm.h"

#define EX_TOOL_H 40
#define EX_ADDR_H 24
#define EX_STATUS_H 18
#define ROW_H     20
#define ICON_W_   16

extern void notepad_open_file(const char *name);
extern void hexview_open_file(const char *name);
// Text or binary? (Hex View is a user program now; this stays here.)
static int file_looks_like_text(const fs_file_t *f) {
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

// Dispatch a double-click on a file: text -> Notepad, binary -> HexView.
// Both windows are read-only enough for non-text data; Notepad just
// becomes confusing with binary, hence the split.
static void open_file_smart(fs_file_t *f) {
    if (!f) return;
    if (file_looks_like_text(f)) notepad_open_file(f->name);
    else                          hexview_open_file(f->name);
}

typedef enum { VIEW_LIST, VIEW_DETAILS, VIEW_LARGE } ex_view_t;

typedef struct {
    int       selected;          // index of selected file
    int       scroll;
    ex_view_t view;
    char      addr[80];
    int       last_row;          // per-window double-click tracking
    uint64_t  last_tick;
} ex_state_t;

static int ex_count(fs_file_t **files, int max) {
    return fs_list(files, max);
}

// Y of the first list row. The Details view reserves a header row, so
// the painter and the hit-test have to agree on this or clicks select
// the wrong file.
static int ex_rows_top(const ex_state_t *s, int ly) {
    return ly + (s->view == VIEW_DETAILS ? 22 : 4) - s->scroll * ROW_H;
}

// Select `row` and open it when this is the second click on it.
static void ex_pick(window_t *w, ex_state_t *s, fs_file_t **files,
                    int n, int row) {
    if (row < 0 || row >= n) return;
    int prev = s->selected;
    s->selected = row;
    uint64_t now = pit_ticks();
    if (s->last_row == row && now - s->last_tick < 50 && prev == row)
        open_file_smart(files[row]);
    s->last_row = row;
    s->last_tick = now;
    wm_invalidate(w);
}

static void ex_draw(window_t *w, ex_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    // Toolbar
    gfx_fill(cx, cy, cw, EX_TOOL_H, COL_LIGHT_GRAY);
    static const char *btn_labels[] = { "Back", "Forward", "Up", "Cut", "Copy", "Paste", "Undo", "Delete", "Properties", "Views" };
    int x = cx + 6, y = cy + 4;
    for (int i = 0; i < 10; i++) {
        wm_draw_panel_raised(x, y, 50, 32);
        gfx_text(x + 4, y + 12, btn_labels[i], COL_BLACK, COL_LIGHT_GRAY, 1);
        x += 54;
    }

    // Address bar
    int ay = cy + EX_TOOL_H;
    gfx_fill(cx, ay, cw, EX_ADDR_H, COL_LIGHT_GRAY);
    gfx_text(cx + 6, ay + 8, "Address:", COL_BLACK, COL_LIGHT_GRAY, 1);
    wm_draw_field(cx + 70, ay + 4, cw - 140, EX_ADDR_H - 8);
    gfx_text(cx + 76, ay + 8, s->addr, COL_BLACK, COL_WHITE, 1);
    wm_draw_panel_raised(cx + cw - 60, ay + 4, 54, EX_ADDR_H - 8);
    gfx_text(cx + cw - 50, ay + 8, "Go", COL_BLACK, COL_LIGHT_GRAY, 1);

    // File list area
    int ly = cy + EX_TOOL_H + EX_ADDR_H;
    int lh = ch - EX_TOOL_H - EX_ADDR_H - EX_STATUS_H;
    gfx_fill(cx, ly, cw, lh, COL_WHITE);
    wm_draw_panel_sunken(cx, ly, cw, lh);

    fs_file_t *files[FS_MAX_FILES];
    int n = ex_count(files, FS_MAX_FILES);

    if (s->view == VIEW_LIST || s->view == VIEW_DETAILS) {
        if (s->view == VIEW_DETAILS) {
            // header row
            gfx_fill(cx + 2, ly + 2, cw - 4, 18, COL_LIGHT_GRAY);
            gfx_text(cx + 26,           ly + 6, "Name",   COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + cw / 2,       ly + 6, "Size",   COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + cw / 2 + 80,  ly + 6, "Type",   COL_BLACK, COL_LIGHT_GRAY, 1);
        }
        int row_y = ex_rows_top(s, ly);
        for (int i = 0; i < n; i++) {
            int yy = row_y + i * ROW_H;
            if (yy < ly + 2 || yy + ROW_H > ly + lh - 2) continue;
            int hl = (i == s->selected);
            color_t bg = hl ? 0x000080 : COL_WHITE;
            color_t fg = hl ? COL_WHITE : COL_BLACK;
            if (hl) gfx_fill(cx + 2, yy, cw - 4, ROW_H, 0x000080);
            // tiny file icon
            gfx_fill(cx + 6, yy + 2, ICON_W_, ICON_W_, COL_WHITE);
            gfx_rect(cx + 6, yy + 2, ICON_W_, ICON_W_, COL_BLACK);
            gfx_text(cx + 26, yy + 4, files[i]->name, fg, bg, 1);
            if (s->view == VIEW_DETAILS) {
                char buf[24];
                ksnprintf(buf, sizeof(buf), "%u B", files[i]->size);
                gfx_text(cx + cw / 2, yy + 4, buf, fg, bg, 1);
                gfx_text(cx + cw / 2 + 80, yy + 4, "Text", fg, bg, 1);
            }
        }
    } else if (s->view == VIEW_LARGE) {
        int per_row = (cw - 16) / 80;
        if (per_row < 1) per_row = 1;
        for (int i = 0; i < n; i++) {
            int row = i / per_row, col = i % per_row;
            int xx = cx + 8 + col * 80;
            int yy = ly + 8 + row * 80;
            if (yy + 80 > ly + lh) continue;
            if (i == s->selected) gfx_fill(xx - 2, yy - 2, 64, 80, 0x000080);
            gfx_fill(xx + 8, yy, 48, 56, COL_LIGHT_GRAY);
            gfx_bevel(xx + 8, yy, 48, 56, false);
            gfx_text(xx, yy + 60, files[i]->name,
                     i == s->selected ? COL_WHITE : COL_BLACK,
                     i == s->selected ? 0x000080 : COL_WHITE, 1);
        }
    }

    // Status bar — show object count + which storage we're on.
    int sb_y = cy + ch - EX_STATUS_H;
    gfx_fill(cx, sb_y, cw, EX_STATUS_H, COL_LIGHT_GRAY);
    wm_draw_separator_h(cx, sb_y, cw);
    char status[120];
    ksnprintf(status, sizeof(status), "  %d object(s)   |   %s",
              n, fs_uses_disk() ? "SmolFS on IDE disk"
                                : "ramfs (volatile, no disk)");
    gfx_text(cx + 6, sb_y + 5, status, COL_BLACK, COL_LIGHT_GRAY, 1);
}

static int ex_event(window_t *w, wm_msg_t *m) {
    ex_state_t *s = (ex_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)ch;

    switch (m->type) {
        case WM_EVT_PAINT: ex_draw(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            // toolbar buttons
            int x = cx + 6, y = cy + 4;
            for (int i = 0; i < 10; i++) {
                if (m->x >= x && m->x < x + 50 && m->y >= y && m->y < y + 32) {
                    if (i == 9) {
                        s->view = (s->view + 1) % 3;
                        wm_invalidate(w);
                    } else if (i == 7) {
                        // Delete selected
                        fs_file_t *files[FS_MAX_FILES];
                        int n = ex_count(files, FS_MAX_FILES);
                        if (s->selected >= 0 && s->selected < n) {
                            fs_unlink(files[s->selected]->name);
                            wm_invalidate(w);
                        }
                    }
                    return 0;
                }
                x += 54;
            }
            // file list area click
            int ly = cy + EX_TOOL_H + EX_ADDR_H;
            int lh = ch - EX_TOOL_H - EX_ADDR_H - EX_STATUS_H;
            if (m->y >= ly && m->y < ly + lh) {
                fs_file_t *files[FS_MAX_FILES];
                int n = ex_count(files, FS_MAX_FILES);
                if (s->view == VIEW_LARGE) {
                    // mirrors the 80x80 icon grid drawn above
                    int per_row = (cw - 16) / 80;
                    if (per_row < 1) per_row = 1;
                    int ox = m->x - (cx + 8);
                    int oy = m->y - (ly + 8);
                    if (ox < 0 || oy < 0) return 0;
                    int col = ox / 80, row = oy / 80;
                    if (col >= per_row) return 0;
                    if (ly + 8 + row * 80 + 80 > ly + lh) return 0;
                    ex_pick(w, s, files, n, row * per_row + col);
                } else {
                    int off = m->y - ex_rows_top(s, ly);
                    if (off < 0) return 0;      // header row / above list
                    ex_pick(w, s, files, n, off / ROW_H);
                }
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_ENTER) {
                fs_file_t *files[FS_MAX_FILES];
                int n = ex_count(files, FS_MAX_FILES);
                if (s->selected >= 0 && s->selected < n)
                    open_file_smart(files[s->selected]);
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void explorer_launch(void) {
    ex_state_t *s = (ex_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->selected = 0;
    s->view = VIEW_DETAILS;
    s->last_row = -1;
    int n = 0;
    while ("C:\\"[n]) { s->addr[n] = "C:\\"[n]; n++; }
    s->addr[n] = 0;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 600, h = 380;
    if (!wm_create("Exploring - C:\\", (W - w) / 2 + 30, (H - h) / 2 - 40,
                   w, h, COL_LIGHT_GRAY, ex_event, s)) { kfree(s); return; }
}

// "My Computer" reuses Explorer.
void mycomputer_launch(void) { explorer_launch(); }

// Recycle Bin: empty list.
typedef struct { int dummy; } rb_state_t;
static int rb_event(window_t *w, wm_msg_t *m) {
    rb_state_t *s = (rb_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    switch (m->type) {
        case WM_EVT_PAINT:
            gfx_fill(cx, cy, cw, ch, COL_WHITE);
            wm_draw_panel_sunken(cx, cy, cw, ch);
            gfx_text(cx + 16, cy + 16, "The Recycle Bin is empty.",
                     COL_BLACK, COL_WHITE, 1);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}
void recyclebin_launch(void) {
    rb_state_t *s = (rb_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Recycle Bin", (W - 380) / 2, (H - 220) / 2,
                   380, 220, COL_LIGHT_GRAY, rb_event, s)) { kfree(s); return; }
}

// Network Neighborhood lives in app_network.c.
extern void network_launch(void);

// Find dialog
typedef struct {
    char    pattern[40];
    int     cur;
    int     count;
    char    results[FS_MAX_FILES][FS_MAX_NAME];
} fd_state_t;

static int fd_event(window_t *w, wm_msg_t *m) {
    fd_state_t *s = (fd_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int field_y = cy + 14;
    int field_h = 22;
    int btn_x = cx + cw - 90, btn_y = field_y, btn_w = 80, btn_h = field_h;
    int list_y = cy + 50;

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            gfx_text(cx + 12, field_y + 6, "Named:", COL_BLACK, COL_LIGHT_GRAY, 1);
            wm_draw_field(cx + 70, field_y, cw - 70 - btn_w - 16, field_h);
            gfx_text(cx + 76, field_y + 6, s->pattern, COL_BLACK, COL_WHITE, 1);
            int caret = cx + 76 + 8 * s->cur;
            gfx_vline(caret, field_y + 4, field_h - 8, COL_BLACK);
            wm_draw_button(btn_x, btn_y, btn_w, btn_h, "Find Now", 0);
            wm_draw_panel_sunken(cx + 8, list_y, cw - 16, ch - 60);
            gfx_fill(cx + 9, list_y + 1, cw - 18, ch - 62, COL_WHITE);
            for (int i = 0; i < s->count; i++) {
                gfx_text(cx + 18, list_y + 8 + i * 14,
                         s->results[i], COL_BLACK, COL_WHITE, 1);
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_BACKSPACE) {
                if (s->cur > 0) { s->pattern[--s->cur] = 0; wm_invalidate(w); }
            } else if (m->ch == KEY_ENTER) {
                fs_file_t *files[FS_MAX_FILES];
                int n = fs_list(files, FS_MAX_FILES);
                s->count = 0;
                for (int i = 0; i < n && s->count < FS_MAX_FILES; i++) {
                    if (s->pattern[0] == 0 || strchr(files[i]->name, s->pattern[0])) {
                        int k = 0;
                        while (files[i]->name[k] && k < FS_MAX_NAME - 1) {
                            s->results[s->count][k] = files[i]->name[k]; k++;
                        }
                        s->results[s->count][k] = 0;
                        s->count++;
                    }
                }
                wm_invalidate(w);
            } else if (m->ch >= 0x20 && m->ch <= 0x7E && s->cur < (int)sizeof(s->pattern) - 1) {
                s->pattern[s->cur++] = m->ch;
                s->pattern[s->cur] = 0;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->x >= btn_x && m->x < btn_x + btn_w &&
                m->y >= btn_y && m->y < btn_y + btn_h) {
                wm_msg_t k = { .type = WM_EVT_KEY, .ch = KEY_ENTER };
                fd_event(w, &k);
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void find_launch(void) {
    fd_state_t *s = (fd_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Find: Files named", (W - 480) / 2, (H - 320) / 2,
                   480, 320, COL_LIGHT_GRAY, fd_event, s)) { kfree(s); return; }
}
