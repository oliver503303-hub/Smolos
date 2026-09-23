// SmolOS — Windows Explorer (v5.0: folders).
//
// Browses C: through the VFS: toolbar (Up / New Folder / Rename /
// Delete / Views), address bar showing the current folder, a file list
// (double-click opens a folder or a file), status bar with free space.

#include "kernel.h"
#include "wm.h"
#include "vfs.h"

#define EX_TOOL_H 40
#define EX_ADDR_H 24
#define EX_STATUS_H 18
#define ROW_H     20
#define ICON_W_   16
#define EX_MAX    256

extern void notepad_open_file(const char *name);
extern void hexview_open_file(const char *name);
extern void browser_open_file(const char *name);

typedef struct { char name[64]; uint64_t size; uint32_t mtime; uint8_t is_dir; } ex_item_t;

typedef enum { VIEW_LIST, VIEW_DETAILS, VIEW_LARGE } ex_view_t;

typedef struct {
    int       selected;
    int       scroll;
    ex_view_t view;
    char      cwd[VFS_PATH_MAX];       // canonical
    char      addr[VFS_PATH_MAX + 4];  // display form
    int       last_row;
    uint64_t  last_tick;
    ex_item_t items[EX_MAX];
    int       n;
    uint64_t  free_mib, total_mib;
} ex_state_t;

static int ex_cmp(const ex_item_t *a, const ex_item_t *b) {
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    const char *x = a->name, *y = b->name;
    while (*x && *y) {
        int cx = (*x >= 'A' && *x <= 'Z') ? *x + 32 : *x, cy = (*y >= 'A' && *y <= 'Z') ? *y + 32 : *y;
        if (cx != cy) return cx - cy;
        x++; y++;
    }
    return *x - *y;
}

static void ex_refresh(ex_state_t *s) {
    s->n = 0;
    vfs_dirent_t d;
    for (uint32_t i = 0; s->n < EX_MAX; i++) {
        if (vfs_readdir(s->cwd, i, &d) != 0) break;
        ex_item_t *it = &s->items[s->n++];
        strncpy(it->name, d.name, sizeof(it->name) - 1); it->name[sizeof(it->name) - 1] = 0;
        it->size = d.size; it->mtime = d.mtime; it->is_dir = d.is_dir;
    }
    // insertion sort: folders first, then names
    for (int i = 1; i < s->n; i++) {
        ex_item_t t = s->items[i]; int j = i - 1;
        while (j >= 0 && ex_cmp(&s->items[j], &t) > 0) { s->items[j + 1] = s->items[j]; j--; }
        s->items[j + 1] = t;
    }
    vfs_display(s->cwd, s->addr, sizeof(s->addr));
    s->free_mib = vfs_free_bytes() >> 20; s->total_mib = vfs_total_bytes() >> 20;
    if (s->selected >= s->n) s->selected = s->n - 1;
    if (s->scroll > s->n) s->scroll = 0;
}

static void ex_full_path(ex_state_t *s, const ex_item_t *it, char *out, int cap) {
    ksnprintf(out, cap, "%s%s%s", s->cwd, strcmp(s->cwd, "/") ? "/" : "", it->name);
}

static int file_looks_like_text(const char *path) {
    uint8_t buf[256];
    int64_t n = vfs_read_file(path, buf, sizeof(buf));
    if (n <= 0) return 1;
    int printable = 0;
    for (int i = 0; i < n; i++) {
        uint8_t c = buf[i];
        if (c == '\n' || c == '\r' || c == '\t' || (c >= 0x20 && c <= 0x7E)) printable++;
    }
    return printable * 10 >= n * 9;
}

static void ex_set_title(window_t *w, ex_state_t *s) {
    strncpy(w->title, s->addr, WM_TITLE_LEN - 1);
    w->title[WM_TITLE_LEN - 1] = 0;
    wm_invalidate(w);
}

static void ex_open(window_t *w, ex_state_t *s, int idx) {
    if (idx < 0 || idx >= s->n) return;
    ex_item_t *it = &s->items[idx];
    char path[VFS_PATH_MAX];
    ex_full_path(s, it, path, sizeof(path));
    if (it->is_dir) {
        vfs_stat_t st;
        int r = vfs_stat(path, &st);                     // v5.4: someone else's folder, C:\system, ...
        if (r < 0) {
            char msg[VFS_PATH_MAX + 64], disp[VFS_PATH_MAX + 4];
            vfs_display(path, disp, sizeof(disp));
            ksnprintf(msg, sizeof(msg), "%s is not accessible.\n\n%s", disp,
                      r == -VFS_EACCES ? "Access is denied." : vfs_strerror(r));
            wm_msgbox(it->name, msg);
            return;
        }
        strncpy(s->cwd, path, sizeof(s->cwd) - 1);
        s->selected = -1; s->scroll = 0;
        ex_refresh(s); ex_set_title(w, s);
        return;
    }
    char disp[VFS_PATH_MAX + 4];
    vfs_display(path, disp, sizeof(disp));               // "C:\folder\file" in the app's title
    // v5.2: web pages and pictures open in the Web Browser
    const char *dot = 0;
    for (const char *q = it->name; *q; q++) if (*q == '.') dot = q;
    static const char *const web[] = { ".html", ".htm", ".png", ".jpg", ".jpeg", ".gif", ".bmp", 0 };
    for (int i = 0; dot && web[i]; i++) {
        const char *a = dot, *b = web[i];
        while (*a && *b && (*a | 32) == *b) { a++; b++; }
        if (!*a && !*b) { browser_open_file(disp); return; }
    }
    if (file_looks_like_text(path)) notepad_open_file(disp);
    else hexview_open_file(disp);
}

static void ex_up(window_t *w, ex_state_t *s) {
    if (!strcmp(s->cwd, "/")) return;
    char *last = 0;
    for (char *p = s->cwd; *p; p++) if (*p == '/') last = p;
    if (last == s->cwd) last[1] = 0; else *last = 0;
    s->selected = -1; s->scroll = 0;
    ex_refresh(s); ex_set_title(w, s);
}

static int ex_rows_top(const ex_state_t *s, int ly) {
    return ly + (s->view == VIEW_DETAILS ? 22 : 4) - s->scroll * ROW_H;
}

static void ex_pick(window_t *w, ex_state_t *s, int row) {
    if (row < 0 || row >= s->n) return;
    int prev = s->selected;
    s->selected = row;
    uint64_t now = pit_ticks();
    if (s->last_row == row && now - s->last_tick < 50 && prev == row) ex_open(w, s, row);
    s->last_row = row;
    s->last_tick = now;
    wm_invalidate(w);
}

// Prompt callbacks
static void ex_newfolder_done(const char *text, void *user) {
    window_t *w = wm_find_by_user(user);
    if (!w || !text || !*text) return;
    ex_state_t *s = (ex_state_t *)user;
    char path[VFS_PATH_MAX];
    if (vfs_normalize(s->cwd, text, path, sizeof(path)) < 0) return;
    int r = vfs_mkdir(path);
    if (r < 0) wm_msgbox("New Folder", vfs_strerror(r));
    ex_refresh(s); wm_invalidate(w);
}
static void ex_rename_done(const char *text, void *user) {
    window_t *w = wm_find_by_user(user);
    if (!w || !text || !*text) return;
    ex_state_t *s = (ex_state_t *)user;
    if (s->selected < 0 || s->selected >= s->n) return;
    char from[VFS_PATH_MAX], to[VFS_PATH_MAX];
    ex_full_path(s, &s->items[s->selected], from, sizeof(from));
    if (vfs_normalize(s->cwd, text, to, sizeof(to)) < 0) return;
    int r = vfs_rename(from, to);
    if (r < 0) wm_msgbox("Rename", vfs_strerror(r));
    ex_refresh(s); wm_invalidate(w);
}

static void fmt_size(uint64_t b, char *out, int cap) {
    if (b < 1024) ksnprintf(out, cap, "%lu B", (unsigned long)b);
    else if (b < 1024 * 1024) ksnprintf(out, cap, "%lu KB", (unsigned long)((b + 1023) / 1024));
    else ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(b >> 20), (unsigned long)(((b & 0xFFFFF) * 10) >> 20));
}

static void ex_draw(window_t *w, ex_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    // Toolbar
    gfx_fill(cx, cy, cw, EX_TOOL_H, COL_LIGHT_GRAY);
    static const char *btn_labels[] = { "Up", "New Folder", "Rename", "Delete", "Refresh", "Views" };
    int x = cx + 6, y = cy + 4;
    for (int i = 0; i < 6; i++) {
        int bw = i == 1 ? 82 : 58;
        wm_draw_panel_raised(x, y, bw, 32);
        gfx_text(x + 6, y + 12, btn_labels[i], COL_BLACK, COL_LIGHT_GRAY, 1);
        x += bw + 4;
    }

    // Address bar
    int ay = cy + EX_TOOL_H;
    gfx_fill(cx, ay, cw, EX_ADDR_H, COL_LIGHT_GRAY);
    gfx_text(cx + 6, ay + 8, "Address:", COL_BLACK, COL_LIGHT_GRAY, 1);
    wm_draw_field(cx + 70, ay + 4, cw - 80, EX_ADDR_H - 8);
    char addr[70]; strncpy(addr, s->addr, sizeof(addr) - 1); addr[sizeof(addr) - 1] = 0;
    gfx_text(cx + 76, ay + 8, addr, COL_BLACK, COL_WHITE, 1);

    // File list area
    int ly = cy + EX_TOOL_H + EX_ADDR_H;
    int lh = ch - EX_TOOL_H - EX_ADDR_H - EX_STATUS_H;
    gfx_fill(cx, ly, cw, lh, COL_WHITE);
    wm_draw_panel_sunken(cx, ly, cw, lh);

    if (s->view == VIEW_LIST || s->view == VIEW_DETAILS) {
        if (s->view == VIEW_DETAILS) {
            gfx_fill(cx + 2, ly + 2, cw - 4, 18, COL_LIGHT_GRAY);
            gfx_text(cx + 26,           ly + 6, "Name",   COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + cw / 2,       ly + 6, "Size",   COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + cw / 2 + 90,  ly + 6, "Type",   COL_BLACK, COL_LIGHT_GRAY, 1);
        }
        int row_y = ex_rows_top(s, ly);
        for (int i = 0; i < s->n; i++) {
            int yy = row_y + i * ROW_H;
            if (yy < ly + 2 || yy + ROW_H > ly + lh - 2) continue;
            const ex_item_t *it = &s->items[i];
            int hl = (i == s->selected);
            color_t bg = hl ? 0x000080 : COL_WHITE;
            color_t fg = hl ? COL_WHITE : COL_BLACK;
            if (hl) gfx_fill(cx + 2, yy, cw - 4, ROW_H, 0x000080);
            if (it->is_dir) {
                gfx_fill(cx + 6, yy + 5, ICON_W_, ICON_W_ - 4, 0xE8C860);
                gfx_fill(cx + 6, yy + 3, 7, 3, 0xE8C860);
                gfx_rect(cx + 6, yy + 5, ICON_W_, ICON_W_ - 4, 0x806020);
            } else {
                gfx_fill(cx + 7, yy + 2, ICON_W_ - 2, ICON_W_, COL_WHITE);
                gfx_rect(cx + 7, yy + 2, ICON_W_ - 2, ICON_W_, COL_BLACK);
                gfx_hline(cx + 10, yy + 7, 8, 0x808080); gfx_hline(cx + 10, yy + 10, 8, 0x808080); gfx_hline(cx + 10, yy + 13, 6, 0x808080);
            }
            char nm[40]; strncpy(nm, it->name, sizeof(nm) - 1); nm[sizeof(nm) - 1] = 0;
            gfx_text(cx + 26, yy + 4, nm, fg, bg, 1);
            if (s->view == VIEW_DETAILS) {
                char buf[24];
                if (it->is_dir) buf[0] = 0; else fmt_size(it->size, buf, sizeof(buf));
                gfx_text(cx + cw / 2, yy + 4, buf, fg, bg, 1);
                const char *type = "File";
                if (it->is_dir) type = "File Folder";
                else {
                    const char *dot = 0; for (const char *p = it->name; *p; p++) if (*p == '.') dot = p;
                    if (dot && (!strcmp(dot, ".txt") || !strcmp(dot, ".TXT"))) type = "Text Document";
                    else if (dot && (!strcmp(dot, ".html") || !strcmp(dot, ".htm"))) type = "Web Page";
                    else if (dot && (!strcmp(dot, ".cfg") || !strcmp(dot, ".ini"))) type = "Settings";
                }
                gfx_text(cx + cw / 2 + 90, yy + 4, type, fg, bg, 1);
            }
        }
    } else if (s->view == VIEW_LARGE) {
        int per_row = (cw - 16) / 80;
        if (per_row < 1) per_row = 1;
        for (int i = 0; i < s->n; i++) {
            int row = i / per_row, col = i % per_row;
            int xx = cx + 8 + col * 80;
            int yy = ly + 8 + row * 80;
            if (yy + 80 > ly + lh) continue;
            if (i == s->selected) gfx_fill(xx - 2, yy - 2, 64, 80, 0x000080);
            gfx_fill(xx + 8, yy, 48, 56, s->items[i].is_dir ? 0xE8C860 : COL_LIGHT_GRAY);
            gfx_bevel(xx + 8, yy, 48, 56, false);
            char nm[10]; strncpy(nm, s->items[i].name, 9); nm[9] = 0;
            gfx_text(xx, yy + 60, nm,
                     i == s->selected ? COL_WHITE : COL_BLACK,
                     i == s->selected ? 0x000080 : COL_WHITE, 1);
        }
    }

    // Status bar
    int sb_y = cy + ch - EX_STATUS_H;
    gfx_fill(cx, sb_y, cw, EX_STATUS_H, COL_LIGHT_GRAY);
    wm_draw_separator_h(cx, sb_y, cw);
    char status[120];
    ksnprintf(status, sizeof(status), "  %d object(s)   |   %lu MB free of %lu MB   |   %s",
              s->n, (unsigned long)s->free_mib, (unsigned long)s->total_mib, vfs_volume_name());
    gfx_text(cx + 6, sb_y + 5, status, COL_BLACK, COL_LIGHT_GRAY, 1);
}

static int ex_event(window_t *w, wm_msg_t *m) {
    ex_state_t *s = (ex_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: ex_draw(w, s); return 0;
        case WM_EVT_MOUSE_DOWN: {
            int x = cx + 6, y = cy + 4;
            for (int i = 0; i < 6; i++) {
                int bw = i == 1 ? 82 : 58;
                if (m->x >= x && m->x < x + bw && m->y >= y && m->y < y + 32) {
                    switch (i) {
                        case 0: ex_up(w, s); break;
                        case 1: wm_prompt("New Folder", "Name of the new folder:", "New Folder", ex_newfolder_done, s); break;
                        case 2:
                            if (s->selected >= 0 && s->selected < s->n)
                                wm_prompt("Rename", "New name:", s->items[s->selected].name, ex_rename_done, s);
                            break;
                        case 3:
                            if (s->selected >= 0 && s->selected < s->n) {
                                char path[VFS_PATH_MAX];
                                ex_full_path(s, &s->items[s->selected], path, sizeof(path));
                                int r = s->items[s->selected].is_dir ? vfs_rmdir(path) : vfs_unlink(path);
                                if (r < 0) wm_msgbox("Delete", vfs_strerror(r));
                                ex_refresh(s);
                            }
                            break;
                        case 4: ex_refresh(s); break;
                        case 5: s->view = (s->view + 1) % 3; break;
                    }
                    wm_invalidate(w);
                    return 0;
                }
                x += bw + 4;
            }
            int ly = cy + EX_TOOL_H + EX_ADDR_H;
            int lh = ch - EX_TOOL_H - EX_ADDR_H - EX_STATUS_H;
            if (m->y >= ly && m->y < ly + lh) {
                if (s->view == VIEW_LARGE) {
                    int per_row = (cw - 16) / 80;
                    if (per_row < 1) per_row = 1;
                    int ox = m->x - (cx + 8);
                    int oy = m->y - (ly + 8);
                    if (ox < 0 || oy < 0) return 0;
                    int col = ox / 80, row = oy / 80;
                    if (col >= per_row) return 0;
                    if (ly + 8 + row * 80 + 80 > ly + lh) return 0;
                    ex_pick(w, s, row * per_row + col);
                } else {
                    int off = m->y - ex_rows_top(s, ly);
                    if (off < 0) return 0;
                    ex_pick(w, s, off / ROW_H);
                }
            }
            return 0;
        }
        case WM_EVT_KEY: {
            int lh = ch - EX_TOOL_H - EX_ADDR_H - EX_STATUS_H;
            int vis = (lh - 24) / ROW_H; if (vis < 1) vis = 1;
            if (m->ch == KEY_ENTER) ex_open(w, s, s->selected);
            else if (m->ch == KEY_BACKSPACE) ex_up(w, s);
            else if (m->ch == KEY_DOWN && s->selected < s->n - 1) { s->selected++; if (s->selected >= s->scroll + vis) s->scroll++; }
            else if (m->ch == KEY_UP && s->selected > 0) { s->selected--; if (s->selected < s->scroll) s->scroll--; }
            else if (m->ch == KEY_PGDN) { s->scroll += vis; if (s->scroll > s->n - vis) s->scroll = s->n > vis ? s->n - vis : 0; }
            else if (m->ch == KEY_PGUP) { s->scroll -= vis; if (s->scroll < 0) s->scroll = 0; }
            else if (m->ch == KEY_DELETE && s->selected >= 0 && s->selected < s->n) {
                char path[VFS_PATH_MAX];
                ex_full_path(s, &s->items[s->selected], path, sizeof(path));
                int r = s->items[s->selected].is_dir ? vfs_rmdir(path) : vfs_unlink(path);
                if (r < 0) wm_msgbox("Delete", vfs_strerror(r));
                ex_refresh(s);
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void explorer_at(const char *canon) {
    ex_state_t *s = (ex_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->selected = -1;
    s->view = VIEW_DETAILS;
    s->last_row = -1;
    strncpy(s->cwd, canon && *canon ? canon : "/", sizeof(s->cwd) - 1);
    ex_refresh(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 620, h = 400;
    window_t *win = wm_create(s->addr, (W - w) / 2 + 30, (H - h) / 2 - 40,
                              w, h, COL_LIGHT_GRAY, ex_event, s);
    if (!win) { kfree(s); return; }
}
void explorer_launch(void) { explorer_at("/"); }
void explorer_open_folder(const char *path) {
    char canon[VFS_PATH_MAX];
    if (vfs_normalize("/", path, canon, sizeof(canon)) < 0) return;
    explorer_at(canon);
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
