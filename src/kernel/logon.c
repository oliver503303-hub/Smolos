// SmolOS — the Welcome (logon) screen (v5.4).
//
// Runs on the window-manager task whenever nobody is logged on: at boot
// and after Log Off. One tile per account; the selected tile has the
// password box. Keys: type the password, Enter to log on, Up/Down or Tab
// to pick another account. The mouse picks a tile, the green arrow logs
// on, "Turn off computer" asks Turn Off / Restart. While it runs the WM
// task acts as nobody, so nothing on the disk can be read or written
// from here; the password check is users.c's (PBKDF2), and a wrong
// password costs an extra second.

#include "kernel.h"
#include "io.h"
#include "users.h"
#include "session.h"
#include "smolos/version.h"

extern volatile uint64_t g_wm_heartbeat;

#define MAX_TILES  USERS_MAX
#define TILE_H     60
#define TILE_SEL_H 106
#define PW_CAP     60

typedef struct { uint32_t uid; char name[USER_NAME_MAX]; int admin, has_pw; } tile_t;
typedef struct { int x, y, w, h; } rect_t;

static tile_t   g_t[MAX_TILES];
static rect_t   g_r[MAX_TILES];
static int      g_nt, g_sel, g_top;
static char     g_pw[PW_CAP + 1];
static int      g_plen;
static const char *g_err;
static uint32_t g_last_uid;          // pre-selected next time
static rect_t   g_arrow, g_power;
static int      g_confirm_off;       // the Turn Off question is showing

static int in(const rect_t *r, int x, int y) { return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h; }

static void load_tiles(void) {
    g_nt = 0;
    user_info_t u;
    for (int i = 0; g_nt < MAX_TILES && users_at(i, &u); i++) {
        tile_t *t = &g_t[g_nt++];
        t->uid = u.uid; t->admin = u.admin; t->has_pw = u.has_password;
        memcpy(t->name, u.name, sizeof(t->name));
    }
    g_sel = 0;
    for (int i = 0; i < g_nt; i++) if (g_t[i].uid == g_last_uid) g_sel = i;
    g_top = 0;
}

static void clear_pw(void) { explicit_bzero(g_pw, sizeof(g_pw)); g_plen = 0; }

static void draw(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    int band_top = 90, band_bot = 70, mid = W / 2;
    gfx_gradient_v(0, band_top, W, H - band_top - band_bot, COL_XP_WELCOME_A, COL_XP_WELCOME_B);
    gfx_fill(0, 0, W, band_top, COL_XP_WELCOME_BAND);
    gfx_fill(0, band_top, W, 2, COL_XP_WELCOME_LINE);
    gfx_fill(0, H - band_bot, W, band_bot, COL_XP_WELCOME_BAND);
    gfx_fill(0, H - band_bot, W, 2, COL_XP_WELCOME_LINE);
    gfx_fill_round(24, 27, 36, 36, 8, 0x1E5CD8);
    gfx_gradient_v_round(26, 29, 32, 32, 7, 3, 0x6FB8FF, 0x1A4FC0);
    gfx_text_t(37, 41, "S", COL_WHITE, 2);
    gfx_text_bold(72, 36, SMOLOS_NAME, COL_WHITE, 2);
    gfx_text_t(72 + 8 * 2 * 6 + 8, 40, SMOLOS_EDITION_DESKTOP " " SMOLOS_VERSION_TAG, 0xC8D8F8, 1);
    gfx_gradient_v(mid - 1, band_top + 40, 2, H - band_top - band_bot - 80, 0x8FA8E8, 0x6F8CD8);

    gfx_text_t(mid - 300 + 2, H / 2 - 60 + 2, "Welcome", 0x1F3C8C, 4);
    gfx_text_bold(mid - 300, H / 2 - 60, "Welcome", COL_WHITE, 4);
    gfx_text_t(mid - 300, H / 2 - 10, g_nt > 1 ? "To begin, click your user name" : "To begin, type your password", 0xDCE6FA, 1);
    if (users_demo()) gfx_text_t(mid - 300, H / 2 + 8, "(no password is set yet: press Enter)", 0xDCE6FA, 1);

    int tx = mid + 40, tw = W - tx - 30;
    if (tw > 420) tw = 420;
    int top = band_top + 30, bottom = H - band_bot - 30;
    if (!g_nt) {
        gfx_text_t(tx, H / 2 - 20, users_damaged() ? "The account list (C:\\system\\users.cfg)" : "There are no accounts.", 0xFFD060, 1);
        if (users_damaged()) {
            gfx_text_t(tx, H / 2 - 6, "is damaged, so nobody can log on. Start", 0xFFD060, 1);
            gfx_text_t(tx, H / 2 + 8, "from the SmolOS CD to reinstall.", 0xFFD060, 1);
        }
    }
    // how many tiles fit; keep the selected one in view
    int avail = bottom - top, fit = 1 + (avail - TILE_SEL_H) / TILE_H;
    if (fit < 1) fit = 1;
    if (g_sel < g_top) g_top = g_sel;
    if (g_sel >= g_top + fit) g_top = g_sel - fit + 1;
    int shown = g_nt - g_top < fit ? g_nt - g_top : fit;
    int total = shown > 0 ? (shown - 1) * TILE_H + TILE_SEL_H : 0;
    int y = H / 2 - total / 2;
    if (y < top) y = top;
    for (int i = 0; i < MAX_TILES; i++) g_r[i].w = 0;
    g_arrow.w = 0;
    for (int i = g_top; i < g_top + shown; i++) {
        tile_t *t = &g_t[i];
        int sel = i == g_sel, h = sel ? TILE_SEL_H : TILE_H;
        g_r[i].x = tx - 10; g_r[i].y = y; g_r[i].w = tw; g_r[i].h = h - 6;
        if (sel) gfx_fill_round(tx - 10, y, tw, h - 6, 6, 0x4E74D8);
        gfx_fill_round(tx, y + 4, 52, 52, 4, COL_WHITE);
        gfx_fill(tx + 2, y + 6, 48, 48, 0x9CC8F8);
        gfx_image_draw(tx + 2, y + 6, &img_userpic);
        gfx_text_t(tx + 66, y + 10, t->name, COL_WHITE, 2);
        gfx_text_t(tx + 66, y + 30, t->admin ? "Administrator" : "Standard user", 0xC8D8F8, 1);
        if (sel) {
            gfx_text_t(tx + 66, y + 48, t->has_pw ? "Type your password" : "No password: press Enter", COL_WHITE, 1);
            gfx_fill(tx + 66, y + 62, 200, 22, COL_WHITE);
            gfx_rect(tx + 66, y + 62, 200, 22, 0xF0A030);
            char mask[26]; int m = g_plen < 24 ? g_plen : 24;
            for (int k = 0; k < m; k++) mask[k] = '*';
            mask[m] = 0;
            gfx_text(tx + 72, y + 69, mask, COL_BLACK, COL_WHITE, 1);
            gfx_fill(tx + 72 + m * 8, y + 66, 2, 14, COL_BLACK);
            g_arrow.x = tx + 274; g_arrow.y = y + 62; g_arrow.w = 26; g_arrow.h = 22;
            gfx_fill_round(g_arrow.x, g_arrow.y, 26, 22, 4, 0x2E7B1F);
            gfx_gradient_v_round(g_arrow.x + 1, g_arrow.y + 1, 24, 20, 4, 3, 0x6FCF55, 0x2E7B1F);
            for (int k = 0; k < 6; k++) gfx_fill(g_arrow.x + 8 + k, g_arrow.y + 6 + k, 1, 11 - 2 * k, COL_WHITE);
            if (g_err) gfx_text_t(tx + 66, y + h - 2, g_err, 0xFFD060, 1);
        }
        y += h;
    }
    if (g_top > 0) gfx_text_t(tx + tw - 100, top - 16, "more above", 0xC8D8F8, 1);
    if (g_top + shown < g_nt) gfx_text_t(tx + tw - 100, y + 4, "more below", 0xC8D8F8, 1);

    g_power.x = 20; g_power.y = H - band_bot + 22; g_power.w = 170; g_power.h = 26;
    gfx_image_draw(24, H - band_bot + 27, &icon_poweroff_16);
    gfx_text_t(48, H - band_bot + 31, "Turn off computer", COL_WHITE, 1);
    const char *hint = g_nt > 1 ? "Up/Down picks an account, Enter logs on" : "Enter logs on";
    gfx_text_t(W - 8 * (int)strlen(hint) - 24, H - band_bot + 31, hint, 0xC8D8F8, 1);

    if (g_confirm_off) {
        int bw = 380, bh = 90, bx = (W - bw) / 2, by = (H - bh) / 2;
        gfx_fill_round(bx, by, bw, bh, 6, 0x1F3C8C);
        gfx_fill_round(bx + 2, by + 2, bw - 4, bh - 4, 6, COL_XP_WELCOME_BAND);
        gfx_text_bold(bx + 16, by + 16, "Turn off computer", COL_WHITE, 1);
        gfx_text_t(bx + 16, by + 42, "Enter = Turn Off    R = Restart    Esc = Cancel", 0xDCE6FA, 1);
    }
}

static void redraw(void) { cursor_restore(); draw(); cursor_tick(); }

// Enter on the selected account: the uid, or 0 (wrong password: redrawn
// with the message after a second's pause).
static uint32_t try_login(void) {
    if (!g_nt) return 0;
    tile_t *t = &g_t[g_sel];
    int r = users_login_local(t->name, g_pw);
    clear_pw();
    if (r > 0) { g_last_uid = (uint32_t)r; g_err = 0; return (uint32_t)r; }
    kprintf("[logon] wrong password for '%s'\n", t->name);
    g_err = r == USERS_EDAMAGED ? "The account list is damaged." : "The password is incorrect. Try again.";
    redraw();
    task_sleep_ms(1000);                          // keys typed meanwhile stay queued
    return 0;
}

static void pick(int i) {
    if (i < 0 || i >= g_nt || i == g_sel) return;
    g_sel = i; g_err = 0;
    clear_pw();
}

uint32_t logon_run(const char *auto_name) {
    task_set_uid(task_current(), ACC_UID_NOBODY);
    if (auto_name && auto_name[0]) {
        uint32_t u = users_find(auto_name);
        if (u) { g_last_uid = u; return u; }
    }
    load_tiles();
    clear_pw();
    g_err = 0; g_confirm_off = 0;
    kprintf("[logon] Welcome screen: %d account(s)%s\n", g_nt, users_demo() ? " (no accounts made yet)" : "");
    redraw();
    int prev = g_mouse.buttons;
    for (;;) {
        g_wm_heartbeat++;
        int dirty = 0;
        char c;
        while ((c = kbd_poll())) {
            if (g_confirm_off) {
                if (c == KEY_ENTER) { kprintf("[logon] turning the computer off\n"); power_off(); }
                if (c == 'r' || c == 'R') power_reboot();
                if (c == KEY_ESC) { g_confirm_off = 0; dirty = 1; }
                continue;
            }
            if (c == KEY_ENTER) {
                uint32_t u = try_login();
                if (u) return u;
                dirty = 1;
            } else if (c == KEY_UP) { pick(g_sel - 1); dirty = 1; }
            else if (c == KEY_DOWN || c == KEY_TAB) { pick(g_nt ? (g_sel + 1) % g_nt : 0); dirty = 1; }
            else if (c == KEY_BACKSPACE) { if (g_plen > 0) g_pw[--g_plen] = 0; dirty = 1; }
            else if (c == KEY_ESC) { clear_pw(); g_err = 0; dirty = 1; }
            else if (c >= 0x20 && c <= 0x7E && g_plen < PW_CAP) { g_pw[g_plen++] = c; g_pw[g_plen] = 0; dirty = 1; }
        }
        uint64_t fl = irq_save_cli();
        int mx = g_mouse.x, my = g_mouse.y, b = g_mouse.buttons;
        irq_restore(fl);
        if ((b & 1) && !(prev & 1)) {
            if (g_confirm_off) { g_confirm_off = 0; dirty = 1; }
            else if (g_arrow.w && in(&g_arrow, mx, my)) {
                uint32_t u = try_login();
                if (u) return u;
                dirty = 1;
            } else if (in(&g_power, mx, my)) { g_confirm_off = 1; dirty = 1; }
            else for (int i = 0; i < g_nt; i++) if (g_r[i].w && in(&g_r[i], mx, my)) { pick(i); dirty = 1; break; }
        }
        prev = b;
        if (dirty) redraw(); else cursor_tick();
        task_sleep_ms(16);
    }
}
