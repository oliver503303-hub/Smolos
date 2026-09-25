// SmolOS — WordPad-ish. Notepad+toolbars edition. Bold/italic don't
// actually render differently in the 8x8 font but the buttons toggle.

#include "kernel.h"
#include "wm.h"

#define WP_BUFSZ 4096
#define WP_TB_H   30        // toolbar height
#define WP_FB_H   26        // formatting bar height
#define WP_SB_H   18        // status bar strip
#define WP_LINE_H 12

typedef struct {
    char buf[WP_BUFSZ];
    int  len;
    int  cur;
    int  bold, italic, underline;
    int  align;          // 0 left, 1 center, 2 right
    int  scroll;
    char filename[FS_MAX_NAME];
    int  modified;
} wp_state_t;

static void wp_insert(wp_state_t *s, char ch) {
    if (s->len >= WP_BUFSZ - 1) return;
    if (s->cur < s->len) memmove(&s->buf[s->cur + 1], &s->buf[s->cur], s->len - s->cur);
    s->buf[s->cur++] = ch;
    s->len++;
    s->buf[s->len] = 0;
    s->modified = 1;
}
static void wp_back(wp_state_t *s) {
    if (s->cur == 0) return;
    if (s->cur < s->len) memmove(&s->buf[s->cur - 1], &s->buf[s->cur], s->len - s->cur);
    s->cur--; s->len--; s->buf[s->len] = 0; s->modified = 1;
}

// Row the caret sits on, using the same wrap rule as the paint loop.
static int wp_caret_row(wp_state_t *s, int max_cols) {
    int row = 0, col = 0;
    for (int i = 0; i < s->cur && i < s->len; i++) {
        char c = s->buf[i];
        if (c == '\n') { row++; col = 0; continue; }
        if (col >= max_cols) { row++; col = 0; }
        col++;
    }
    return row;
}

// Scroll the document so the caret's row stays visible.
static void wp_follow_caret(window_t *w, wp_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cx; (void)cy;
    int doc_h   = ch - WP_TB_H - WP_FB_H - WP_SB_H;
    int max_cols = (cw - 28) / 8;
    if (max_cols < 1) max_cols = 1;
    int rows = (doc_h - 12) / WP_LINE_H;
    if (rows < 1) rows = 1;
    int row = wp_caret_row(s, max_cols);
    if (row < s->scroll) s->scroll = row;
    if (row >= s->scroll + rows) s->scroll = row - rows + 1;
    if (s->scroll < 0) s->scroll = 0;
}

static void wp_save(const char *name, void *user) {
    wp_state_t *s = (wp_state_t *)user;
    int k = 0;
    while (name[k] && k < (int)sizeof(s->filename) - 1) { s->filename[k] = name[k]; k++; }
    s->filename[k] = 0;
    fs_write(s->filename, s->buf, s->len);
    s->modified = 0;
}

static int wp_event(window_t *w, wm_msg_t *m) {
    wp_state_t *s = (wp_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    int tb_y = cy;
    int tb_h = WP_TB_H;
    int fb_y = cy + tb_h;
    int fb_h = WP_FB_H;

    static const char *tb_btns[] = { "New", "Open", "Save", "Print", "Cut", "Copy", "Paste" };
    int btn_w = 50;

    int fb_btn_w = 30;
    static const char *fmt_btns[] = { "B", "I", "U", "L", "C", "R" };

    int doc_y = fb_y + fb_h;
    int doc_h = ch - tb_h - fb_h - WP_SB_H;

    switch (m->type) {
        case WM_EVT_PAINT: {
            // toolbar
            gfx_fill(cx, tb_y, cw, tb_h, COL_LIGHT_GRAY);
            for (int i = 0; i < 7; i++) {
                int bx = cx + 6 + i * (btn_w + 2);
                wm_draw_panel_raised(bx, tb_y + 4, btn_w, tb_h - 8);
                gfx_text(bx + 6, tb_y + 11, tb_btns[i], COL_BLACK, COL_LIGHT_GRAY, 1);
            }
            // formatting bar
            gfx_fill(cx, fb_y, cw, fb_h, COL_LIGHT_GRAY);
            int press[6] = { s->bold, s->italic, s->underline,
                             s->align == 0, s->align == 1, s->align == 2 };
            for (int i = 0; i < 6; i++) {
                int bx = cx + 6 + i * (fb_btn_w + 2);
                if (press[i]) wm_draw_panel_sunken(bx, fb_y + 4, fb_btn_w, fb_h - 8);
                else          wm_draw_panel_raised(bx, fb_y + 4, fb_btn_w, fb_h - 8);
                gfx_text(bx + 12, fb_y + 9, fmt_btns[i], COL_BLACK, COL_LIGHT_GRAY, 1);
            }
            // document
            wm_draw_panel_sunken(cx + 6, doc_y, cw - 12, doc_h);
            gfx_fill(cx + 7, doc_y + 1, cw - 14, doc_h - 2, COL_WHITE);
            int line_h = WP_LINE_H;
            int x = cx + 14;
            int doc_bot = doc_y + doc_h - 6;   // last usable text row bottom
            int col = 0, row = 0;
            int max_cols = (cw - 28) / 8;
            if (max_cols < 1) max_cols = 1;
            for (int i = 0; i <= s->len; i++) {
                int y = doc_y + 6 + (row - s->scroll) * line_h;
                if (y + line_h > doc_bot) break;   // no room for another line
                if (i == s->cur && row >= s->scroll)
                    gfx_vline(x + col * 8, y, 10, COL_BLACK);
                if (i == s->len) break;
                char c = s->buf[i];
                if (c == '\n' || col >= max_cols) {
                    row++; col = 0;
                    y = doc_y + 6 + (row - s->scroll) * line_h;
                    if (c == '\n') continue;
                    if (y + line_h > doc_bot) break;
                }
                if (row >= s->scroll) {
                    gfx_char(x + col * 8, y, c, COL_BLACK, COL_WHITE, 1);
                    if (s->underline) gfx_hline(x + col * 8, y + 9, 8, COL_BLACK);
                }
                col++;
            }
            // status bar
            int sb_y = cy + ch - 16;
            gfx_fill(cx, sb_y, cw, 16, COL_LIGHT_GRAY);
            char sb[120];
            ksnprintf(sb, sizeof(sb), "  %s%s   B:%d I:%d U:%d  Align:%d   %d chars",
                      s->filename[0] ? s->filename : "(untitled)",
                      s->modified ? "*" : "",
                      s->bold, s->italic, s->underline, s->align, s->len);
            gfx_text(cx + 6, sb_y + 4, sb, COL_BLACK, COL_LIGHT_GRAY, 1);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            for (int i = 0; i < 7; i++) {
                int bx = cx + 6 + i * (btn_w + 2);
                if (m->x >= bx && m->x < bx + btn_w &&
                    m->y >= tb_y + 4 && m->y < tb_y + tb_h - 4) {
                    if (i == 0) { s->buf[0] = 0; s->len = s->cur = 0; s->scroll = 0;
                                  s->filename[0] = 0; }
                    else if (i == 2) {
                        if (s->filename[0]) { fs_write(s->filename, s->buf, s->len); s->modified = 0; }
                        else wm_prompt("Save As", "Filename:", "doc.txt", wp_save, s);
                    }
                    wm_invalidate(w);
                    return 0;
                }
            }
            for (int i = 0; i < 6; i++) {
                int bx = cx + 6 + i * (fb_btn_w + 2);
                if (m->x >= bx && m->x < bx + fb_btn_w &&
                    m->y >= fb_y + 4 && m->y < fb_y + fb_h - 4) {
                    if (i == 0) s->bold      ^= 1;
                    if (i == 1) s->italic    ^= 1;
                    if (i == 2) s->underline ^= 1;
                    if (i == 3) s->align = 0;
                    if (i == 4) s->align = 1;
                    if (i == 5) s->align = 2;
                    wm_invalidate(w);
                    return 0;
                }
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_BACKSPACE) wp_back(s);
            else if (m->ch == KEY_ENTER) wp_insert(s, '\n');
            else if (m->ch >= 0x20 && m->ch <= 0x7E) wp_insert(s, m->ch);
            wp_follow_caret(w, s);
            wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void wordpad_launch(void) {
    wp_state_t *s = (wp_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("WordPad", (W - 600) / 2, (H - 400) / 2,
                   600, 400, COL_LIGHT_GRAY, wp_event, s)) { kfree(s); return; }
}
