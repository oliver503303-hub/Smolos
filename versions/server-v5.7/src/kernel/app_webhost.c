// SmolOS — Control Panel > Web Hosting (v5.1).
//
// Turns the web server on and off and edits C:\www\site.cfg: site name,
// port, home page, not-found page, folder listings, request log. Apply
// saves the file and restarts the server so the new settings are used.
// The same settings can be edited by hand in site.cfg (Edit site.cfg
// opens it in Notepad); the page re-reads the file when it gets focus.
//
// v5.2: "Also serve it securely" switches the HTTPS server (the httpsd
// program, service "https") and shows its certificate: who made it and
// its SHA-256 fingerprint, which visitors compare with the one their
// browser shows the first time.

#include "kernel.h"
#include "wm.h"
#include "vfs.h"
#include "httpd.h"
#include "services.h"
#include "users.h"

// v5.4: the settings are for Administrators (site.cfg is theirs in the
// access rules, services.c refuses others); a Standard user sees the page
// and can open C:\www. "Standard users may change the site" lets them
// write C:\www (not site.cfg).
static const char *ADMIN_ONLY = "Only an Administrator can change the web hosting settings.";

extern void explorer_open_folder(const char *path);
extern void notepad_open_file(const char *name);

typedef struct {
    site_cfg_t cfg;          // settings being edited
    int        dirty;        // differs from site.cfg
    int        tick;
} wh_state_t;

#define W_W 500
#define W_H 560
#define W_H_OLD 440          // the window grows downwards: its top stays where it was

// layout (content-relative)
#define ROW_HOST   14
#define ROW_SET    96
#define FIELD_X    150
#define FIELD_W    240
#define FIELD_H    18
#define FIELD_Y(i) (ROW_SET + 24 + (i) * 26)
#define CHECK_Y(i) (ROW_SET + 24 + 4 * 26 + 6 + (i) * 22)
#define BTN_Y      (W_H - 2 * WM_BORDER - WM_TITLE_H - 32)
#define ROW_SEC    (CHECK_Y(2) + 26)
#define SEC_PORT_Y (ROW_SEC + 52)
#define HTTPS_INFO "/system/https/info.txt"

static const char *field_label[4] = { "Site name:", "Port:", "Home page:", "Not-found page:" };

static void draw_check(int x, int y, int on) {
    gfx_fill(x, y, 13, 13, COL_WHITE);
    gfx_rect(x, y, 13, 13, COL_BLACK);
    if (on) {
        for (int i = 0; i < 4; i++) gfx_fill(x + 3 + i, y + 6 + i, 1, 2, COL_BLACK);
        for (int i = 0; i < 5; i++) gfx_fill(x + 6 + i, y + 8 - i, 1, 2, COL_BLACK);
    }
}

static void field_text(const wh_state_t *s, int i, char *out, int cap) {
    switch (i) {
        case 0: ksnprintf(out, cap, "%s", s->cfg.name); break;
        case 1: ksnprintf(out, cap, "%u", (unsigned)s->cfg.port); break;
        case 2: ksnprintf(out, cap, "%s", s->cfg.home); break;
        default: ksnprintf(out, cap, "%s", s->cfg.not_found); break;
    }
}

static const struct { int x, w; const char *label; } g_btn[] = {
    { 10, 70, "Apply" }, { 86, 110, "Open C:\\www" }, { 202, 104, "Edit site.cfg" }, { 312, 80, "View log" },
};
#define NBTN 4

static int g_editing = -1;      // which field the open prompt belongs to

static void field_done(const char *text, void *user) {
    window_t *w = wm_find_by_user(user);
    wh_state_t *s = (wh_state_t *)user;
    int i = g_editing;
    g_editing = -1;
    if (!w || !text) return;
    site_cfg_t c = s->cfg;
    switch (i) {
        case 0: strncpy(c.name, text, sizeof(c.name) - 1); c.name[sizeof(c.name) - 1] = 0; break;
        case 1: {
            uint32_t p = 0; int ok = *text != 0;
            for (const char *q = text; *q; q++) { if (*q < '0' || *q > '9') { ok = 0; break; } p = p * 10 + (uint32_t)(*q - '0'); if (p > 65535) { ok = 0; break; } }
            if (!ok || p == 0) { wm_msgbox("Web Hosting", "The port must be a number from 1 to 65535 (80 is the normal web port)."); return; }
            c.port = (uint16_t)p;
            break;
        }
        case 2: strncpy(c.home, text, sizeof(c.home) - 1); c.home[sizeof(c.home) - 1] = 0; break;
        case 3: strncpy(c.not_found, text, sizeof(c.not_found) - 1); c.not_found[sizeof(c.not_found) - 1] = 0; break;
        case 4: {
            uint32_t p = 0; int ok = *text != 0;
            for (const char *q = text; *q; q++) { if (*q < '0' || *q > '9') { ok = 0; break; } p = p * 10 + (uint32_t)(*q - '0'); if (p > 65535) { ok = 0; break; } }
            if (!ok || p == 0) { wm_msgbox("Web Hosting", "The HTTPS port must be a number from 1 to 65535 (443 is the normal secure port)."); return; }
            c.https_port = (uint16_t)p;
            break;
        }
        default: return;
    }
    char msg[120];
    if (web_config_error(&c, msg, sizeof(msg)) < 0) { wm_msgbox("Web Hosting", msg); return; }
    s->cfg = c;
    s->dirty = 1;
    wm_invalidate(w);
}

static int apply(wh_state_t *s, int quiet) {
    char msg[160];
    if (web_config_error(&s->cfg, msg, sizeof(msg)) < 0) { wm_msgbox("Web Hosting", msg); return -1; }
    if (web_save_config(&s->cfg) < 0) { wm_msgbox("Web Hosting", "Could not save C:\\www\\site.cfg."); return -1; }
    s->dirty = 0;
    httpd_restart();
    services_restart("https");                        // reads site.cfg again (when on)
    if (!quiet) {
        if (httpd_enabled()) ksnprintf(msg, sizeof(msg), "Saved to C:\\www\\site.cfg. The web server was restarted:\n%s", httpd_status());
        else ksnprintf(msg, sizeof(msg), "Saved to C:\\www\\site.cfg.\nTick \"Host this web site\" to start the web server.");
        wm_msgbox("Web Hosting", msg);
    }
    return 0;
}

static int wh_event(window_t *w, wm_msg_t *m) {
    wh_state_t *s = (wh_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int by = cy + ch - 32;
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            int on = services_get("http") == 1;
            draw_check(cx + 14, cy + ROW_HOST, on);
            gfx_text_bold(cx + 34, cy + ROW_HOST, "Host this web site (web server on)", COL_BLACK, 1);
            gfx_text_t(cx + 34, cy + ROW_HOST + 14, "Publishes the files in C:\\www to your network.", 0x404040, 1);
            char st[160];
            ksnprintf(st, sizeof(st), "Status: %s", httpd_status());
            gfx_text_t(cx + 34, cy + ROW_HOST + 30, st, 0x104080, 1);
            uint32_t rq, er; char last[96];
            httpd_stats(&rq, &er, last, sizeof(last));
            if (on && last[0]) {
                char lb[140]; ksnprintf(lb, sizeof(lb), "Last request: %s", last);
                gfx_text_t(cx + 34, cy + ROW_HOST + 44, lb, 0x404040, 1);
            }
            wm_draw_groupbox(cx + 8, cy + ROW_SET, cw - 16, CHECK_Y(2) - ROW_SET + 4,
                             s->dirty ? "Settings (C:\\www\\site.cfg) - not applied yet" : "Settings (C:\\www\\site.cfg)");
            for (int i = 0; i < 4; i++) {
                int fy = cy + FIELD_Y(i);
                gfx_text_t(cx + 20, fy + 5, field_label[i], COL_BLACK, 1);
                wm_draw_field(cx + FIELD_X, fy, i == 1 ? 70 : FIELD_W, FIELD_H);
                char t[80]; field_text(s, i, t, sizeof(t));
                if (i == 3 && !t[0]) strcpy(t, "(built-in page)");
                gfx_text_t(cx + FIELD_X + 4, fy + 5, t, i == 3 && !s->cfg.not_found[0] ? COL_GRAY : COL_BLACK, 1);
            }
            gfx_text_t(cx + FIELD_X + 80, cy + FIELD_Y(1) + 5, "(80 = normal web port)", 0x606060, 1);
            draw_check(cx + 20, cy + CHECK_Y(0), s->cfg.listing);
            gfx_text_t(cx + 40, cy + CHECK_Y(0) + 3, "Show a file list for folders without a home page", COL_BLACK, 1);
            draw_check(cx + 20, cy + CHECK_Y(1), s->cfg.log);
            gfx_text_t(cx + 40, cy + CHECK_Y(1) + 3, "Keep a request log (C:\\system\\web.log)", COL_BLACK, 1);
            draw_check(cx + 20, cy + CHECK_Y(2), users_www_editors());
            gfx_text_t(cx + 40, cy + CHECK_Y(2) + 3, "Standard users may change the files in C:\\www", COL_BLACK, 1);
            if (!users_caller_is_admin()) gfx_text_t(cx + 20, cy + ROW_SET + 12, ADMIN_ONLY, 0xA00000, 1);
            // v5.2: the secure web server
            wm_draw_groupbox(cx + 8, cy + ROW_SEC, cw - 16, 146, "Secure web site (HTTPS)");
            int son = services_get("https") == 1, savail = services_available("https");
            draw_check(cx + 20, cy + ROW_SEC + 18, son);
            gfx_text_bold(cx + 40, cy + ROW_SEC + 18, "Also serve it securely: https:// (TLS 1.2)", savail ? COL_BLACK : COL_GRAY, 1);
            char sst[160];
            ksnprintf(sst, sizeof(sst), "Status: %s", services_status("https"));
            gfx_text_t(cx + 40, cy + ROW_SEC + 34, sst, 0x104080, 1);
            gfx_text_t(cx + 20, cy + SEC_PORT_Y + 5, "HTTPS port:", COL_BLACK, 1);
            wm_draw_field(cx + FIELD_X, cy + SEC_PORT_Y, 70, FIELD_H);
            char hp[12]; ksnprintf(hp, sizeof(hp), "%u", (unsigned)s->cfg.https_port);
            gfx_text_t(cx + FIELD_X + 4, cy + SEC_PORT_Y + 5, hp, COL_BLACK, 1);
            wm_draw_button(cx + cw - 146, cy + SEC_PORT_Y - 2, 128, 22, "New certificate", 0);
            static char info[256];
            uint32_t oldc = cred_enter_system();              // C:\system is Administrators only
            int64_t il = vfs_read_file(HTTPS_INFO, info, sizeof(info) - 1);
            cred_leave(oldc);
            info[il > 0 ? il : 0] = 0;
            char *fp = strchr(info, '\n');
            if (fp) { *fp++ = 0; char *e = strchr(fp, '\n'); if (e) *e = 0; }
            gfx_text_t(cx + 20, cy + SEC_PORT_Y + 30, "Certificate:", COL_BLACK, 1);
            gfx_text_t(cx + 40, cy + SEC_PORT_Y + 44, info[0] ? info : "(made the first time HTTPS is switched on)", 0x404040, 1);
            if (fp && strlen(fp) >= 95) {
                char a[64], b2[64];
                memcpy(a, fp, 48); a[47] = 0;                  // 16 bytes per line: "AB:CD:..."
                strncpy(b2, fp + 48, 63); b2[63] = 0;
                gfx_text_t(cx + 20, cy + SEC_PORT_Y + 60, "SHA-256:", COL_BLACK, 1);
                gfx_text_t(cx + 96, cy + SEC_PORT_Y + 60, a, 0x104080, 1);
                gfx_text_t(cx + 96, cy + SEC_PORT_Y + 72, b2, 0x104080, 1);
            }
            wm_draw_separator_h(cx + 8, by - 6, cw - 16);
            for (int i = 0; i < NBTN; i++) wm_draw_button(cx + g_btn[i].x, by, g_btn[i].w, 22, g_btn[i].label, 0);
            wm_draw_button(cx + cw - 80, by, 70, 22, "Close", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            int mx = m->x - cx, my = m->y - cy;
            if (my >= by - cy && my < by - cy + 22) {
                if (mx >= cw - 80 && mx < cw - 10) {
                    if (s->dirty) {
                        // first Close with unsaved changes only warns
                        wm_msgbox("Web Hosting", "Your changes were not applied. Press Apply to save them, or Close again to discard them.");
                        s->dirty = 0;
                        web_load_config(&s->cfg);
                        wm_invalidate(w);
                        return 0;
                    }
                    wm_close(w);
                    return 0;
                }
                for (int i = 0; i < NBTN; i++) if (mx >= g_btn[i].x && mx < g_btn[i].x + g_btn[i].w) {
                    if (i != 1 && !users_caller_is_admin()) { wm_msgbox("Web Hosting", ADMIN_ONLY); return 0; }
                    if (i == 0) apply(s, 0);
                    else if (i == 1) explorer_open_folder("C:\\www");
                    else if (i == 2) { web_ensure_files(); notepad_open_file("C:\\www\\site.cfg"); }
                    else {
                        vfs_stat_t vs;
                        uint32_t oldc = cred_enter_system();
                        int have = vfs_stat(WEB_LOG_PATH, &vs) == 0;
                        cred_leave(oldc);
                        if (!have) wm_msgbox("Web Hosting", "There is no request log yet.");
                        else notepad_open_file("C:\\system\\web.log");
                    }
                    wm_invalidate(w);
                    return 0;
                }
                return 0;
            }
            {   // v5.4: everything below changes settings
                int any = (mx >= 10 && mx < 320 && my >= ROW_HOST - 2 && my < ROW_HOST + 26) ||
                          (mx >= 16 && mx < 420 && my >= ROW_SET && my < ROW_SEC + 146);
                if (any && !users_caller_is_admin()) { wm_msgbox("Web Hosting", ADMIN_ONLY); return 0; }
            }
            {
                int yy = CHECK_Y(2);
                if (my >= yy - 2 && my < yy + 16 && mx >= 16 && mx < 420) {
                    int r = users_set_www_editors(!users_www_editors());
                    if (r < 0) wm_msgbox("Web Hosting", users_strerror(r));
                    wm_invalidate(w);
                    return 0;
                }
            }
            if (mx >= 10 && mx < 320 && my >= ROW_HOST - 2 && my < ROW_HOST + 26) {
                int on = services_get("http") == 1;
                if (!on && s->dirty && apply(s, 1) < 0) return 0;     // start with the settings on screen
                if (services_set("http", !on) < 0) wm_msgbox("Web Hosting", "Could not save C:\\system\\services.cfg.");
                wm_invalidate(w);
                return 0;
            }
            if (mx >= 16 && mx < 400 && my >= ROW_SEC + 14 && my < ROW_SEC + 34) {
                if (!services_available("https")) { wm_msgbox("Web Hosting", "The secure web server is not included in this build."); return 0; }
                int on = services_get("https") == 1;
                if (!on && s->dirty && apply(s, 1) < 0) return 0;
                if (services_set("https", !on) < 0) wm_msgbox("Web Hosting", "Could not save C:\\system\\services.cfg.");
                wm_invalidate(w);
                return 0;
            }
            if (my >= SEC_PORT_Y && my < SEC_PORT_Y + FIELD_H && mx >= FIELD_X && mx < FIELD_X + 70) {
                char t[16]; ksnprintf(t, sizeof(t), "%u", (unsigned)s->cfg.https_port);
                g_editing = 4;
                wm_prompt("Web Hosting", "HTTPS port (1-65535, 443 is the normal secure port):", t, field_done, s);
                return 0;
            }
            if (my >= SEC_PORT_Y - 2 && my < SEC_PORT_Y + 20 && mx >= cw - 146 && mx < cw - 18) {
                vfs_stat_t st;
                uint32_t oldc = cred_enter_system();             // checked above: an Administrator
                int own = vfs_stat("/system/https/cert.pem", &st) == 0 && vfs_stat("/system/https/auto.txt", &st) < 0;
                cred_leave(oldc);
                if (own) {
                    wm_msgbox("Web Hosting", "This computer uses your own certificate (C:\\system\\https\\cert.pem and key.pem). "
                                             "Replace those files, or delete them to go back to a certificate made here.");
                    return 0;
                }
                oldc = cred_enter_system();
                vfs_unlink("/system/https/cert.pem");
                vfs_unlink("/system/https/key.pem");
                vfs_unlink("/system/https/auto.txt");
                vfs_unlink(HTTPS_INFO);
                cred_leave(oldc);
                services_restart("https");
                wm_msgbox("Web Hosting", services_get("https") == 1 ?
                          "A new key and certificate are being made. Browsers that remembered the old one will warn again: "
                          "compare the new fingerprint shown here." :
                          "The old certificate was deleted. A new one is made when you switch HTTPS on.");
                wm_invalidate(w);
                return 0;
            }
            for (int i = 0; i < 4; i++) {
                int fy = FIELD_Y(i);
                if (my >= fy && my < fy + FIELD_H && mx >= FIELD_X && mx < FIELD_X + (i == 1 ? 70 : FIELD_W)) {
                    static const char *prompt[4] = { "Name of your site:", "Port (1-65535, 80 is the normal web port):",
                                                     "Home page file in C:\\www:", "Not-found page file (empty = built-in page):" };
                    char t[80]; field_text(s, i, t, sizeof(t));
                    g_editing = i;
                    wm_prompt("Web Hosting", prompt[i], t, field_done, s);
                    return 0;
                }
            }
            for (int i = 0; i < 2; i++) {
                int yy = CHECK_Y(i);
                if (my >= yy - 2 && my < yy + 16 && mx >= 16 && mx < 420) {
                    if (i == 0) s->cfg.listing = !s->cfg.listing; else s->cfg.log = !s->cfg.log;
                    s->dirty = 1;
                    wm_invalidate(w);
                    return 0;
                }
            }
            return 0;
        }
        case WM_EVT_FOCUS:
            if (!s->dirty) web_load_config(&s->cfg);     // pick up hand edits of site.cfg
            wm_invalidate(w);
            return 0;
        case WM_EVT_TIMER:
            if (++s->tick % 10 == 0) wm_invalidate(w);   // status line once a second
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void webhost_launch(void) {
    window_t *old = 0;
    for (int i = 0; i < wm_window_count(); i++) {
        window_t *w = wm_window_at(i);
        if (w && w->used && w->on_event == wh_event) { old = w; break; }
    }
    if (old) { wm_focus(old); return; }
    wh_state_t *s = (wh_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    web_ensure_files();
    web_load_config(&s->cfg);
    int W = (int)gfx_w(), H = (int)gfx_h();
    int y = (H - W_H_OLD) / 2 - 10;
    if (y + W_H > H - WM_TASKBAR_H) y = H - WM_TASKBAR_H - W_H;
    if (y < 0) y = 0;
    if (!wm_create("Web Hosting", (W - W_W) / 2, y, W_W, W_H, COL_LIGHT_GRAY, wh_event, s)) { kfree(s); return; }
}
