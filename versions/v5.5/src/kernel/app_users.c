// SmolOS — Control Panel > User Accounts (v5.4).
//
// Lists the accounts. An Administrator can add one, remove one (keeping
// or deleting its folder C:\Users\<name>), make it an Administrator or a
// Standard user, and set its password or sharing password. A Standard
// user can change their own password and sharing password only. The
// kernel enforces all of this (users.c checks who is asking); the page
// just offers what makes sense and shows the kernel's answer.
//
// The dialogs are prompts, so the flows are keyboard-driven and easy to
// script: Add user asks for the name, then the password twice; Remove
// asks you to type the name again, then whether to delete the files.

#include "kernel.h"
#include "wm.h"
#include "users.h"
#include "session.h"

#define UA_W 560
#define UA_H 420
#define LIST_Y 40
#define ROW_H 20
#define LIST_ROWS 12
#define BTN_X (UA_W - 2 * WM_BORDER - 170)
#define BTN_W 160

enum { ST_NONE, ST_ADD_NAME, ST_ADD_PW, ST_ADD_PW2, ST_RM_NAME, ST_RM_FILES,
       ST_PW_OLD, ST_PW_NEW, ST_PW_NEW2, ST_SH_NEW, ST_SH_NEW2 };

typedef struct {
    int      sel;                 // selected row
    int      stage;
    uint32_t target;              // account being changed
    char     name[USER_NAME_MAX];
    char     pw_old[64], pw1[64];
    int      tick;
} ua_state_t;

static const char *const g_btn[] = { "Add user...", "Remove...", "Change type", "Set password...", "Sharing password..." };
#define NBTN 5

static void wipe(ua_state_t *s) {
    explicit_bzero(s->pw_old, sizeof(s->pw_old));
    explicit_bzero(s->pw1, sizeof(s->pw1));
    s->stage = ST_NONE;
}

static int selected(ua_state_t *s, user_info_t *u) {
    if (!users_at(s->sel, u)) { s->sel = 0; return users_at(0, u); }
    return 1;
}

static void result(window_t *w, int r, const char *ok) {
    wm_msgbox("User Accounts", r < 0 ? users_strerror(r) : ok);
    if (w) wm_invalidate(w);
}

static void prompt_done(const char *text, void *user);
static void ask(ua_state_t *s, int stage, const char *label, int secret, const char *initial) {
    s->stage = stage;
    if (secret) wm_prompt_password("User Accounts", label, prompt_done, s);
    else wm_prompt("User Accounts", label, initial ? initial : "", prompt_done, s);
}

static void prompt_done(const char *text, void *user) {
    ua_state_t *s = (ua_state_t *)user;
    window_t *w = wm_find_by_user(user);
    if (!w) return;
    if (!text) { wipe(s); return; }                           // Cancel
    char msg[160];
    switch (s->stage) {
        case ST_ADD_NAME:
            if (!acc_name_valid(text)) { wipe(s); result(w, USERS_EINVAL, ""); return; }
            if (users_find(text)) { wipe(s); result(w, USERS_EEXIST, ""); return; }
            strncpy(s->name, text, sizeof(s->name) - 1); s->name[sizeof(s->name) - 1] = 0;
            ksnprintf(msg, sizeof(msg), "Password for %s (empty = none):", s->name);
            ask(s, ST_ADD_PW, msg, 1, 0);
            return;
        case ST_ADD_PW:
            strncpy(s->pw1, text, sizeof(s->pw1) - 1);
            ask(s, ST_ADD_PW2, "Type the password again:", 1, 0);
            return;
        case ST_ADD_PW2: {
            if (strcmp(text, s->pw1)) { wipe(s); wm_msgbox("User Accounts", "The two passwords are not the same. Nothing was changed."); return; }
            int r = users_add(s->name, 0, s->pw1);
            wipe(s);
            ksnprintf(msg, sizeof(msg), "%s was added as a Standard user, with the folder C:\\Users\\%s. "
                      "Change type makes an account an Administrator.", s->name, s->name);
            result(w, r, msg);
            return;
        }
        case ST_RM_NAME:
            if (!acc_ieq(text, s->name)) { wipe(s); wm_msgbox("User Accounts", "The name did not match. Nothing was removed."); return; }
            ksnprintf(msg, sizeof(msg), "Also delete C:\\Users\\%s and everything in it? Type YES to delete it, "
                      "anything else keeps the files:", s->name);
            ask(s, ST_RM_FILES, msg, 0, 0);
            return;
        case ST_RM_FILES: {
            int del = !strcmp(text, "YES") || !strcmp(text, "yes");
            int r = users_remove(s->target, del);
            wipe(s);
            ksnprintf(msg, sizeof(msg), del ? "The account %s and its folder were removed." :
                      "The account %s was removed. Its files are still in C:\\Users (Administrators can open them).", s->name);
            s->sel = 0;
            result(w, r, msg);
            return;
        }
        case ST_PW_OLD:
            strncpy(s->pw_old, text, sizeof(s->pw_old) - 1);
            ask(s, ST_PW_NEW, "New password (empty = no password):", 1, 0);
            return;
        case ST_PW_NEW:
            strncpy(s->pw1, text, sizeof(s->pw1) - 1);
            ask(s, ST_PW_NEW2, "Type the new password again:", 1, 0);
            return;
        case ST_PW_NEW2: {
            if (strcmp(text, s->pw1)) { wipe(s); wm_msgbox("User Accounts", "The two passwords are not the same. Nothing was changed."); return; }
            int removed = s->pw1[0] == 0;
            int r = users_set_password(s->target, s->pw_old, s->pw1);
            wipe(s);
            if (r == USERS_EWRONG) { wm_msgbox("User Accounts", "The current password is not right. Nothing was changed."); return; }
            ksnprintf(msg, sizeof(msg), removed ? "The password of %s was removed." : "The password of %s was changed.", s->name);
            result(w, r, msg);
            return;
        }
        case ST_SH_NEW:
            if (text[0] && (strlen(text) < 8 || strlen(text) > 60)) { wipe(s); wm_msgbox("User Accounts", "Use 8 to 60 characters for a sharing password."); return; }
            strncpy(s->pw1, text, sizeof(s->pw1) - 1);
            if (!text[0]) {
                int r = users_set_share_password(s->target, "");
                wipe(s);
                ksnprintf(msg, sizeof(msg), "%s has no sharing password now: file sharing logons as %s are refused.", s->name, s->name);
                result(w, r, msg);
                return;
            }
            ask(s, ST_SH_NEW2, "Type the sharing password again:", 1, 0);
            return;
        case ST_SH_NEW2: {
            if (strcmp(text, s->pw1)) { wipe(s); wm_msgbox("User Accounts", "The two passwords are not the same. Nothing was changed."); return; }
            int r = users_set_share_password(s->target, s->pw1);
            wipe(s);
            ksnprintf(msg, sizeof(msg), "The sharing password of %s is saved. Other computers log on as %s with it.", s->name, s->name);
            result(w, r, msg);
            return;
        }
        default:
            wipe(s);
            return;
    }
}

static void press(window_t *w, ua_state_t *s, int b) {
    user_info_t u;
    int have = selected(s, &u);
    int admin = session_is_admin(), mine = have && u.uid == session_uid();
    char msg[160];
    if (b == 0) {
        if (!admin) { result(w, USERS_EDENIED, ""); return; }
        ask(s, ST_ADD_NAME, "Name of the new user (1-20 letters, digits, '.', '_', '-'):", 0, 0);
        return;
    }
    if (!have) return;
    s->target = u.uid;
    strncpy(s->name, u.name, sizeof(s->name) - 1); s->name[sizeof(s->name) - 1] = 0;
    switch (b) {
        case 1:
            if (!admin) { result(w, USERS_EDENIED, ""); return; }
            if (mine) { result(w, USERS_ESELF, ""); return; }
            ksnprintf(msg, sizeof(msg), "To remove the account %s, type its name again:", u.name);
            ask(s, ST_RM_NAME, msg, 0, 0);
            return;
        case 2: {
            if (!admin) { result(w, USERS_EDENIED, ""); return; }
            int r = users_set_admin(u.uid, !u.admin);
            ksnprintf(msg, sizeof(msg), "%s is now %s.", u.name, u.admin ? "a Standard user" : "an Administrator");
            result(w, r, msg);
            return;
        }
        case 3:
            if (!mine && !admin) { result(w, USERS_EDENIED, ""); return; }
            if (mine && u.has_password) { ask(s, ST_PW_OLD, "Your current password:", 1, 0); return; }
            ksnprintf(msg, sizeof(msg), "New password for %s (empty = no password):", u.name);
            ask(s, ST_PW_NEW, msg, 1, 0);
            return;
        case 4:
            if (!mine && !admin) { result(w, USERS_EDENIED, ""); return; }
            ksnprintf(msg, sizeof(msg), "Sharing password for %s (8-60 characters; empty removes it):", u.name);
            ask(s, ST_SH_NEW, msg, 1, 0);
            return;
    }
}

static int ua_event(window_t *w, wm_msg_t *m) {
    ua_state_t *s = (ua_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int admin = session_is_admin();
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            user_info_t me;
            char b[160];
            if (users_get(session_uid(), &me) == 0)
                ksnprintf(b, sizeof(b), "You are logged on as %s (%s).", me.name, me.admin ? "Administrator" : "Standard user");
            else strcpy(b, "User accounts");
            gfx_text_bold(cx + 12, cy + 10, b, COL_BLACK, 1);
            gfx_text_t(cx + 12, cy + 24, admin ? "Pick an account, then a button." : "You can change your own passwords. Only an Administrator can do the rest.",
                       0x404040, 1);
            int lw = BTN_X - 20;
            wm_draw_panel_sunken(cx + 10, cy + LIST_Y, lw, LIST_ROWS * ROW_H + 24);
            gfx_fill(cx + 12, cy + LIST_Y + 2, lw - 4, LIST_ROWS * ROW_H + 20, COL_WHITE);
            gfx_fill(cx + 12, cy + LIST_Y + 2, lw - 4, 18, COL_LIGHT_GRAY);
            gfx_text_t(cx + 18, cy + LIST_Y + 7, "Name", COL_BLACK, 1);
            gfx_text_t(cx + 150, cy + LIST_Y + 7, "Type", COL_BLACK, 1);
            gfx_text_t(cx + 270, cy + LIST_Y + 7, "Pw", COL_BLACK, 1);
            gfx_text_t(cx + 300, cy + LIST_Y + 7, "Share", COL_BLACK, 1);
            user_info_t u;
            for (int i = 0; i < LIST_ROWS && users_at(i, &u); i++) {
                int y = cy + LIST_Y + 22 + i * ROW_H;
                int hl = i == s->sel;
                color_t fg = hl ? COL_WHITE : COL_BLACK, bg = hl ? 0x316AC5 : COL_WHITE;
                if (hl) gfx_fill(cx + 12, y - 2, lw - 4, ROW_H, bg);
                char nm[24]; ksnprintf(nm, sizeof(nm), "%s%s", u.name, u.uid == session_uid() ? " *" : "");
                gfx_text(cx + 18, y + 3, nm, fg, bg, 1);
                gfx_text(cx + 150, y + 3, u.admin ? "Administrator" : "Standard", fg, bg, 1);
                gfx_text(cx + 270, y + 3, u.has_password ? "yes" : "-", fg, bg, 1);
                gfx_text(cx + 300, y + 3, u.has_share_password ? "yes" : "-", fg, bg, 1);
            }
            for (int i = 0; i < NBTN; i++) {
                int y = cy + LIST_Y + i * 32;
                wm_draw_button(cx + BTN_X, y, BTN_W, 24, g_btn[i], 0);
                int allowed = admin || i >= 3;
                if (!allowed) gfx_text_t(cx + BTN_X + (BTN_W - gfx_text_width(g_btn[i], 1)) / 2, y + 8, g_btn[i], 0x909090, 1);
            }
            int ty = cy + LIST_Y + LIST_ROWS * ROW_H + 36;
            gfx_text_t(cx + 12, ty, "* = you. Each account has its own folder C:\\Users\\<name>; Standard users", 0x404040, 1);
            gfx_text_t(cx + 12, ty + 12, "can change only their own files (and C:\\Users\\Public). The password is", 0x404040, 1);
            gfx_text_t(cx + 12, ty + 24, "for this screen and SSH; the sharing password for file sharing (SMB).", 0x404040, 1);
            if (users_demo()) gfx_text_t(cx + 12, ty + 40, "No accounts were made yet: 'user' is built in. Set its password first.", 0xA00000, 1);
            wm_draw_button(cx + cw - 80, cy + ch - 30, 70, 22, "Close", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            if (m->x >= cx + cw - 80 && m->x < cx + cw - 10 && m->y >= cy + ch - 30 && m->y < cy + ch - 8) { wm_close(w); return 0; }
            for (int i = 0; i < NBTN; i++) {
                int y = cy + LIST_Y + i * 32;
                if (m->x >= cx + BTN_X && m->x < cx + BTN_X + BTN_W && m->y >= y && m->y < y + 24) { press(w, s, i); return 0; }
            }
            int row = (m->y - (cy + LIST_Y + 20)) / ROW_H;
            if (m->x >= cx + 12 && m->x < cx + BTN_X - 12 && m->y >= cy + LIST_Y + 20 && row >= 0 && row < users_count()) {
                s->sel = row;
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_KEY:
            if (m->ch == KEY_DOWN && s->sel + 1 < users_count()) s->sel++;
            else if (m->ch == KEY_UP && s->sel > 0) s->sel--;
            else if (m->ch == KEY_ESC) { wm_close(w); return 0; }
            wm_invalidate(w);
            return 0;
        case WM_EVT_FOCUS: wm_invalidate(w); return 0;
        case WM_EVT_TIMER: if (++s->tick % 10 == 0) wm_invalidate(w); return 0;
        case WM_EVT_CLOSE: wipe(s); kfree(s); return 0;
        default: return 0;
    }
}

void useraccounts_launch(void) {
    for (int i = 0; i < wm_window_count(); i++) {
        window_t *w = wm_window_at(i);
        if (w && w->used && w->on_event == ua_event) { wm_focus(w); return; }
    }
    ua_state_t *s = (ua_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    user_info_t u;
    for (int i = 0; users_at(i, &u); i++) if (u.uid == session_uid()) s->sel = i;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("User Accounts", (W - UA_W) / 2, (H - UA_H) / 2 - 20, UA_W, UA_H, COL_LIGHT_GRAY, ua_event, s)) kfree(s);
}
