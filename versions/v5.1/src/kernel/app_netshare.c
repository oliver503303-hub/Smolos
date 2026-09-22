// SmolOS — Control Panel > Remote Shell and > File Sharing (v5.1).
//
// Remote Shell switches the SSH server (user program sshd) on and off,
// edits C:\system\ssh\sshd.cfg (port, password logins) and sets the
// account password that SSH logins use; it also shows the host key
// fingerprint to compare on the first connection.
//
// File Sharing switches the SMB server (smbd) on and off and edits
// C:\system\smb\smb.cfg: who may log on, the share name, read-only,
// signing, and the sharing password. That password is separate from the
// account password; only its NT hash (MD4 of the UTF-16 text, which is
// what NTLM logons need) is stored.
//
// Apply saves and restarts the server so it reads the new settings.

#include "kernel.h"
#include "wm.h"
#include "vfs.h"
#include "net.h"
#include "services.h"
#include "md4.h"

extern void notepad_open_file(const char *name);
extern const char *current_user(void);

#define SSH_CFG  "/system/ssh/sshd.cfg"
#define SSH_FPR  "/system/ssh/fingerprint.txt"
#define SSH_KEYS "/system/ssh/authorized_keys"
#define SMB_CFG  "/system/smb/smb.cfg"

static void draw_check(int x, int y, int on) {
    gfx_fill(x, y, 13, 13, COL_WHITE);
    gfx_rect(x, y, 13, 13, COL_BLACK);
    if (on) {
        for (int i = 0; i < 4; i++) gfx_fill(x + 3 + i, y + 6 + i, 1, 2, COL_BLACK);
        for (int i = 0; i < 5; i++) gfx_fill(x + 6 + i, y + 8 - i, 1, 2, COL_BLACK);
    }
}
static int hit(int mx, int my, int x, int y, int w, int h) { return mx >= x && mx < x + w && my >= y && my < y + h; }

// key=value lines -> callback
static void cfg_parse(const char *path, void (*kv)(void *st, const char *k, const char *v), void *st) {
    static char text[2048];
    int64_t n = vfs_read_file(path, text, sizeof(text) - 1);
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
static uint32_t parse_u32(const char *v) { uint32_t n = 0; for (; *v >= '0' && *v <= '9'; v++) n = n * 10 + (uint32_t)(*v - '0'); return n; }

static void my_ip(char *out, int cap) {
    uint32_t ip = net_local_ip();
    if (ip) net_ip_str(ip, out, cap); else ksnprintf(out, cap, "(no network)");
}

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
        "# password_login: 1 = the account password works, 0 = only keys in authorized_keys\r\n"
        "password_login=%d\r\n"
        "# max_sessions: connections at the same time (1-8)\r\n"
        "max_sessions=%d\r\n", (unsigned)s->port, s->password_login, s->max_sessions);
    vfs_mkdir_p("/system/ssh");
    if (vfs_write_file(SSH_CFG, buf, strlen(buf)) < 0) return -1;
    s->dirty = 0;
    return 0;
}

static void rs_wipe(rs_state_t *s) { explicit_bzero(s->old_pw, sizeof(s->old_pw)); explicit_bzero(s->new_pw, sizeof(s->new_pw)); }

static void rs_pw_confirm(const char *text, void *user) {
    rs_state_t *s = (rs_state_t *)user;
    if (!wm_find_by_user(user) || !text) return;
    if (strcmp(text, s->new_pw)) { rs_wipe(s); wm_msgbox("Remote Shell", "The two passwords are not the same. Nothing was changed."); return; }
    int r = setup_set_password(current_user(), s->old_pw, s->new_pw);
    int removed = s->new_pw[0] == 0;
    rs_wipe(s);
    if (r == -1) wm_msgbox("Remote Shell", "The current password is not right. Nothing was changed.");
    else if (r == -3) wm_msgbox("Remote Shell", "Passwords can be up to 60 characters.");
    else if (r < 0) wm_msgbox("Remote Shell", "Could not save C:\\system\\setup.cfg.");
    else wm_msgbox("Remote Shell", removed ? "The password was removed. SSH logins with a password are refused now."
                                           : "Password changed. It is also the one for the logon screen.");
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

static const struct { int x, w; const char *label; } rs_btn[] = {
    { 10, 70, "Apply" }, { 86, 176, "Edit authorized_keys" }, { 268, 80, "View log" },
};

static int rs_event(window_t *w, wm_msg_t *m) {
    rs_state_t *s = (rs_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int by = cy + ch - 32;
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            int on = services_get("ssh") == 1;
            draw_check(cx + 14, cy + 14, on);
            gfx_text_bold(cx + 34, cy + 14, "Allow remote logins (SSH server on)", COL_BLACK, 1);
            gfx_text_t(cx + 34, cy + 28, "Use this computer's command shell from another computer.", 0x404040, 1);
            char b[200];
            ksnprintf(b, sizeof(b), "Status: %s", services_status("ssh"));
            gfx_text_t(cx + 34, cy + 44, b, 0x104080, 1);
            const char *acct = setup_account_name();
            char ip[20]; my_ip(ip, sizeof(ip));
            if (s->port != 22) ksnprintf(b, sizeof(b), "Connect with:  ssh -p %u %s@%s", (unsigned)s->port, acct ? acct : current_user(), ip);
            else ksnprintf(b, sizeof(b), "Connect with:  ssh %s@%s", acct ? acct : current_user(), ip);
            gfx_text_t(cx + 34, cy + 60, b, COL_BLACK, 1);
            char fp[80];
            int64_t n = vfs_read_file(SSH_FPR, fp, sizeof(fp) - 1);
            if (n > 0) { fp[n] = 0; for (int i = 0; fp[i]; i++) if (fp[i] == '\r' || fp[i] == '\n') { fp[i] = 0; break; } }
            else strcpy(fp, "(made when the SSH server first starts)");
            ksnprintf(b, sizeof(b), "Host key:  %s", fp);
            gfx_text_t(cx + 34, cy + 76, b, COL_BLACK, 1);
            gfx_text_t(cx + 34, cy + 90, "ssh shows this on the first connection: it must match.", 0x606060, 1);

            wm_draw_groupbox(cx + 8, cy + 112, cw - 16, 88, s->dirty ? "Settings (C:\\system\\ssh\\sshd.cfg) - not applied yet" : "Settings (C:\\system\\ssh\\sshd.cfg)");
            gfx_text_t(cx + 20, cy + 138, "Port:", COL_BLACK, 1);
            wm_draw_field(cx + 150, cy + 133, 70, 18);
            ksnprintf(b, sizeof(b), "%u", (unsigned)s->port);
            gfx_text_t(cx + 154, cy + 138, b, COL_BLACK, 1);
            gfx_text_t(cx + 230, cy + 138, "(22 = normal SSH port)", 0x606060, 1);
            draw_check(cx + 20, cy + 162, s->password_login);
            gfx_text_t(cx + 40, cy + 165, "Allow logins with the account password", COL_BLACK, 1);
            gfx_text_t(cx + 40, cy + 179, "(off: only keys listed in authorized_keys)", 0x606060, 1);

            wm_draw_groupbox(cx + 8, cy + 212, cw - 16, 72, "Account");
            ksnprintf(b, sizeof(b), "User: %s    Password: %s", acct ? acct : "(no account yet)",
                      setup_has_password() ? "set" : "not set (password logins refused)");
            gfx_text_t(cx + 20, cy + 234, b, setup_has_password() ? COL_BLACK : 0xA00000, 1);
            wm_draw_button(cx + 20, cy + 252, 150, 22, setup_has_password() ? "Change password..." : "Set password...", 0);
            gfx_text_t(cx + 180, cy + 258, "Also used by the logon screen.", 0x606060, 1);

            gfx_text_t(cx + 12, cy + 298, "Only this account can log in. After 3 wrong passwords the", 0x404040, 1);
            gfx_text_t(cx + 12, cy + 310, "connection ends; 6 failures in 10 minutes block the address", 0x404040, 1);
            gfx_text_t(cx + 12, cy + 322, "for 10 minutes. Port forwarding and file transfer are off.", 0x404040, 1);

            wm_draw_separator_h(cx + 8, by - 6, cw - 16);
            for (int i = 0; i < 3; i++) wm_draw_button(cx + rs_btn[i].x, by, rs_btn[i].w, 22, rs_btn[i].label, 0);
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
                if (hit(mx, my, rs_btn[0].x, by - cy, rs_btn[0].w, 22)) {
                    if (rs_save(s) < 0) { wm_msgbox("Remote Shell", "Could not save C:\\system\\ssh\\sshd.cfg."); return 0; }
                    services_restart("ssh");
                    wm_msgbox("Remote Shell", services_get("ssh") == 1 ? "Saved. The SSH server was restarted with the new settings."
                                                                       : "Saved. Tick \"Allow remote logins\" to start the SSH server.");
                } else if (hit(mx, my, rs_btn[1].x, by - cy, rs_btn[1].w, 22)) {
                    vfs_stat_t st;
                    if (vfs_stat(SSH_KEYS, &st) < 0) {
                        const char *t = "# One public key per line, as in ~/.ssh/id_ed25519.pub on the other computer:\r\n"
                                        "# ssh-ed25519 AAAA... you@laptop\r\n";
                        vfs_mkdir_p("/system/ssh");
                        vfs_write_file(SSH_KEYS, t, strlen(t));
                    }
                    notepad_open_file("C:\\system\\ssh\\authorized_keys");
                } else if (hit(mx, my, rs_btn[2].x, by - cy, rs_btn[2].w, 22)) {
                    vfs_stat_t st;
                    if (vfs_stat("/system/ssh/sshd.log", &st) < 0) wm_msgbox("Remote Shell", "There is no log yet.");
                    else notepad_open_file("C:\\system\\ssh\\sshd.log");
                }
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 10, 10, 330, 24)) {
                int on = services_get("ssh") == 1;
                if (!on && s->dirty && rs_save(s) < 0) return 0;
                int r = services_set("ssh", !on);
                if (r == -2) wm_msgbox("Remote Shell", "The SSH server program (sshd) is not in this build.");
                else if (r < 0) wm_msgbox("Remote Shell", "Could not save C:\\system\\services.cfg.");
                else if (!on && !setup_has_password() && s->password_login)
                    wm_msgbox("Remote Shell", "The SSH server is on, but the account has no password: set one below, or add a key to authorized_keys.");
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 150, 133, 70, 18)) {
                char t[12]; ksnprintf(t, sizeof(t), "%u", (unsigned)s->port);
                wm_prompt("Remote Shell", "Port (1-65535, 22 is the normal SSH port):", t, rs_port_done, s);
                return 0;
            }
            if (hit(mx, my, 16, 158, 380, 34)) { s->password_login = !s->password_login; s->dirty = 1; wm_invalidate(w); return 0; }
            if (hit(mx, my, 20, 252, 150, 22)) {
                rs_wipe(s);
                if (setup_has_password()) wm_prompt_password("Remote Shell", "Current password:", rs_pw_old, s);
                else wm_prompt_password("Remote Shell", "New password for the account:", rs_pw_new, s);
                return 0;
            }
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
    char    user[32], share[16], nthash[33];
    int     read_only, signing, dirty, tick;
    char    new_pw[64];
} fs_state_t;

#define FS_W 540
#define FS_H 470

static void fs_kv(void *p, const char *k, const char *v) {
    fs_state_t *s = (fs_state_t *)p;
    if (!strcmp(k, "user") && *v) { strncpy(s->user, v, sizeof(s->user) - 1); }
    else if (!strcmp(k, "share") && *v) { strncpy(s->share, v, sizeof(s->share) - 1); }
    else if (!strcmp(k, "nthash") && strlen(v) == 32) { strcpy(s->nthash, v); }
    else if (!strcmp(k, "read_only")) s->read_only = v[0] == '1';
    else if (!strcmp(k, "signing")) s->signing = strcmp(v, "enabled") != 0;
}
static void fs_load(fs_state_t *s) {
    memset(s->user, 0, sizeof(s->user)); memset(s->share, 0, sizeof(s->share)); s->nthash[0] = 0;
    const char *a = setup_account_name();
    strncpy(s->user, a ? a : current_user(), sizeof(s->user) - 1);
    strcpy(s->share, "C");
    s->read_only = 0; s->signing = 1; s->dirty = 0;
    cfg_parse(SMB_CFG, fs_kv, s);
}
static int fs_save(fs_state_t *s) {
    char buf[900];
    ksnprintf(buf, sizeof(buf),
        "# SmolOS file sharing (Control Panel > File Sharing edits this file).\r\n"
        "# user: the name to log on with from the other computer\r\n"
        "user=%s\r\n"
        "# nthash: the sharing password, hashed (set it in Control Panel > File Sharing)\r\n"
        "nthash=%s\r\n"
        "# share: the share name (\\\\%s\\%s)\r\n"
        "share=%s\r\n"
        "# read_only: 1 = other computers can only read\r\n"
        "read_only=%d\r\n"
        "# signing: required (recommended) or enabled\r\n"
        "signing=%s\r\n",
        s->user, s->nthash, setup_computer_name(), s->share, s->share, s->read_only, s->signing ? "required" : "enabled");
    vfs_mkdir_p("/system/smb");
    int r = vfs_write_file(SMB_CFG, buf, strlen(buf)) < 0 ? -1 : 0;
    explicit_bzero(buf, sizeof(buf));
    if (r == 0) s->dirty = 0;
    return r;
}

static int valid_name(const char *t, int max) {
    int n = (int)strlen(t);
    if (n == 0 || n > max) return 0;
    for (int i = 0; i < n; i++) if (strchr("\\/:*?\"<>|= ", t[i]) || t[i] < 0x21 || t[i] > 0x7E) return 0;
    return 1;
}
static void fs_user_done(const char *text, void *user) {
    fs_state_t *s = (fs_state_t *)user; window_t *w = wm_find_by_user(user);
    if (!w || !text) return;
    if (!valid_name(text, 30)) { wm_msgbox("File Sharing", "Use 1 to 30 letters, digits or - _ . for the user name."); return; }
    strcpy(s->user, text); s->dirty = 1; wm_invalidate(w);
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
    // NT hash = MD4 of the password as UTF-16LE (what NTLM logons need)
    uint8_t u16[128], h[16];
    size_t n = strlen(s->new_pw);
    for (size_t i = 0; i < n; i++) { u16[2 * i] = (uint8_t)s->new_pw[i]; u16[2 * i + 1] = 0; }
    md4(u16, 2 * n, h);
    explicit_bzero(u16, sizeof(u16)); explicit_bzero(s->new_pw, sizeof(s->new_pw));
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) { s->nthash[2 * i] = hx[h[i] >> 4]; s->nthash[2 * i + 1] = hx[h[i] & 15]; }
    s->nthash[32] = 0;
    explicit_bzero(h, sizeof(h));
    if (fs_save(s) < 0) { wm_msgbox("File Sharing", "Could not save C:\\system\\smb\\smb.cfg."); return; }
    services_restart("smb");
    wm_msgbox("File Sharing", "Sharing password saved.");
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
    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            int on = services_get("smb") == 1;
            draw_check(cx + 14, cy + 14, on);
            gfx_text_bold(cx + 34, cy + 14, "Share drive C: on the network (SMB server on)", COL_BLACK, 1);
            gfx_text_t(cx + 34, cy + 28, "Windows, macOS and Linux computers can open your files.", 0x404040, 1);
            char b[200], ip[20];
            ksnprintf(b, sizeof(b), "Status: %s", services_status("smb"));
            gfx_text_t(cx + 34, cy + 44, b, 0x104080, 1);
            my_ip(ip, sizeof(ip));
            ksnprintf(b, sizeof(b), "Open  \\\\%s\\%s  or  \\\\%s\\%s", setup_computer_name(), s->share, ip, s->share);
            gfx_text_t(cx + 34, cy + 60, b, COL_BLACK, 1);
            ksnprintf(b, sizeof(b), "and log on as '%s' with the sharing password.", s->user);
            gfx_text_t(cx + 34, cy + 74, b, COL_BLACK, 1);

            wm_draw_groupbox(cx + 8, cy + 96, cw - 16, 132, s->dirty ? "Settings (C:\\system\\smb\\smb.cfg) - not applied yet" : "Settings (C:\\system\\smb\\smb.cfg)");
            gfx_text_t(cx + 20, cy + 122, "User name:", COL_BLACK, 1);
            wm_draw_field(cx + 150, cy + 117, 200, 18);
            gfx_text_t(cx + 154, cy + 122, s->user, COL_BLACK, 1);
            gfx_text_t(cx + 20, cy + 148, "Share name:", COL_BLACK, 1);
            wm_draw_field(cx + 150, cy + 143, 120, 18);
            gfx_text_t(cx + 154, cy + 148, s->share, COL_BLACK, 1);
            draw_check(cx + 20, cy + 172, s->read_only);
            gfx_text_t(cx + 40, cy + 175, "Read-only (other computers cannot change anything)", COL_BLACK, 1);
            draw_check(cx + 20, cy + 196, s->signing);
            gfx_text_t(cx + 40, cy + 199, "Require signed messages (recommended; stops tampering)", COL_BLACK, 1);

            wm_draw_groupbox(cx + 8, cy + 240, cw - 16, 62, "Sharing password");
            ksnprintf(b, sizeof(b), "%s", s->nthash[0] ? "Set. It is not the account password." : "NOT SET - nobody can log on yet.");
            gfx_text_t(cx + 20, cy + 260, b, s->nthash[0] ? COL_BLACK : 0xA00000, 1);
            wm_draw_button(cx + 20, cy + 274, 232, 22, s->nthash[0] ? "Change sharing password..." : "Set sharing password...", 0);

            gfx_text_t(cx + 12, cy + 312, "C:\\system (passwords, keys, settings) is never shared.", 0x404040, 1);
            gfx_text_t(cx + 12, cy + 324, "No guest access. 3 wrong passwords end a connection.", 0x404040, 1);

            wm_draw_separator_h(cx + 8, by - 6, cw - 16);
            wm_draw_button(cx + 10, by, 70, 22, "Apply", 0);
            wm_draw_button(cx + 86, by, 80, 22, "View log", 0);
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
                if (hit(mx, my, 10, by - cy, 70, 22)) {
                    if (fs_save(s) < 0) { wm_msgbox("File Sharing", "Could not save C:\\system\\smb\\smb.cfg."); return 0; }
                    services_restart("smb");
                    wm_msgbox("File Sharing", services_get("smb") == 1 ? "Saved. The file sharing server was restarted with the new settings."
                                                                       : "Saved. Tick \"Share drive C:\" to start sharing.");
                } else if (hit(mx, my, 86, by - cy, 80, 22)) {
                    vfs_stat_t st;
                    if (vfs_stat("/system/smb/smbd.log", &st) < 0) wm_msgbox("File Sharing", "There is no log yet.");
                    else notepad_open_file("C:\\system\\smb\\smbd.log");
                }
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 10, 10, 380, 24)) {
                int on = services_get("smb") == 1;
                if (!on && s->dirty && fs_save(s) < 0) return 0;
                int r = services_set("smb", !on);
                if (r == -2) wm_msgbox("File Sharing", "The file sharing program (smbd) is not in this build.");
                else if (r < 0) wm_msgbox("File Sharing", "Could not save C:\\system\\services.cfg.");
                else if (!on && !s->nthash[0]) wm_msgbox("File Sharing", "Sharing is on, but no sharing password is set yet: set one below.");
                wm_invalidate(w);
                return 0;
            }
            if (hit(mx, my, 150, 117, 200, 18)) { wm_prompt("File Sharing", "User name for logons from other computers:", s->user, fs_user_done, s); return 0; }
            if (hit(mx, my, 150, 143, 120, 18)) { wm_prompt("File Sharing", "Share name (\\\\computer\\name):", s->share, fs_share_done, s); return 0; }
            if (hit(mx, my, 16, 168, 420, 20)) { s->read_only = !s->read_only; s->dirty = 1; wm_invalidate(w); return 0; }
            if (hit(mx, my, 16, 192, 420, 20)) { s->signing = !s->signing; s->dirty = 1; wm_invalidate(w); return 0; }
            if (hit(mx, my, 20, 274, 232, 22)) {
                explicit_bzero(s->new_pw, sizeof(s->new_pw));
                wm_prompt_password("File Sharing", "New sharing password (8 or more characters):", fs_pw_new, s);
                return 0;
            }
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
