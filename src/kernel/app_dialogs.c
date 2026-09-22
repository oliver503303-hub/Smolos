// SmolOS — assorted dialog-style apps:
//   About SmolOS, Run..., Help, Control Panel, Display Properties.
// Most are mini-windows with a few buttons.

#include "kernel.h"
#include "wm.h"
#include "smolos/version.h"

extern void display_launch(void);
extern void network_launch(void);
extern void recyclebin_launch(void);
extern void clock_launch(void);
extern void find_launch(void);
extern void about_launch(void);

// ----------- About -----------
typedef struct { int dummy; } about_state_t;

static int about_event(window_t *w, wm_msg_t *m) {
    about_state_t *s = (about_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int bw = 80, bh = 26;
    int bx = cx + cw - bw - 14, by = cy + ch - bh - 14;
    switch (m->type) {
        case WM_EVT_PAINT:
            // Blue orb logo tile on the left.
            gfx_fill_round(cx + 14, cy + 14, 80, 80, 8, 0x1E5CD8);
            gfx_gradient_v_round(cx + 16, cy + 16, 76, 76, 8, 3, 0x6FB8FF, 0x1A4FC0);
            gfx_text_t(cx + 42, cy + 42, "S", COL_WHITE, 3);
            gfx_text(cx + 110, cy + 18, SMOLOS_NAME, COL_BLACK, w->bg, 2);
            {
                char ver_line[64];
                ksnprintf(ver_line, sizeof(ver_line),
                          "%s - %s (build %s)",
                          SMOLOS_VERSION_TAG, SMOLOS_EDITION_DESKTOP,
                          SMOLOS_BUILD_DATE);
                gfx_text(cx + 110, cy + 40, ver_line, COL_BLACK, w->bg, 1);
            }
            gfx_text(cx + 110, cy + 56, "(C) 2026 Oliver", COL_BLACK, w->bg, 1);
            wm_draw_separator_h(cx + 14, cy + 110, cw - 28);
            gfx_text(cx + 14, cy + 124, "Classic-XP-inspired theme; not affiliated with Microsoft.",
                     COL_BLACK, w->bg, 1);
            gfx_text(cx + 14, cy + 138, "MIT license. Source on GitHub.", COL_BLACK, w->bg, 1);
            wm_draw_separator_h(cx + 14, cy + 168, cw - 28);
            gfx_text(cx + 14, cy + 180, "Memory:", COL_BLACK, w->bg, 1);
            char buf[80];
            uint64_t fr = pmm_free_count_frames();
            uint64_t tt = pmm_total_frames();
            ksnprintf(buf, sizeof(buf),
                      "%lu free / %lu total (%lu MiB free)",
                      (unsigned long)fr, (unsigned long)tt,
                      (unsigned long)((fr * PAGE_SIZE) >> 20));
            gfx_text(cx + 80, cy + 180, buf, COL_BLACK, w->bg, 1);
            wm_draw_button(bx, by, bw, bh, "OK", 0);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->x >= bx && m->x < bx + bw &&
                m->y >= by && m->y < by + bh) wm_close(w);
            return 0;
        case WM_EVT_KEY:
            if (m->ch == KEY_ENTER || m->ch == KEY_ESC) wm_close(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void about_launch(void) {
    about_state_t *s = (about_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("About SmolOS", (W - 420) / 2, (H - 240) / 2,
              420, 240, COL_LIGHT_GRAY, about_event, s)) kfree(s);   // 17th window: no slot
}

// ----------- Run... -----------
static void run_invoke(const char *what, void *user) {
    (void)user;
    const wm_app_t *app = wm_app_find(what);
    if (!app) {
        // "name args": a program from the app pack runs as a process.
        char exe[32]; const char *sp = strchr(what, ' ');
        size_t n = sp ? (size_t)(sp - what) : strlen(what);
        if (n >= sizeof(exe)) n = sizeof(exe) - 1;
        memcpy(exe, what, n); exe[n] = 0;
        const uint8_t *pd; uint32_t psz;
        if (pak_find(exe, &pd, &psz) == 0) {
            while (sp && *sp == ' ') sp++;
            if (proc_spawn(exe, sp ? sp : "", 0) > 0) return;
        }
        char buf[120];
        ksnprintf(buf, sizeof(buf),
                  "Cannot find the program '%s'.\n"
                  "Try typing one of:\n  Notepad, Calculator, Paint,\n  "
                  "Minesweeper, Solitaire, Explorer.", what);
        wm_msgbox("Run", buf);
        return;
    }
    wm_app_launch(app);
}

void run_launch(void) {
    wm_prompt("Run",
              "Type the name of a program to run.",
              "Notepad", run_invoke, 0);
}

// ----------- Help -----------
typedef struct { int dummy; } hl_state_t;
static int hl_event(window_t *w, wm_msg_t *m) {
    hl_state_t *s = (hl_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    char ver_line[80];
    ksnprintf(ver_line, sizeof(ver_line),
              "SmolOS %s %s (build %s)",
              SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG, SMOLOS_BUILD_DATE);

    const char *help_lines[] = {
        "Welcome to SmolOS Help.",
        ver_line,
        "",
        "  - Click Start to open the menu.",
        "  - Programs lists every app on this system.",
        "  - Open Notepad to edit text files saved in the ramfs.",
        "  - Open Explorer to browse the C: drive.",
        "  - Try Minesweeper or Solitaire under Games.",
        "  - Right-click on the desktop for a context menu.",
        "  - Type 'help' in the Terminal for a command list.",
        "  - Press Ctrl+Alt+Del for a task list (panic).",
        "",
        "Keyboard shortcuts:",
        "  Enter    confirm dialog",
        "  Esc      cancel / close",
        "  Tab      switch field (in some dialogs)",
        "",
        "About: see Settings -> About in the Start menu.",
        0,
    };

    switch (m->type) {
        case WM_EVT_PAINT: {
            wm_draw_panel_sunken(cx + 8, cy + 8, cw - 16, ch - 16);
            gfx_fill(cx + 10, cy + 10, cw - 20, ch - 20, COL_WHITE);
            int y = cy + 16;
            for (int i = 0; help_lines[i]; i++) {
                gfx_text(cx + 18, y, help_lines[i], COL_BLACK, COL_WHITE, 1);
                y += 12;
            }
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}
void help_launch(void) {
    hl_state_t *s = (hl_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("SmolOS Help", (W - 460) / 2, (H - 300) / 2,
              460, 300, COL_LIGHT_GRAY, hl_event, s)) kfree(s);   // 17th window: no slot
}

extern void services_launch(void);
// ----------- Control Panel -----------
typedef struct { int dummy; } cp_state_t;
typedef struct {
    const char *name;
    color_t     face;
    void      (*launch)(void);
} cp_applet_t;

static int cp_event(window_t *w, wm_msg_t *m) {
    cp_state_t *s = (cp_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    static cp_applet_t applets[] = {
        {"Display",        COL_BLUE,    display_launch},
        {"Sounds",         COL_YELLOW,  0},
        {"Keyboard",       COL_LIGHT_GRAY, 0},
        {"Mouse",          COL_GRAY,    0},
        {"Network",        COL_GREEN,   network_launch},
        {"Services",       0x2E8B57,    services_launch},
        {"System",         COL_RED,     about_launch},
        {"Add/Remove",     COL_LIGHT_GRAY, 0},
        {"Date/Time",      COL_ELECTRIC, clock_launch},
        {"Recycle",        COL_GRAY,    recyclebin_launch},
        {"Find",           COL_YELLOW,  find_launch},
    };
    int per_row = 5;
    int n = sizeof(applets) / sizeof(applets[0]);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            for (int i = 0; i < n; i++) {
                int xx = cx + 16 + (i % per_row) * 80;
                int yy = cy + 16 + (i / per_row) * 90;
                gfx_fill(xx + 16, yy, 40, 40, applets[i].face);
                gfx_bevel(xx + 16, yy, 40, 40, false);
                gfx_text_t(xx, yy + 50, applets[i].name, COL_BLACK, 1);
            }
            return 0;
        }
        case WM_EVT_MOUSE_DOWN:
            for (int i = 0; i < n; i++) {
                int xx = cx + 16 + (i % per_row) * 80;
                int yy = cy + 16 + (i / per_row) * 90;
                if (m->x >= xx + 8 && m->x < xx + 72 &&
                    m->y >= yy && m->y < yy + 64) {
                    if (applets[i].launch) applets[i].launch();
                    else wm_msgbox(applets[i].name, "This applet is not implemented yet.");
                    return 0;           // one applet per click
                }
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}
void controlpanel_launch(void) {
    cp_state_t *s = (cp_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Control Panel", (W - 460) / 2, (H - 240) / 2,
              460, 240, COL_LIGHT_GRAY, cp_event, s)) kfree(s);   // 17th window: no slot
}

// ----------- Display Properties -----------
typedef struct {
    int  tab;            // 0 Background, 1 Screen Saver, 2 Appearance, 3 Settings
    int  bg_choice;      // 0..3
} disp_state_t;

static const char *bg_names[] = { "(None)", "Rolling Hills (CC0)", "Bricks", "Stars" };

static int disp_event(window_t *w, wm_msg_t *m) {
    disp_state_t *s = (disp_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    static const char *tabs[] = { "Background", "Screen Saver", "Appearance", "Settings" };
    int tab_h = 22;
    int btn_w = 70;
    int ok_x  = cx + cw - btn_w * 3 - 32;
    int can_x = ok_x + btn_w + 8;
    int app_x = can_x + btn_w + 8;
    int by    = cy + ch - 30;

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            // tabs
            for (int i = 0; i < 4; i++) {
                int tx = cx + 8 + i * 90;
                int active = (s->tab == i);
                if (active) wm_draw_panel_raised(tx, cy + 8, 86, tab_h);
                else        wm_draw_panel_sunken(tx, cy + 8, 86, tab_h);
                gfx_text(tx + 6, cy + 14, tabs[i], COL_BLACK, COL_LIGHT_GRAY, 1);
            }
            int body_y = cy + 8 + tab_h;
            wm_draw_panel_raised(cx + 8, body_y, cw - 16, ch - 64 - tab_h);
            // body content per tab
            if (s->tab == 0) {
                gfx_text(cx + 24, body_y + 14, "Wallpaper:", COL_BLACK, COL_LIGHT_GRAY, 1);
                for (int i = 0; i < 4; i++) {
                    int by2 = body_y + 36 + i * 22;
                    int ck = (s->bg_choice == i);
                    gfx_fill(cx + 30, by2, 12, 12, COL_WHITE);
                    gfx_rect(cx + 30, by2, 12, 12, COL_BLACK);
                    if (ck) gfx_fill(cx + 33, by2 + 3, 6, 6, COL_BLUE);
                    gfx_text(cx + 50, by2 + 2, bg_names[i], COL_BLACK, COL_LIGHT_GRAY, 1);
                }
                // sample preview
                int px = cx + 220, py = body_y + 14, pw = 160, ph = 110;
                wm_draw_panel_sunken(px, py, pw, ph);
                color_t fill = COL_TEAL;
                if (s->bg_choice == 1) fill = 0x008080;
                if (s->bg_choice == 2) fill = 0x800000;
                if (s->bg_choice == 3) fill = 0x000020;
                gfx_fill(px + 2, py + 2, pw - 4, ph - 4, fill);
                if (s->bg_choice == 3) {
                    for (int k = 0; k < 40; k++) {
                        int sx2 = (k * 53 + 17) % (pw - 6);
                        int sy2 = (k * 31 + 11) % (ph - 6);
                        gfx_put_px(px + 3 + sx2, py + 3 + sy2, COL_WHITE);
                    }
                }
            } else if (s->tab == 1) {
                gfx_text(cx + 24, body_y + 14,
                         "Screen Saver: (None)\nWait: 10 minutes",
                         COL_BLACK, COL_LIGHT_GRAY, 1);
            } else if (s->tab == 2) {
                gfx_text(cx + 24, body_y + 14,
                         "Scheme: SmolOS Blue (Luna-inspired)",
                         COL_BLACK, COL_LIGHT_GRAY, 1);
            } else {
                gfx_text(cx + 24, body_y + 14,
                         "Resolution: VESA linear framebuffer",
                         COL_BLACK, COL_LIGHT_GRAY, 1);
                char buf[80];
                ksnprintf(buf, sizeof(buf), "%ux%u, %u bpp",
                          gfx_w(), gfx_h(), 32);
                gfx_text(cx + 24, body_y + 30, buf, COL_BLACK, COL_LIGHT_GRAY, 1);
            }
            wm_draw_button(ok_x,  by, btn_w, 24, "OK", 0);
            wm_draw_button(can_x, by, btn_w, 24, "Cancel", 0);
            wm_draw_button(app_x, by, btn_w, 24, "Apply", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            for (int i = 0; i < 4; i++) {
                int tx = cx + 8 + i * 90;
                if (m->x >= tx && m->x < tx + 86 &&
                    m->y >= cy + 8 && m->y < cy + 8 + tab_h) {
                    s->tab = i;
                    wm_invalidate(w);
                    return 0;
                }
            }
            // OK / Cancel close
            if (m->y >= by && m->y < by + 24) {
                if (m->x >= ok_x  && m->x < ok_x + btn_w)  { wm_close(w); return 0; }
                if (m->x >= can_x && m->x < can_x + btn_w) { wm_close(w); return 0; }
                if (m->x >= app_x && m->x < app_x + btn_w) { wm_invalidate(w); return 0; }
            }
            // background radio buttons
            int body_y = cy + 8 + tab_h;
            if (s->tab == 0) {
                for (int i = 0; i < 4; i++) {
                    int by2 = body_y + 36 + i * 22;
                    if (m->x >= cx + 30 && m->x < cx + 200 &&
                        m->y >= by2 && m->y < by2 + 12) {
                        s->bg_choice = i;
                        wm_invalidate(w);
                    }
                }
            }
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}
void display_launch(void) {
    disp_state_t *s = (disp_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->tab = 0;
    s->bg_choice = 1;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Display Properties", (W - 480) / 2, (H - 320) / 2,
              480, 320, COL_LIGHT_GRAY, disp_event, s)) kfree(s);   // 17th window: no slot
}
