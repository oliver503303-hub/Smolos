// SmolOS — Control Panel > Remote Shell and > File Sharing (v5.1; v5.4 accounts).
//
// Remote Shell switches the SSH server (user program sshd) on and off,
// edits C:\system\ssh\sshd.cfg (port, password logins) and shows the
// host key fingerprint to compare on the first connection. v5.4: every
// account with a password can log in, with its own rights; this page
// sets the logged-on user's own password and opens their own
// C:\Users\<name>\.ssh\authorized_keys.
//
// File Sharing switches the SMB server (smbd) on and off and edits
// C:\system\smb\smb.cfg: the share name, read-only, signing. v5.4: every
// account can have its own sharing password (separate from its account
// password: only its NT hash, which NTLM logons need, is kept, in
// users.cfg); this page sets the logged-on user's.
//
// The settings are for Administrators (the kernel refuses the changes
// otherwise: services.c, users.c); a Standard user sees them greyed out
// with "Only an Administrator can change these settings". The page reads
// and writes its files in C:\system as SYSTEM, after that check.
//
// Apply saves and restarts the server so it reads the new settings.

#include "kernel.h"
#include "wm.h"
#include "vfs.h"
#include "net.h"
#include "services.h"
#include "users.h"
#include "session.h"

extern void notepad_open_file(const char *name);

#define SSH_CFG  "/system/ssh/sshd.cfg"
#define SSH_FPR  "/system/ssh/fingerprint.txt"
#define SMB_CFG  "/system/smb/smb.cfg"
#define GREY     0x808080
#define NOT_ADMIN "Only an Administrator can change these settings."

static void draw_check(int x, int y, int on, int enabled) {
    gfx_fill(x, y, 13, 13, enabled ? COL_WHITE : COL_LIGHT_GRAY);
    gfx_rect(x, y, 13, 13, enabled ? COL_BLACK : GREY);
    if (on) {
        color_t c = enabled ? COL_BLACK : GREY;
        for (int i = 0; i < 4; i++) gfx_fill(x + 3 + i, y + 6 + i, 1, 2, c);
        for (int i = 0; i < 5; i++) gfx_fill(x + 6 + i, y + 8 - i, 1, 2, c);
    }
}
static int hit(int mx, int my, int x, int y, int w, int h) { return mx >= x && mx < x + w && my >= y && my < y + h; }

// key=value lines -> callback (read as SYSTEM: C:\system is Administrators only)
static void cfg_parse(const char *path, void (*kv)(void *st, const char *k, const char *v), void *st) {
    static char text[2048];
    uint32_t old = cred_enter_system();
    int64_t n = vfs_read_file(path, text, sizeof(text) - 1);
    cred_leave(old);
    if (n <= 0) return;
    text[n] = 0;
    char *save = 0;
    for (char *ln = strtok_r(text, "\r\n", &save); ln; ln = strtok_r(0, "\r\n", &save)) {
        while (*ln == ' ') ln++;
        if (*ln == '#') continue;
        char *eq = strchr(ln, '=');
        if (!eq) continue;
        *eq = 0;
        kv(st, ln, eq + 1);
    }
    explicit_bzero(text, sizeof(text));
}
static int write_system_file(const char *dir, const char *path, const char *text) {
    if (!users_caller_is_admin()) return -1;
    uint32_t old = cred_enter_system();
    vfs_mkdir_p(dir);
    int r = vfs_write_file(path, text, strlen(text)) < 0 ? -1 : 0;
    cred_leave(old);
    return r;
}
static int system_file_exists(const char *path) {
    vfs_stat_t st;
    uint32_t old = cred_enter_system();
    int r = vfs_stat(path, &st) == 0;
    cred_leave(old);
    return r;
}
static uint32_t parse_u32(const char *v) { uint32_t n = 0; for (; *v >= '0' && *v <= '9'; v++) n = n * 10 + (uint32_t)(*v - '0'); return n; }

static void my_ip(char *out, int cap) {
    uint32_t ip = net_local_ip();
    if (ip) net_ip_str(ip, out, cap); else ksnprintf(out, cap, "(no network)");
}
static void me(user_info_t *u) { if (users_get(session_uid(), u) < 0) memset(u, 0, sizeof(*u)); }

// ====================================================================== Remote Shell
typedef struct {
    uint32_t port;
    int      password_login, max_sessions, dirty, tick;
    char     old_pw[64], new_pw[64];
} rs_state_t;

#define RS_W 540
#define RS_H 470

static void rs_kv(void *p, const char *k, const char *v) {
    rs_state_t *s = (rs_state_t *)p;
    if (!strcmp(k, "port")) { uint32_t n = parse_u32(v); if (n > 0 && n < 65536) s->port = n; }
    else if (!strcmp(k, "password_login")) s->password_login = v[0] == '1';
    else if (!strcmp(k, "max_sessions")) { uint32_t n = parse_u32(v); if (n >= 1 && n <= 8) s->max_sessions = (int)n; }
}
static void rs_load(rs_state_t *s) {
    s->port = 22; s->password_login = 1; s->max_sessions = 4; s->dirty = 0;
    cfg_parse(SSH_CFG, rs_kv, s);
}
static int rs_save(rs_state_t *s) {
    char buf[600];
    ksnprintf(buf, sizeof(buf),
        "# SmolOS SSH server settings (Control Panel > Remote Shell edits this file).\r\n"
        "# port: TCP port to listen on (22 is the normal SSH port)\r\n"
        "port=%u\r\n"
        "# password_login: 1 = account passwords work, 0 = only keys in each user's authorized_keys\r\n"
        "password_login=%d\r\n"
        "# max_sessions: connections at the same time (1-8)\r\n"
        "max_sessions=%d\r\n", (unsigned)s->port, s->password_login, s->max_sessions);
    if (write_system_file("/system/ssh", SSH_CFG, buf) < 0) return -1;
    s->dirty = 0;
    return 0;
}

static void rs_wipe(rs_state_t *s) { explicit_bzero(s->old_pw, sizeof(s->old_pw)); explicit_bzero(s->new_pw, sizeof(s->new_pw)); }

static void rs_pw_confirm(const char *text, void *user) {
    rs_state_t *s = (rs_state_t *)user;
    if (!wm_find_by_user(user) || !text) return;
    if (strcmp(text, s->new_pw)) { rs_wipe(s); wm_msgbox("Remote Shell", "The two passwords are not the same. Nothing was changed."); return; }
    int r = users_set_password(session_uid(), s->old_pw, s->new_pw);
    int removed = s->new_pw[0] == 0;
    rs_wipe(s);
    if (r == USERS_EWRONG) wm_msgbox("Remote Shell", "The current password is not right. Nothing was changed.");
    else if (r == USERS_EINVAL) wm_msgbox("Remote Shell", "Passwords can be up to 60 characters.");
    else if (r < 0) wm_msgbox("Remote Shell", users_strerror(r));
    else wm_msgbox("Remote Shell", removed ? "The password was removed. SSH logins with a password are refused now."
                                           : "Password changed. It is also the one for the Welcome screen.");
    window_t *w = wm_find_by_user(user);
    if (w) wm_invalidate(w);
}
static void rs_pw_new(const char *text, void *user) {
    rs_state_t *s = (rs_state_t *)user;
    if (!wm_find_by_user(user) || !text) { if (wm_find_by_user(user)) rs_wipe(s); return; }
    strncpy(s->new_pw, text, sizeof(s->new_pw) - 1);
    wm_prompt_password("Remote Shell", "Type the new password again:", rs_pw_confirm, s);
}
static void rs_pw_old(const char *text, void *user) {
    rs_state_t *s = (rs_state_t *)user;
    if (!wm_find_by_user(user) || !text) return;
    strncpy(s->old_pw, text, sizeof(s->old_pw) - 1);
    wm_prompt_password("Remote Shell", "New password (empty = no password):", rs_pw_new, s);
}

static void rs_port_done(const char *text, void *user) {
    rs_state_t *s = (rs_state_t *)user;
    window_t *w = wm_find_by_user(user);
    if (!w || !text) return;
    uint32_t p = parse_u32(text);
    if (p == 0 || p > 65535) { wm_msgbox("Remote Shell", "The port must be a number from 1 to 65535 (22 is the normal SSH port)."); return; }
    s->port = p; s->dirty = 1;
    wm_invalidate(w);
}

// Open (making it first) the logged-on user's own authorized_keys.
static void rs_edit_keys(void) {
    char home[VFS_PATH_MAX], dir[VFS_PATH_MAX], file[VFS_PATH_MAX], disp[VFS_PATH_MAX + 4];
    if (users_home(session_uid(), home, sizeof(home)) < 0) return;
    ksnprintf(dir, sizeof(dir), "%s/.ssh", home);
    ksnprintf(file, sizeof(file), "%s/authorized_keys", dir);
    vfs_stat_t st;
    if (vfs_stat(file, &st) < 0) {
        const char *t = "# One public key per line, as in ~/.ssh/id_ed25519.pub on the other computer.\r\n"
                        "# A key here logs in as you (and only you) over SSH.\r\n"
                        "# ssh-ed25519 AAAA... you@laptop\r\n";
        vfs_mkdir_p(dir);
        vfs_write_file(file, t, strlen(t));
    }
    vfs_display(file, disp, sizeof(disp));
    notepad_open_file(disp);
}

static const struct { int x, w; const char *label; } rs_btn[] = {
    { 10, 70, "Apply" }, { 86, 176, "Edit my authorized_keys" }, { 268, 80, "View log" },
};

static int rs_event(window_t *w, wm_msg_t *m) {
    rs_state_t *s = (rs_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int by = cy + ch - 32;
    int admin = session_is_admin();
    user_info_t u; me(&u);
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            color_t tc = admin ? COL_BLACK : GREY;
            int on = services_get("ssh") == 1;
            draw_check(cx + 14, cy + 14, on, admin);
            gfx_text_bold(cx + 34, cy + 14, "Allow remote logins (SSH server on)", tc, 1);
            gfx_text_t(cx + 34, cy + 28, "Shell and file copies (sftp, scp) from another computer.", 0x404040, 1);
            char b[200];
            ksnprintf(b, sizeof(b), "Status: %s", services_status("ssh"));
            gfx_text_t(cx + 34, cy + 44, b, 0x104080, 1);
            char ip[20]; my_ip(ip, sizeof(ip));
            if (s->port != 22) ksnprintf(b, sizeof(b), "Connect with:  ssh -p %u %s@%s", (unsigned)s->port, u.name, ip);
            else ksnprintf(b, sizeof(b), "Connect with:  ssh %s@%s", u.name, ip);
            gfx_text_t(cx + 34, cy + 60, b, COL_BLACK, 1);
            char fp[80];
            uint32_t old = cred_enter_system();
            int64_t n = vfs_read_file(SSH_FPR, fp, sizeof(fp) - 1);
            cred_leave(old);
            if (n > 0) { fp[n] = 0; for (int i = 0; fp[i]; i++) if (fp[i] == '\r' || fp[i] == '\n') { fp[i] = 0; break; } }
            else strcpy(fp, "(made when the SSH server first starts)");
            ksnprintf(b, sizeof(b), "Host key:  %s", fp);
            gfx_text_t(cx + 34, cy + 76, b, COL_BLACK, 1);
            gfx_text_t(cx + 34, cy + 90, "ssh shows this on the first connection: it must match.", 0x606060, 1);

            wm_draw_groupbox(cx + 8, cy + 112, cw - 16, 88, s->dirty ? "Settings (C:\\system\\ssh\\sshd.cfg) - not applied yet" : "Settings (C:\\system\\ssh\\sshd.cfg)");
            gfx_text_t(cx + 20, cy + 138, "Port:", tc, 1);
            wm_draw_field(cx + 150, cy + 133, 70, 18);
            ksnprintf(b, sizeof(b), "%u", (unsigned)s->port);
            gfx_text_t(cx + 154, cy + 138, b, tc, 1);
            gfx_text_t(cx + 230, cy + 138, "(22 = normal SSH port)", 0x606060, 1);
            draw_check(cx + 20, cy + 162, s->password_login, admin);
            gfx_text_t(cx + 40, cy + 165, "Allow logins with account passwords", tc, 1);
            gfx_text_t(cx + 40, cy + 179, admin ? "(off: only keys in each user's authorized_keys)" : NOT_ADMIN, admin ? 0x606060 : 0xA00000, 1);

            wm_draw_groupbox(cx + 8, cy + 212, cw - 16, 72, "Your account");
            ksnprintf(b, sizeof(b), "User: %s (%s)    Password: %s", u.name, u.admin ? "Administrator" : "Standard user",
                      u.has_password ? "set" : "not set (password logins refused)");
            gfx_text_t(cx + 20, cy + 234, b, u.has_password ? COL_BLACK : 0xA00000, 1);
            wm_draw_button(cx + 20, cy + 252, 150, 22, u.has_password ? "Change password..." : "Set password...", 0);
            gfx_text_t(cx + 180, cy + 258, "Also used by the Welcome screen.", 0x606060, 1);

            gfx_text_t(cx + 12, cy + 298, "Every account with a password can log in, with its own rights.", 0x404040, 1);
            gfx_text_t(cx + 12, cy + 310, "After 3 wrong passwords the connection ends; 6 failures in", 0x404040, 1);
            gfx_text_t(cx + 12, cy + 322, "10 minutes block the address for 10 minutes. No port forwarding.", 0x404040, 1);

            wm_draw_separator_h(cx + 8, by - 6, cw - 16);
            for (int i = 0; i < 3; i++) {
                wm_draw_button(cx + rs_btn[i].x, by, rs_btn[i].w, 22, rs_btn[i].label, 0);
                if (!admin && i != 1) gfx_text_t(cx + rs_btn[i].x + 6, by + 7, rs_btn[i].label, GREY, 1);
            }
            wm_draw_button(cx + cw - 80, by, 70, 22, "Close", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            int mx = m->x - cx, my = m->y - cy;
            if (my >= by - cy && my < by - cy + 22) {
                if (mx >= cw - 80 && mx < cw - 10) {
                    if (s->dirty) {
                        wm_msgbox("Remote Shell", "Your changes were not applied. Press Apply to save them, or Close again to discard them.");
                        rs_load(s);
                        wm_invalidate(w);
                        return 0;
                    }
                    wm_close(w);
                    return 0;
                }
                if (hit(mx, my, rs_btn[1].x, by - cy, rs_btn[1].w, 22)) { rs_edit_keys(); return 0; }
                if (!admin && (hit(mx, my, rs_btn[0].x, by - cy, rs_btn[0].w, 22) || hit(mx, my, rs_btn[2].x, by - cy, rs_btn[2].w, 22))) {
                    wm_msgbox("Remote Shell", NOT_ADMIN);
                    return 0;
                }
                if (hit(mx, my, rs_btn[0].x, by - cy, rs_btn[0].w, 22)) {
                    if (rs_save(s) < 0) { wm_msgbox("Remote Shell", "Could not save C:\\system\\ssh\\sshd.cfg."); return 0; }
                    services_restart("ssh");
                    wm_msgbox("Remote Shell", services_get("ssh") == 1 ? "Saved. The SSH server was restarted with the new settings."
                                                                       : "Saved. Tick \"Allow remote logins\" to start the SSH server.");
                } else if (hit(mx, my, rs_btn[2].x, by - cy, rs_btn[2].w, 22)) {
                    if (!system_file_exists("/system/ssh/sshd.log")) wm_msgbox("Remote Shell", "There is no log yet.");
                    else notepad_open_file("C:\\system\\ssh\\sshd.log");
                }
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 20, 252, 150, 22)) {
                rs_wipe(s);
                if (u.has_password) wm_prompt_password("Remote Shell", "Current password:", rs_pw_old, s);
                else wm_prompt_password("Remote Shell", "New password for your account:", rs_pw_new, s);
                return 0;
            }
            int on_setting = hit(mx, my, 10, 10, 330, 24) || hit(mx, my, 150, 133, 70, 18) || hit(mx, my, 16, 158, 380, 34);
            if (on_setting && !admin) { wm_msgbox("Remote Shell", NOT_ADMIN); return 0; }
            if (hit(mx, my, 10, 10, 330, 24)) {
                int on = services_get("ssh") == 1;
                if (!on && s->dirty && rs_save(s) < 0) return 0;
                int r = services_set("ssh", !on);
                if (r == -2) wm_msgbox("Remote Shell", "The SSH server program (sshd) is not in this build.");
                else if (r == SERVICES_EDENIED) wm_msgbox("Remote Shell", NOT_ADMIN);
                else if (r < 0) wm_msgbox("Remote Shell", "Could not save C:\\system\\services.cfg.");
                else if (!on && !u.has_password && s->password_login)
                    wm_msgbox("Remote Shell", "The SSH server is on, but your account has no password: set one below, or add a key to your authorized_keys.");
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 150, 133, 70, 18)) {
                char t[12]; ksnprintf(t, sizeof(t), "%u", (unsigned)s->port);
                wm_prompt("Remote Shell", "Port (1-65535, 22 is the normal SSH port):", t, rs_port_done, s);
                return 0;
            }
            if (hit(mx, my, 16, 158, 380, 34)) { s->password_login = !s->password_login; s->dirty = 1; wm_invalidate(w); return 0; }
            return 0;
        }
        case WM_EVT_FOCUS:
            if (!s->dirty) rs_load(s);
            wm_invalidate(w);
            return 0;
        case WM_EVT_TIMER:
            if (++s->tick % 10 == 0) wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: rs_wipe(s); kfree(s); return 0;
        default: return 0;
    }
}

void remoteshell_launch(void) {
    for (int i = 0; i < wm_window_count(); i++) {
        window_t *w = wm_window_at(i);
        if (w && w->used && w->on_event == rs_event) { wm_focus(w); return; }
    }
    rs_state_t *s = (rs_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    rs_load(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Remote Shell", (W - RS_W) / 2, (H - RS_H) / 2 - 10, RS_W, RS_H, COL_LIGHT_GRAY, rs_event, s)) kfree(s);
}

// ====================================================================== File Sharing
typedef struct {
    char    share[16];
    int     read_only, signing, dirty, tick;
    char    new_pw[64];
} fs_state_t;

#define FS_W 540
#define FS_H 470

static void fs_kv(void *p, const char *k, const char *v) {
    fs_state_t *s = (fs_state_t *)p;
    if (!strcmp(k, "share") && *v) { strncpy(s->share, v, sizeof(s->share) - 1); }
    else if (!strcmp(k, "read_only")) s->read_only = v[0] == '1';
    else if (!strcmp(k, "signing")) s->signing = strcmp(v, "enabled") != 0;
}
static void fs_load(fs_state_t *s) {
    memset(s->share, 0, sizeof(s->share));
    strcpy(s->share, "C");
    s->read_only = 0; s->signing = 1; s->dirty = 0;
    cfg_parse(SMB_CFG, fs_kv, s);
}
static int fs_save(fs_state_t *s) {
    char buf[700];
    ksnprintf(buf, sizeof(buf),
        "# SmolOS file sharing (Control Panel > File Sharing edits this file).\r\n"
        "# Every account with a sharing password can log on as itself (v5.4);\r\n"
        "# each user sets theirs in Control Panel > File Sharing or User Accounts.\r\n"
        "# share: the share name (\\\\%s\\%s)\r\n"
        "share=%s\r\n"
        "# read_only: 1 = other computers can only read\r\n"
        "read_only=%d\r\n"
        "# signing: required (recommended) or enabled\r\n"
        "signing=%s\r\n",
        setup_computer_name(), s->share, s->share, s->read_only, s->signing ? "required" : "enabled");
    int r = write_system_file("/system/smb", SMB_CFG, buf);
    if (r == 0) s->dirty = 0;
    return r;
}

static int valid_name(const char *t, int max) {
    int n = (int)strlen(t);
    if (n == 0 || n > max) return 0;
    for (int i = 0; i < n; i++) if (strchr("\\/:*?\"<>|= ", t[i]) || t[i] < 0x21 || t[i] > 0x7E) return 0;
    return 1;
}
static void fs_share_done(const char *text, void *user) {
    fs_state_t *s = (fs_state_t *)user; window_t *w = wm_find_by_user(user);
    if (!w || !text) return;
    if (!valid_name(text, 12) || !strcmp(text, "IPC$")) { wm_msgbox("File Sharing", "Use 1 to 12 letters or digits for the share name."); return; }
    strcpy(s->share, text); s->dirty = 1; wm_invalidate(w);
}
static void fs_pw_confirm(const char *text, void *user) {
    fs_state_t *s = (fs_state_t *)user; window_t *w = wm_find_by_user(user);
    if (!w || !text) return;
    if (strcmp(text, s->new_pw)) { explicit_bzero(s->new_pw, sizeof(s->new_pw)); wm_msgbox("File Sharing", "The two passwords are not the same. Nothing was changed."); return; }
    int r = users_set_share_password(session_uid(), s->new_pw);
    explicit_bzero(s->new_pw, sizeof(s->new_pw));
    if (r < 0) { wm_msgbox("File Sharing", users_strerror(r)); return; }
    wm_msgbox("File Sharing", "Your sharing password is saved.");
    wm_invalidate(w);
}
static void fs_pw_new(const char *text, void *user) {
    fs_state_t *s = (fs_state_t *)user;
    if (!wm_find_by_user(user) || !text) return;
    if (strlen(text) < 8 || strlen(text) > 60) { wm_msgbox("File Sharing", "Use 8 to 60 characters for the sharing password."); return; }
    strncpy(s->new_pw, text, sizeof(s->new_pw) - 1);
    wm_prompt_password("File Sharing", "Type the sharing password again:", fs_pw_confirm, s);
}

static int fs_event(window_t *w, wm_msg_t *m) {
    fs_state_t *s = (fs_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int by = cy + ch - 32;
    int admin = session_is_admin();
    user_info_t u; me(&u);
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            color_t tc = admin ? COL_BLACK : GREY;
            int on = services_get("smb") == 1;
            draw_check(cx + 14, cy + 14, on, admin);
            gfx_text_bold(cx + 34, cy + 14, "Share drive C: on the network (SMB server on)", tc, 1);
            gfx_text_t(cx + 34, cy + 28, "Windows, macOS and Linux computers can open your files.", 0x404040, 1);
            char b[200], ip[20];
            ksnprintf(b, sizeof(b), "Status: %s", services_status("smb"));
            gfx_text_t(cx + 34, cy + 44, b, 0x104080, 1);
            my_ip(ip, sizeof(ip));
            ksnprintf(b, sizeof(b), "Open  \\\\%s\\%s  or  \\\\%s\\%s", setup_computer_name(), s->share, ip, s->share);
            gfx_text_t(cx + 34, cy + 60, b, COL_BLACK, 1);
            gfx_text_t(cx + 34, cy + 74, "and log on with your user name and your sharing password.", COL_BLACK, 1);

            wm_draw_groupbox(cx + 8, cy + 96, cw - 16, 132, s->dirty ? "Settings (C:\\system\\smb\\smb.cfg) - not applied yet" : "Settings (C:\\system\\smb\\smb.cfg)");
            gfx_text_t(cx + 20, cy + 122, "Who can log on:", tc, 1);
            {
                char who[160]; int o = 0; who[0] = 0;
                user_info_t x;
                for (int i = 0; users_at(i, &x); i++) if (x.has_share_password && o < (int)sizeof(who) - 24)
                    o += ksnprintf(who + o, sizeof(who) - (size_t)o, "%s%s", o ? ", " : "", x.name);
                gfx_text_t(cx + 150, cy + 122, o ? who : "nobody yet (no sharing passwords)", o ? COL_BLACK : 0xA00000, 1);
            }
            gfx_text_t(cx + 20, cy + 148, "Share name:", tc, 1);
            wm_draw_field(cx + 150, cy + 143, 120, 18);
            gfx_text_t(cx + 154, cy + 148, s->share, tc, 1);
            draw_check(cx + 20, cy + 172, s->read_only, admin);
            gfx_text_t(cx + 40, cy + 175, "Read-only (other computers cannot change anything)", tc, 1);
            draw_check(cx + 20, cy + 196, s->signing, admin);
            gfx_text_t(cx + 40, cy + 199, "Require signed messages (recommended; stops tampering)", tc, 1);
            if (!admin) gfx_text_t(cx + 20, cy + 212, NOT_ADMIN, 0xA00000, 1);

            wm_draw_groupbox(cx + 8, cy + 240, cw - 16, 62, "Your sharing password");
            ksnprintf(b, sizeof(b), "%s: %s", u.name, u.has_share_password ? "set. It is not your account password." : "NOT SET - you cannot log on yet.");
            gfx_text_t(cx + 20, cy + 260, b, u.has_share_password ? COL_BLACK : 0xA00000, 1);
            wm_draw_button(cx + 20, cy + 274, 232, 22, u.has_share_password ? "Change my sharing password..." : "Set my sharing password...", 0);

            gfx_text_t(cx + 12, cy + 312, "Each user reaches only what their account may: other users'", 0x404040, 1);
            gfx_text_t(cx + 12, cy + 324, "folders stay private. C:\\system is never shared. No guest access.", 0x404040, 1);

            wm_draw_separator_h(cx + 8, by - 6, cw - 16);
            wm_draw_button(cx + 10, by, 70, 22, "Apply", 0);
            wm_draw_button(cx + 86, by, 80, 22, "View log", 0);
            if (!admin) { gfx_text_t(cx + 16, by + 7, "Apply", GREY, 1); gfx_text_t(cx + 92, by + 7, "View log", GREY, 1); }
            wm_draw_button(cx + cw - 80, by, 70, 22, "Close", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            int mx = m->x - cx, my = m->y - cy;
            if (my >= by - cy && my < by - cy + 22) {
                if (mx >= cw - 80 && mx < cw - 10) {
                    if (s->dirty) {
                        wm_msgbox("File Sharing", "Your changes were not applied. Press Apply to save them, or Close again to discard them.");
                        fs_load(s);
                        wm_invalidate(w);
                        return 0;
                    }
                    wm_close(w);
                    return 0;
                }
                int apply = hit(mx, my, 10, by - cy, 70, 22), log = hit(mx, my, 86, by - cy, 80, 22);
                if ((apply || log) && !admin) { wm_msgbox("File Sharing", NOT_ADMIN); return 0; }
                if (apply) {
                    if (fs_save(s) < 0) { wm_msgbox("File Sharing", "Could not save C:\\system\\smb\\smb.cfg."); return 0; }
                    services_restart("smb");
                    wm_msgbox("File Sharing", services_get("smb") == 1 ? "Saved. The file sharing server was restarted with the new settings."
                                                                       : "Saved. Tick \"Share drive C:\" to start sharing.");
                } else if (log) {
                    if (!system_file_exists("/system/smb/smbd.log")) wm_msgbox("File Sharing", "There is no log yet.");
                    else notepad_open_file("C:\\system\\smb\\smbd.log");
                }
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 20, 274, 232, 22)) {
                explicit_bzero(s->new_pw, sizeof(s->new_pw));
                wm_prompt_password("File Sharing", "New sharing password (8 or more characters):", fs_pw_new, s);
                return 0;
            }
            int on_setting = hit(mx, my, 10, 10, 380, 24) || hit(mx, my, 150, 143, 120, 18) || hit(mx, my, 16, 168, 420, 20) || hit(mx, my, 16, 192, 420, 20);
            if (on_setting && !admin) { wm_msgbox("File Sharing", NOT_ADMIN); return 0; }
            if (hit(mx, my, 10, 10, 380, 24)) {
                int on = services_get("smb") == 1;
                if (!on && s->dirty && fs_save(s) < 0) return 0;
                int r = services_set("smb", !on);
                if (r == -2) wm_msgbox("File Sharing", "The file sharing program (smbd) is not in this build.");
                else if (r == SERVICES_EDENIED) wm_msgbox("File Sharing", NOT_ADMIN);
                else if (r < 0) wm_msgbox("File Sharing", "Could not save C:\\system\\services.cfg.");
                else if (!on && !u.has_share_password) wm_msgbox("File Sharing", "Sharing is on, but you have no sharing password yet: set one below.");
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 150, 143, 120, 18)) { wm_prompt("File Sharing", "Share name (\\\\computer\\name):", s->share, fs_share_done, s); return 0; }
            if (hit(mx, my, 16, 168, 420, 20)) { s->read_only = !s->read_only; s->dirty = 1; wm_invalidate(w); return 0; }
            if (hit(mx, my, 16, 192, 420, 20)) { s->signing = !s->signing; s->dirty = 1; wm_invalidate(w); return 0; }
            return 0;
        }
        case WM_EVT_FOCUS:
            if (!s->dirty) fs_load(s);
            wm_invalidate(w);
            return 0;
        case WM_EVT_TIMER:
            if (++s->tick % 10 == 0) wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE: explicit_bzero(s, sizeof(*s)); kfree(s); return 0;
        default: return 0;
    }
}

void filesharing_launch(void) {
    for (int i = 0; i < wm_window_count(); i++) {
        window_t *w = wm_window_at(i);
        if (w && w->used && w->on_event == fs_event) { wm_focus(w); return; }
    }
    fs_state_t *s = (fs_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    fs_load(s);
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("File Sharing", (W - FS_W) / 2, (H - FS_H) / 2 - 10, FS_W, FS_H, COL_LIGHT_GRAY, fs_event, s)) kfree(s);
}
