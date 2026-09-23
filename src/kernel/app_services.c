// SmolOS — Control Panel > Network Services (v5.0).
//
// One switch per thing that answers the network. Everything except the
// ping reply is off until the user turns it on here; the choice is saved
// to C:\system\services.cfg and applied immediately.

#include "kernel.h"
#include "wm.h"
#include "services.h"
#include "users.h"

typedef struct { int dummy; } sv_state_t;

typedef struct { const char *key, *label, *detail; } sv_row_t;
static const sv_row_t rows[] = {
    { "icmp", "Reply to ping (ICMP echo)",      "Lets LAN scanners see this PC. Recommended on." },
    { "http", "Web server (HTTP)",              "Serves C:\\www. Settings: Control Panel > Web Hosting." },
    { "ntp",  "Time sync (NTP client)",         "Sets the clock from the server below, hourly." },
    { "smb",  "File sharing (SMB)",             "Shares C: (not C:\\system). Settings: Control Panel > File Sharing." },
    { "ssh",  "Remote shell (SSH)",             "Logins to the command shell. Settings: Control Panel > Remote Shell." },
    { "https", "Secure web server (HTTPS)",      "C:\\www over TLS 1.2. Settings: Control Panel > Web Hosting." },
};
#define NROWS 6
#define ROW_Y0 44
#define ROW_H  52

extern void ntp_sync_now(void);

static void draw_check(int x, int y, int on, int enabled) {
    gfx_fill(x, y, 13, 13, enabled ? COL_WHITE : COL_LIGHT_GRAY);
    gfx_rect(x, y, 13, 13, enabled ? COL_BLACK : COL_GRAY);
    if (on) {
        color_t c = enabled ? COL_BLACK : COL_GRAY;
        for (int i = 0; i < 4; i++) { gfx_fill(x + 3 + i, y + 6 + i, 1, 2, c); }
        for (int i = 0; i < 5; i++) { gfx_fill(x + 6 + i, y + 8 - i, 1, 2, c); }
    }
}

static void ntp_server_done(const char *text, void *user) {
    window_t *w = wm_find_by_user(user);
    if (!w || !text || !*text) return;
    int r = services_set_ntp_server(text);
    if (r == SERVICES_EDENIED) wm_msgbox("Time sync", "Only an Administrator can change the time server.");
    else if (r < 0) wm_msgbox("Time sync", "That server name is not valid.");
    wm_invalidate(w);
}
// v5.4: switching services is for Administrators; others see the page greyed out.
static const char *ADMIN_ONLY = "Only an Administrator can change the network services.";

static int sv_event(window_t *w, wm_msg_t *m) {
    sv_state_t *s = (sv_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int field_x = cx + 96, field_y = cy + ROW_Y0 + 2 * ROW_H + 38, field_w = 220, sync_x = field_x + field_w + 8;
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            int admin = users_caller_is_admin();
            gfx_text_bold(cx + 12, cy + 10, "Network services", COL_BLACK, 1);
            gfx_text_t(cx + 12, cy + 26, admin ? "Switched-off services do not listen on the network at all." : ADMIN_ONLY,
                       admin ? 0x404040 : 0xA00000, 1);
            for (int i = 0; i < NROWS; i++) {
                int y = cy + ROW_Y0 + i * ROW_H;
                int avail = services_available(rows[i].key) && admin;
                draw_check(cx + 14, y + 2, services_get(rows[i].key) == 1, avail);
                gfx_text_bold(cx + 34, y, rows[i].label, avail ? COL_BLACK : COL_GRAY, 1);
                gfx_text_t(cx + 34, y + 14, rows[i].detail, avail ? 0x404040 : COL_GRAY, 1);
                if (avail) {
                    char st[100]; ksnprintf(st, sizeof(st), "Status: %s", services_status(rows[i].key));
                    gfx_text_t(cx + 34, y + 27, st, 0x104080, 1);
                }
                if (!strcmp(rows[i].key, "ntp")) {
                    gfx_text_t(cx + 34, y + 43, "Server:", COL_BLACK, 1);
                    wm_draw_field(field_x, field_y, field_w, 18);
                    gfx_text_t(field_x + 4, field_y + 5, services_ntp_server(), COL_BLACK, 1);
                    wm_draw_button(sync_x, field_y - 1, 70, 20, "Sync now", 0);
                }
            }
            wm_draw_separator_h(cx + 8, cy + ch - 34, cw - 16);
            wm_draw_button(cx + cw - 80, cy + ch - 28, 70, 22, "Close", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            if (m->x >= cx + cw - 80 && m->x < cx + cw - 10 && m->y >= cy + ch - 28 && m->y < cy + ch - 6) { wm_close(w); return 0; }
            int admin = users_caller_is_admin();
            if (m->x >= field_x && m->x < field_x + field_w && m->y >= field_y && m->y < field_y + 18) {
                if (!admin) { wm_msgbox("Time sync", ADMIN_ONLY); return 0; }
                wm_prompt("Time sync", "NTP server (host or host:port):", services_ntp_server(), ntp_server_done, s);
                return 0;
            }
            if (m->x >= sync_x && m->x < sync_x + 70 && m->y >= field_y - 1 && m->y < field_y + 19) {
                if (!admin) wm_msgbox("Time sync", "Only an Administrator can set the clock.");
                else if (services_get("ntp") != 1) wm_msgbox("Time sync", "Turn on time sync first.");
                else { ntp_sync_now(); wm_msgbox("Time sync", "A time request was sent; the status line updates in a moment."); }
                wm_invalidate(w);
                return 0;
            }
            for (int i = 0; i < NROWS; i++) {
                int y = cy + ROW_Y0 + i * ROW_H;
                if (m->x >= cx + 10 && m->x < cx + 300 && m->y >= y - 2 && m->y < y + 26) {
                    if (!services_available(rows[i].key)) { wm_msgbox(rows[i].label, "This service is not included in this version of SmolOS yet."); return 0; }
                    if (!admin) { wm_msgbox("Network services", ADMIN_ONLY); return 0; }
                    int cur = services_get(rows[i].key) == 1;
                    int r = services_set(rows[i].key, !cur);
                    if (r == SERVICES_EDENIED) wm_msgbox("Network services", ADMIN_ONLY);
                    else if (r < 0) wm_msgbox("Network services", "Could not save C:\\system\\services.cfg.");
                    wm_invalidate(w);
                    return 0;
                }
            }
            return 0;
        }
        case WM_EVT_TIMER: wm_invalidate(w); return 0;      // status lines move (requests, sync result)
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void services_launch(void) {
    sv_state_t *s = (sv_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 470, h = 424;
    if (!wm_create("Network Services", (W - w) / 2, (H - h) / 2, w, h, COL_LIGHT_GRAY, sv_event, s)) { kfree(s); return; }
}
