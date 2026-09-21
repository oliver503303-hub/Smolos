// SmolOS — Notepad. Edit a text file in the ramfs.
//
// Features:
//   - cursor + insert mode editing in a wrapping monospace buffer
//   - File menu (New, Open..., Save, Save As..., Close)
//   - Edit menu (Cut/Copy/Paste — minimal stubs, time on the line)
//   - status bar shows row/col + filename
// Tested up to 4 KiB files (ramfs limit).

#include "kernel.h"
#include "wm.h"

#define NP_BUFSZ      4096
#define NP_TITLE_LEN  WM_TITLE_LEN
#define NP_MENU_H     20

typedef struct {
    char     buf[NP_BUFSZ];
    int      len;
    int      cur;            // byte offset of caret
    int      sel_anchor;     // -1 if no selection
    int      modified;
    int      menu_open;      // 0 = none, 1 = File, 2 = Edit, 3 = Help
    char     filename[FS_MAX_NAME];
    int      scroll;         // first visible line
} np_state_t;

static void np_caret_rowcol(np_state_t *s, int *row, int *col) {
    int r = 0, c = 0;
    for (int i = 0; i < s->cur && i < s->len; i++) {
        if (s->buf[i] == '\n') { r++; c = 0; }
        else c++;
    }
    *row = r; *col = c;
}

static void np_insert(np_state_t *s, char ch) {
    if (s->len >= NP_BUFSZ - 1) return;
    if (s->cur < s->len) {
        memmove(&s->buf[s->cur + 1], &s->buf[s->cur], s->len - s->cur);
    }
    s->buf[s->cur++] = ch;
    s->len++;
    s->buf[s->len] = 0;
    s->modified = 1;
}

static void np_backspace(np_state_t *s) {
    if (s->cur == 0) return;
    if (s->cur < s->len) {
        memmove(&s->buf[s->cur - 1], &s->buf[s->cur], s->len - s->cur);
    }
    s->cur--;
    s->len--;
    s->buf[s->len] = 0;
    s->modified = 1;
}

static void np_load(np_state_t *s, const char *name) {
    int n = fs_read(name, s->buf, NP_BUFSZ - 1);
    if (n < 0) n = 0;
    s->len = n;
    s->buf[n] = 0;
    s->cur = 0;
    s->scroll = 0;
    s->modified = 0;
    int k = 0;
    while (name[k] && k < (int)sizeof(s->filename) - 1) { s->filename[k] = name[k]; k++; }
    s->filename[k] = 0;
}

static void np_save(np_state_t *s) {
    if (!s->filename[0]) return;
    fs_write(s->filename, s->buf, s->len);
    s->modified = 0;
}

// ---------- Drawing ----------
#define LINE_H   12
#define COL_W    8

// Display row of the caret, using the same soft-wrap rule as np_draw.
static int np_caret_display_row(np_state_t *s, int max_cols) {
    int row = 0, col = 0;
    for (int i = 0; i < s->cur && i < s->len; i++) {
        if (s->buf[i] == '\n') { row++; col = 0; continue; }
        if (max_cols > 1 && col >= max_cols - 1) { row++; col = 0; }
        else col++;
    }
    return row;
}

// Scroll the text pane so the caret's row stays visible.
static void np_follow_caret(window_t *w, np_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cx; (void)cy;
    int th = ch - NP_MENU_H - 28;
    int tw = cw - 12;
    int max_rows = th / LINE_H;
    int max_cols = tw / COL_W;
    if (max_rows < 1) max_rows = 1;
    int row = np_caret_display_row(s, max_cols);
    if (row < s->scroll) s->scroll = row;
    if (row >= s->scroll + max_rows) s->scroll = row - max_rows + 1;
    if (s->scroll < 0) s->scroll = 0;
}

static void np_draw_menu(window_t *w, np_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, NP_MENU_H, COL_LIGHT_GRAY);
    wm_draw_separator_h(cx, cy + NP_MENU_H, cw);

    static const char *items[] = {"File", "Edit", "Help"};
    int x = cx + 4;
    for (int i = 0; i < 3; i++) {
        int tw = gfx_text_width(items[i], 1) + 12;
        int hot = (s->menu_open == i + 1);
        if (hot) wm_draw_panel_sunken(x, cy + 2, tw, NP_MENU_H - 4);
        gfx_text(x + 6, cy + 5, items[i],
                 hot ? COL_BLACK : COL_BLACK,
                 hot ? COL_LIGHT_GRAY : COL_LIGHT_GRAY, 1);
        x += tw + 4;
    }

    if (s->menu_open == 1) {
        // File menu
        const char *items_f[] = { "New", "Open...", "Save", "Save As...", "Exit" };
        int mx = cx + 4, my = cy + NP_MENU_H + 1;
        int mw = 130, mh = 5 * 18 + 6;
        wm_draw_panel_raised(mx, my, mw, mh);
        for (int i = 0; i < 5; i++) {
            gfx_text(mx + 10, my + 6 + i * 18, items_f[i], COL_BLACK, COL_LIGHT_GRAY, 1);
        }
    }
}

static int np_event(window_t *w, wm_msg_t *m);

static int np_menu_click(np_state_t *s, int mx, int my, int cx, int cy);

static void np_draw(window_t *w, np_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    np_draw_menu(w, s);

    int tx = cx + 6;
    int ty = cy + NP_MENU_H + 6;
    int th = ch - NP_MENU_H - 28;        // leave room for status bar
    int tw = cw - 12;

    wm_draw_panel_sunken(tx - 2, ty - 2, tw + 4, th + 4);
    gfx_fill(tx, ty, tw, th, COL_WHITE);

    // Render up to N lines starting from s->scroll.
    int row = 0, col = 0;
    int draw_row = 0;
    int max_rows = th / LINE_H;
    int max_cols = tw / COL_W;
    int cur_row = -1, cur_col = -1;
    for (int i = 0; i <= s->len; i++) {
        if (i == s->cur) { cur_row = row; cur_col = col; }
        char ch_ = (i < s->len) ? s->buf[i] : 0;
        if (ch_ == '\n' || !ch_) {
            row++; col = 0;
            if (!ch_) break;
            continue;
        }
        if (row >= s->scroll && draw_row < max_rows && col < max_cols) {
            int dx = tx + col * COL_W + 2;
            int dy = ty + (row - s->scroll) * LINE_H + 2;
            gfx_char(dx, dy, ch_, COL_BLACK, COL_WHITE, 1);
        }
        if (col >= max_cols - 1) {
            // soft wrap
            row++; col = 0;
            if (row - s->scroll >= max_rows) break;
            continue;
        }
        col++;
        draw_row = row - s->scroll;
        if (draw_row >= max_rows) break;
    }

    // caret
    if (cur_row >= s->scroll && cur_row - s->scroll < max_rows && cur_col <= max_cols) {
        int caret_x = tx + cur_col * COL_W + 2;
        int caret_y = ty + (cur_row - s->scroll) * LINE_H + 2;
        gfx_vline(caret_x, caret_y, 10, COL_BLACK);
    }

    // status bar
    int sb_y = cy + ch - 18;
    gfx_fill(cx, sb_y, cw, 18, COL_LIGHT_GRAY);
    wm_draw_separator_h(cx, sb_y, cw);
    int rr, cc;
    np_caret_rowcol(s, &rr, &cc);
    char sb[80];
    ksnprintf(sb, sizeof(sb),
              "  %s%s   Line %d, Col %d   %d bytes",
              s->filename[0] ? s->filename : "(untitled)",
              s->modified ? "*" : "",
              rr + 1, cc + 1, s->len);
    gfx_text(cx + 6, sb_y + 5, sb, COL_BLACK, COL_LIGHT_GRAY, 1);
}

// File menu actions
static np_state_t *g_pending_ns;
static void np_do_open(const char *name, void *user) {
    np_state_t *s = (np_state_t *)user;
    np_load(s, name);
}
static void np_do_saveas(const char *name, void *user) {
    np_state_t *s = (np_state_t *)user;
    int k = 0;
    while (name[k] && k < (int)sizeof(s->filename) - 1) { s->filename[k] = name[k]; k++; }
    s->filename[k] = 0;
    np_save(s);
}

static int np_menu_click(np_state_t *s, int mx, int my, int cx, int cy) {
    // top menu items
    static const char *items[] = {"File", "Edit", "Help"};
    int x = cx + 4;
    for (int i = 0; i < 3; i++) {
        int tw = gfx_text_width(items[i], 1) + 12;
        if (mx >= x && mx < x + tw && my >= cy + 2 && my < cy + NP_MENU_H - 2) {
            s->menu_open = (s->menu_open == i + 1) ? 0 : i + 1;
            return 1;
        }
        x += tw + 4;
    }
    // dropdown rows
    if (s->menu_open == 1) {
        int dmx = cx + 4, dmy = cy + NP_MENU_H + 1;
        int mw = 130;
        if (mx >= dmx && mx < dmx + mw) {
            int off_y = my - dmy - 6;
            if (off_y < 0 || off_y >= 5 * 18) { s->menu_open = 0; return 1; }
            int i = off_y / 18;
            s->menu_open = 0;
            switch (i) {
                case 0: s->len = 0; s->buf[0] = 0; s->cur = 0; s->scroll = 0;
                        s->filename[0] = 0; s->modified = 0; break;
                case 1: g_pending_ns = s; wm_prompt("Open", "File name:", "", np_do_open, s); break;
                case 2:
                    if (!s->filename[0])
                        wm_prompt("Save As", "File name:", "", np_do_saveas, s);
                    else np_save(s);
                    break;
                case 3: wm_prompt("Save As", "File name:", s->filename, np_do_saveas, s); break;
                case 4: /* exit handled by caller (close window) */ return 2;
            }
            return 1;
        }
    }
    if (s->menu_open == 2) {
        wm_msgbox("Edit", "Cut/Copy/Paste are not implemented yet.");
        s->menu_open = 0;
        return 1;
    }
    if (s->menu_open == 3) {
        wm_msgbox("About Notepad", "SmolOS Notepad\nA tiny text editor for the ramfs.");
        s->menu_open = 0;
        return 1;
    }
    if (s->menu_open) { s->menu_open = 0; return 1; }
    return 0;
}

static int np_event(window_t *w, wm_msg_t *m) {
    np_state_t *s = (np_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: np_draw(w, s); return 0;
        case WM_EVT_KEY:
            if (s->menu_open) { s->menu_open = 0; wm_invalidate(w); return 0; }
            if (m->ch == KEY_BACKSPACE) np_backspace(s);
            else if (m->ch == KEY_ENTER) np_insert(s, '\n');
            else if (m->ch == KEY_TAB)   { for (int k = 0; k < 4; k++) np_insert(s, ' '); }
            else if (m->ch >= 0x20 && m->ch <= 0x7E) np_insert(s, m->ch);
            np_follow_caret(w, s);
            wm_invalidate(w);
            return 0;
        case WM_EVT_MOUSE_DOWN: {
            int r = np_menu_click(s, m->x, m->y, cx, cy);
            if (r == 2) { wm_close(w); return 0; }
            if (r) { wm_invalidate(w); return 0; }
            // click in text area -> move caret to nearest position
            int tx = cx + 8, ty = cy + NP_MENU_H + 8;
            int col = (m->x - tx) / COL_W;
            int row = (m->y - ty) / LINE_H + s->scroll;
            // walk buf to find offset for (row, col)
            int r2 = 0, c2 = 0, off = 0;
            for (off = 0; off < s->len; off++) {
                if (r2 == row && c2 == col) break;
                if (s->buf[off] == '\n') {
                    if (r2 == row) break;
                    r2++; c2 = 0;
                } else { c2++; }
            }
            s->cur = off;
            np_follow_caret(w, s);
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE:
            kfree(s);
            return 0;
        default: return 0;
    }
}

void notepad_open_file(const char *name) {
    np_state_t *s = (np_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->sel_anchor = -1;
    if (name) np_load(s, name);
    char title[NP_TITLE_LEN];
    ksnprintf(title, sizeof(title), "Notepad - %s",
              name ? name : "(untitled)");
    if (!wm_create(title, 120, 80, 540, 380, COL_LIGHT_GRAY, np_event, s)) {
        kfree(s);
        return;
    }
}

void notepad_launch(void) { notepad_open_file(0); }
