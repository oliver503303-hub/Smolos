// SmolOS - Files: a disk-aware file browser. Shows what's stored in
// SmolFS (or the ramfs fallback), with size + modified time, plus
// total disk usage at the bottom. Lets you delete a selected file.

#include "kernel.h"
#include "vfs.h"
#include "wm.h"

typedef struct {
    int sel;
    int scroll;
    int last_count;
} fb_state_t;

static const char *month_short(int m) {
    static const char *n[12] = { "Jan","Feb","Mar","Apr","May","Jun",
                                  "Jul","Aug","Sep","Oct","Nov","Dec" };
    if (m < 1 || m > 12) return "???";
    return n[m - 1];
}

static void unix_to_civil(uint64_t t, int *y, int *m, int *d,
                          int *hh, int *mm) {
    uint64_t days = t / 86400;
    uint64_t rem  = t % 86400;
    *hh = (int)(rem / 3600);
    *mm = (int)((rem / 60) % 60);

    int64_t z = (int64_t)days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe/1460 + doe/36524 - doe/146096) / 365;
    int64_t  yr  = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365*yoe + yoe/4 - yoe/100);
    uint64_t mp  = (5*doy + 2)/153;
    uint64_t day = doy - (153*mp + 2)/5 + 1;
    uint64_t mn  = mp < 10 ? mp + 3 : mp - 9;
    if (mn <= 2) yr += 1;
    *y = (int)yr; *m = (int)mn; *d = (int)day;
}

static void format_mtime(uint32_t t, char *out, int cap) {
    if (t == 0) { ksnprintf(out, cap, "--"); return; }
    int y, mo, d, hh, mm;
    unix_to_civil(t, &y, &mo, &d, &hh, &mm);
    ksnprintf(out, cap, "%02d %s %d  %02d:%02d", d, month_short(mo), y, hh, mm);
}

static int row_count(void) {
    fs_file_t *files[FS_MAX_FILES];
    return fs_list(files, FS_MAX_FILES);
}

static int fb_event(window_t *w, wm_msg_t *m) {
    fb_state_t *s = (fb_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);

            // toolbar
            int tb = 28;
            gfx_fill(cx, cy, cw, tb, COL_LIGHT_GRAY);
            wm_draw_panel_raised(cx, cy, cw, tb);
            const char *backing = fs_uses_disk()
                ? "Storage: SmolFS on primary IDE disk"
                : "Storage: in-memory ramfs (no disk found)";
            gfx_text(cx + 8, cy + 10, backing,
                     COL_BLACK, COL_LIGHT_GRAY, 1);

            // column headers
            int hy = cy + tb + 4;
            gfx_text(cx + 12,  hy, "Name",     COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + 220, hy, "Size",     COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + 320, hy, "Modified", COL_BLACK, COL_LIGHT_GRAY, 1);
            wm_draw_separator_h(cx + 8, hy + 12, cw - 16);

            // list
            int ly = hy + 18;
            int row_h = 14;
            int rows  = (ch - (ly - cy) - 36) / row_h;

            fs_file_t *files[FS_MAX_FILES];
            int n = fs_list(files, FS_MAX_FILES);
            s->last_count = n;
            if (s->sel >= n) s->sel = n - 1;
            if (s->sel < 0) s->sel = 0;

            // background panel
            wm_draw_panel_sunken(cx + 8, ly - 2, cw - 16, rows * row_h + 4);
            gfx_fill(cx + 9, ly - 1, cw - 18, rows * row_h + 2, COL_WHITE);

            for (int i = 0; i < n && i < rows; i++) {
                int row_y = ly + i * row_h;
                color_t bg = (i == s->sel) ? 0x000080 : COL_WHITE;
                color_t fg = (i == s->sel) ? COL_WHITE : COL_BLACK;
                if (i == s->sel) gfx_fill(cx + 9, row_y - 1, cw - 18, row_h, bg);

                gfx_text(cx + 12, row_y + 2, files[i]->name, fg, bg, 1);

                char sz[16];
                ksnprintf(sz, sizeof(sz), "%u B", files[i]->size);
                gfx_text(cx + 220, row_y + 2, sz, fg, bg, 1);

                {
                    vfs_stat_t st; char canon[VFS_PATH_MAX];
                    if (vfs_normalize("/", files[i]->name, canon, sizeof(canon)) == 0 && vfs_stat(canon, &st) == 0) {
                        char mt[40];
                        format_mtime(st.mtime, mt, sizeof(mt));
                        gfx_text(cx + 320, row_y + 2, files[i]->is_dir ? "<folder>" : mt, fg, bg, 1);
                    }
                }
            }

            // status bar
            int sb_y = cy + ch - 24;
            wm_draw_panel_sunken(cx + 4, sb_y, cw - 8, 18);
            char status[96];
            if (fs_uses_disk()) {
                ksnprintf(status, sizeof(status),
                          " %d items | %lu MiB free of %lu MiB | FAT32",
                          n, (unsigned long)(vfs_free_bytes() >> 20), (unsigned long)(vfs_total_bytes() >> 20));
            } else {
                ksnprintf(status, sizeof(status),
                          " %d files | RAM-only | reboots wipe", n);
            }
            gfx_text(cx + 8, sb_y + 4, status, COL_BLACK, COL_LIGHT_GRAY, 1);
            return 0;
        }

        case WM_EVT_KEY: {
            int n = row_count();
            if (m->ch == 'j' || m->ch == 'J') { if (s->sel < n - 1) s->sel++; wm_invalidate(w); }
            else if (m->ch == 'k' || m->ch == 'K') { if (s->sel > 0) s->sel--; wm_invalidate(w); }
            else if (m->ch == 'd' || m->ch == 'D') {
                fs_file_t *files[FS_MAX_FILES];
                int got = fs_list(files, FS_MAX_FILES);
                if (s->sel >= 0 && s->sel < got) {
                    fs_unlink(files[s->sel]->name);
                    if (s->sel >= row_count()) s->sel = row_count() - 1;
                    if (s->sel < 0) s->sel = 0;
                }
                wm_invalidate(w);
            } else if (m->ch == 'r' || m->ch == 'R') {
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            int hy   = cy + 28 + 4;
            int ly   = hy + 18;
            int row_h = 14;
            int row = (m->y - ly) / row_h;
            if (row >= 0 && row < row_count()) {
                s->sel = row;
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_TIMER:
            if (s->last_count != row_count()) wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void files_launch(void) {
    fb_state_t *s = (fb_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 560, h = 360;
    if (!wm_create("Files", (W - w) / 2, (H - h) / 2, w, h,
              COL_LIGHT_GRAY, fb_event, s)) kfree(s);   // 17th window: no slot
}
