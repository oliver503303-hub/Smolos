// SmolOS — the serial console (v5.5, Server edition).
//
// Proxmox's "Serial terminal" (xterm.js, `qm terminal`), `virsh console`
// and a plain `-serial` socket all talk to the VM's first serial port.
// The kernel log is written there as it always was; press Enter and a
// sign-in prompt appears. Administrators sign in with their password (as
// over the network: an account without a password cannot) and get the
// Terminal's commands, run as them, with line editing and a history.
//
// From the sign-in prompt on the kernel log stays off the port (it is
// still kept in memory: the "log" command, Log Center). "exit", Ctrl-D
// or 15 minutes without input sign out; a half-typed sign-in is dropped
// after a minute. A wrong password costs 2 seconds, five in a row 30.
//
// The port is polled every 20 ms: QEMU holds input back while the
// UART's FIFO is full, so nothing typed or pasted is lost.
#include "kernel.h"
#include "net.h"
#include "users.h"
#include "cmdshell.h"
#include "services.h"
#include "smolos/version.h"

void serial_quiet(int on);
void serial_raw(const char *s, int n);
int  serial_rx(void);

#define LINE_MAX_    255
#define HIST         16
#define POLL_MS      20
#define SIGNIN_IDLE  (60u * 100)          // ticks (100 Hz): a half-typed sign-in
#define SHELL_IDLE   (15u * 60 * 100)     // ticks: a signed-in session without input

enum { S_IDLE, S_USER, S_PASS, S_SHELL };

static int      g_state = S_IDLE;
static char     g_line[LINE_MAX_ + 1];
static int      g_n;
static int      g_esc;                    // 0, 1 = ESC seen, 2 = CSI (ESC [ or ESC O)
static int      g_cr;                     // the last byte was a CR (a CR LF is one Enter)
static char     g_user[64];
static uint32_t g_uid;
static uint64_t g_last;                   // the tick of the last input
static int      g_fails;
static char     g_hist[HIST][LINE_MAX_ + 1];
static int      g_hist_n, g_hist_pos;
static cmd_ctx_t g_ctx;

static void out(const char *s) { serial_raw(s, (int)strlen(s)); }
static void outn(const char *s, int n) { serial_raw(s, n); }

// output of a command: one line, CR LF
static void con_line(cmd_ctx_t *c, const char *text) {
    (void)c;
    out(text);
    out("\r\n");
}

static void prompt(void) {
    char p[VFS_PATH_MAX + 128];
    ksnprintf(p, sizeof(p), "%s@%s C:", g_user, setup_computer_name());
    int o = (int)strlen(p);
    for (const char *s = g_ctx.cwd; *s && o < (int)sizeof(p) - 4; s++) p[o++] = *s == '/' ? '\\' : *s;
    if (!g_ctx.cwd[1]) p[o++] = '\\';     // "/" -> "C:\"
    p[o++] = '>'; p[o++] = ' '; p[o] = 0;
    out(p);
}

static void banner(void) {
    char ip[20] = "-", b[256];
    uint32_t a = net_local_ip();
    if (a) net_ip_str(a, ip, sizeof(ip));
    out("\r\n\r\n");
    ksnprintf(b, sizeof(b), "SmolOS %s %s - %s (serial console)\r\n", SMOLOS_EDITION_SERVER, SMOLOS_VERSION_STR, setup_computer_name());
    out(b);
    if (a) { ksnprintf(b, sizeof(b), "Web admin: https://%s:5001 (http://%s:5000)\r\n", ip, ip); out(b); }
    out("Sign in with an Administrator account.\r\n\r\n");
}

static void login_prompt(void) {
    char b[96];
    ksnprintf(b, sizeof(b), "%s login: ", setup_computer_name());
    out(b);
    g_n = 0;
    g_state = S_USER;
}

static void to_idle(void) {
    explicit_bzero(g_line, sizeof(g_line));
    g_n = 0;
    g_state = S_IDLE;
    g_uid = 0;
    g_user[0] = 0;
    serial_quiet(0);
}

static void sign_out(const char *why) {
    if (why) { out(why); out("\r\n"); }
    kprintf("[console] %s signed out of the serial console\n", g_user);
    task_set_uid(task_current(), 0);
    // the next person to sign in must not recall these commands
    explicit_bzero(g_hist, sizeof(g_hist));
    g_hist_n = g_hist_pos = 0;
    to_idle();
    out("\r\n");
}

static void try_login(void) {
    g_line[g_n] = 0;
    int r = users_login_network(g_user, g_line);
    explicit_bzero(g_line, sizeof(g_line));
    g_n = 0;
    out("\r\n");
    if (r > 0 && users_is_admin((uint32_t)r)) {
        user_info_t u;
        g_uid = (uint32_t)r;
        if (users_get(g_uid, &u) == 0) { strncpy(g_user, u.name, sizeof(g_user) - 1); g_user[sizeof(g_user) - 1] = 0; }
        g_fails = 0;
        kprintf("[console] %s signed in on the serial console\n", g_user);
        memset(&g_ctx, 0, sizeof(g_ctx));
        g_ctx.line = con_line;
        g_ctx.remote = 1;                     // no desktop windows
        char home[VFS_PATH_MAX];
        vfs_stat_t st;
        strcpy(g_ctx.cwd, "/");
        users_ensure_home(g_uid);
        if (users_home(g_uid, home, sizeof(home)) == 0) {
            uint32_t old = cred_enter_system();
            if (vfs_stat(home, &st) == 0 && st.is_dir) { strncpy(g_ctx.cwd, home, sizeof(g_ctx.cwd) - 1); g_ctx.cwd[sizeof(g_ctx.cwd) - 1] = 0; }
            cred_leave(old);
        }
        task_set_uid(task_current(), g_uid);
        g_state = S_SHELL;
        g_hist_pos = g_hist_n;
        out("Type 'help' for the commands, 'exit' to sign out.\r\n");
        prompt();
        return;
    }
    g_fails++;
    kprintf("[console] failed sign-in for '%s' on the serial console (%d in a row)\n", g_user, g_fails);
    task_sleep_ms(g_fails >= 5 ? 30000 : 2000);
    // what was typed meanwhile is not a new attempt
    while (serial_rx() >= 0) { }
    out(g_fails >= 5 ? "Login incorrect. Too many tries: wait a little.\r\n\r\n" : "Login incorrect\r\n\r\n");
    if (g_fails >= 5) g_fails = 3;
    login_prompt();
}

// replace what is typed on the prompt line (history recall)
static void set_line(const char *s) {
    while (g_n > 0) { out("\b \b"); g_n--; }
    int n = (int)strlen(s);
    if (n > LINE_MAX_) n = LINE_MAX_;
    memcpy(g_line, s, (size_t)n);
    g_n = n;
    outn(g_line, g_n);
}

static void run_line(void) {
    g_line[g_n] = 0;
    char *s = g_line;
    while (*s == ' ') s++;
    int l = (int)strlen(s);
    while (l > 0 && s[l - 1] == ' ') s[--l] = 0;
    g_n = 0;
    if (*s && (g_hist_n == 0 || strcmp(g_hist[(g_hist_n - 1) % HIST], s))) {
        strcpy(g_hist[g_hist_n % HIST], s);
        g_hist_n++;
    }
    g_hist_pos = g_hist_n;
    if (!strcmp(s, "exit") || !strcmp(s, "logout") || !strcmp(s, "quit")) { sign_out("Signed out."); return; }
    // an account removed or no longer an Administrator: its session ends
    if (!users_is_admin(g_uid)) { sign_out("This account is not an Administrator any more: signed out."); return; }
    if (*s) {
        char cmd[LINE_MAX_ + 1];
        strcpy(cmd, s);
        g_ctx.clear = 0;
        cmd_run(&g_ctx, cmd);
        if (g_ctx.clear) out("\x1b[2J\x1b[H");
    }
    prompt();
}

static void on_byte(uint8_t ch) {
    g_last = pit_ticks();
    // Enter is CR (xterm.js, most terminals), LF, or CR LF
    int cr = g_cr;
    g_cr = ch == '\r';
    if (ch == '\n' && cr) return;
    if (ch == '\n') ch = '\r';
    if (g_state == S_IDLE) {
        if (ch == '\r') {
            serial_quiet(1);
            banner();
            login_prompt();
        }
        return;
    }
    // escape sequences: arrow keys recall the history, the rest is ignored
    if (g_esc == 1) { g_esc = (ch == '[' || ch == 'O') ? 2 : 0; return; }
    if (g_esc == 2) {
        if (ch >= 0x40 && ch <= 0x7E) {
            g_esc = 0;
            if (g_state == S_SHELL && ch == 'A' && g_hist_pos > 0 && g_hist_pos > g_hist_n - HIST) {
                g_hist_pos--;
                set_line(g_hist[g_hist_pos % HIST]);
            } else if (g_state == S_SHELL && ch == 'B' && g_hist_pos < g_hist_n) {
                g_hist_pos++;
                set_line(g_hist_pos == g_hist_n ? "" : g_hist[g_hist_pos % HIST]);
            }
        }
        return;
    }
    if (ch == 0x1B) { g_esc = 1; return; }
    if (ch == '\r') {
        out("\r\n");
        if (g_state == S_USER) {
            g_line[g_n] = 0;
            if (!g_n) { login_prompt(); return; }
            strncpy(g_user, g_line, sizeof(g_user) - 1); g_user[sizeof(g_user) - 1] = 0;
            g_n = 0;
            out("Password: ");
            g_state = S_PASS;
        } else if (g_state == S_PASS) {
            try_login();
        } else {
            run_line();
        }
        return;
    }
    if (ch == 0x7F || ch == 0x08) {
        if (g_n > 0) { g_n--; if (g_state != S_PASS) out("\b \b"); }
        return;
    }
    if (ch == 0x03) {                           // Ctrl-C: drop the line
        explicit_bzero(g_line, sizeof(g_line));
        g_n = 0;
        out("^C\r\n");
        if (g_state == S_SHELL) { g_hist_pos = g_hist_n; prompt(); }
        else login_prompt();
        return;
    }
    if (ch == 0x04) {                           // Ctrl-D on an empty line: sign out
        if (g_state == S_SHELL && g_n == 0) { out("exit\r\n"); sign_out("Signed out."); }
        else if (g_state != S_SHELL && g_n == 0) { out("\r\n"); to_idle(); }
        return;
    }
    if (ch == 0x15) {                           // Ctrl-U: erase the line
        while (g_n > 0) { g_n--; if (g_state != S_PASS) out("\b \b"); }
        return;
    }
    if (ch == 0x0C && g_state == S_SHELL) {     // Ctrl-L: clear the screen
        out("\x1b[2J\x1b[H");
        prompt();
        outn(g_line, g_n);
        return;
    }
    if (ch >= 0x20 && ch <= 0x7E && g_n < LINE_MAX_ && (g_state != S_USER || g_n < (int)sizeof(g_user) - 1)) {
        g_line[g_n++] = (char)ch;
        if (g_state != S_PASS) outn((const char *)&ch, 1);
    }
}

static void con_task(void *arg) {
    (void)arg;
    for (;;) {
        task_sleep_ms(POLL_MS);
        if (services_get("serial") != 1) {
            // switched off (Control Panel > Terminal & SSH): end a session,
            // and let what is typed go by
            if (g_state == S_SHELL) sign_out("\r\nThe serial console was turned off.");
            else if (g_state != S_IDLE) { out("\r\n"); to_idle(); }
            while (serial_rx() >= 0) { }
            continue;
        }
        int ch, k = 0;
        while (k < 512 && (ch = serial_rx()) >= 0) { k++; on_byte((uint8_t)ch); }
        uint64_t idle = pit_ticks() - g_last;
        if ((g_state == S_USER || g_state == S_PASS) && idle > SIGNIN_IDLE) {
            out("\r\n");
            to_idle();
        } else if (g_state == S_SHELL && idle > SHELL_IDLE) {
            out("\r\n");
            sign_out("Signed out after 15 minutes without input.");
        }
    }
}

void srv_serial_init(void) {
    if (serial_rx() == -2) { kprintf("[console] no serial port: the serial console is off\n"); return; }
    while (serial_rx() >= 0) { }              // whatever came before the boot
    if (!task_spawn_kernel("ttyS0", con_task, 0)) { kprintf("[console] cannot start the serial console\n"); return; }
    kprintf("[console] serial console on COM1: press Enter to sign in\n");
}
