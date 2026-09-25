// SmolOS Server edition — the computer's own screen (v5.5).
//
// A server is managed from a web browser, so its screen shows where to
// go instead of a desktop: the addresses of the web admin (plain HTTP on
// port 5000 while the server is not set up yet, HTTPS on 5001 after),
// its .local name, the network, and a few live numbers. An Administrator
// can turn the desktop on in the web admin (Control Panel > Hardware &
// Power) or with the Terminal's `desktop on`: the window manager then
// takes over this screen (at once), and from the next start on.
//
// Also works in the text-only fallback (no graphics mode): the same
// lines in 80x25 text.
//
// Without an IDE disk (a SCSI, VirtIO or SATA disk, or a q35 machine,
// whose disks sit on AHCI) C: is a RAM disk and there are no programs
// (they come from the disk), so no web admin either: this screen says
// what to change, in place of the desktop hint. (Started from the CD
// without installing, the programs come from the CD and the web admin
// warns too.)
#include "kernel.h"
#include "vfs.h"
#include "net.h"
#include "users.h"
#include "services.h"
#include "netcfg.h"
#include "smolos/version.h"
#include "smolos/abi.h"

#define BG_A     0x0B2A4A
#define BG_B     0x12507F
#define BAND     0x08213B
#define CARD     0xF4F7FB
#define CARD_LN  0xDCE4EE
#define INK      0x1F2D3D
#define INK_2    0x5B6B7C
#define LINK     0x0A6ED1
#define OK_GREEN 0x1AA260
#define WARN     0xD9822B

static volatile int g_stop, g_drawing, g_wm_started;
extern void wm_main_task(void *);
extern void sysstat_fill(smol_stats_t *s);

#define NLINES 16
static char g_prev[NLINES][96];
static int  g_x0, g_y0, g_cw;

static void fmt_ip(uint32_t ip, char *out, int cap) { net_ip_str(ip, out, cap); }

// one line of the card: redrawn only when its text changed. The area
// is cleared at the largest size the line is ever drawn at; text that
// would not fit the card is drawn smaller.
static void line(int i, int y, const char *text, uint32_t color, int scale, int force) {
    if (!force && !strcmp(g_prev[i], text)) return;
    strncpy(g_prev[i], text, sizeof(g_prev[i]) - 1);
    g_prev[i][sizeof(g_prev[i]) - 1] = 0;
    int room = g_cw - 60;
    gfx_fill(g_x0 + 30, y - 2, room, 8 * scale + 4, CARD);
    int s = scale;
    while (s > 1 && (int)strlen(text) * 8 * s > room) s--;
    int dy = (scale - s) * 4;                        // keep smaller text centred on the line
    if (s >= 2) gfx_text_bold(g_x0 + 30, y + dy, text, color, s);
    else gfx_text_t(g_x0 + 30, y + dy, text, color, s);
}

static void draw_frame(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    gfx_gradient_v(0, 0, W, H, BG_A, BG_B);
    gfx_fill(0, 0, W, 56, BAND);
    gfx_fill_round(20, 10, 36, 36, 8, 0x1E6FD8);
    gfx_gradient_v_round(22, 12, 32, 32, 7, 3, 0x6FB8FF, 0x1A5FC8);
    gfx_text_bold(30, 20, "S", COL_WHITE, 2);
    gfx_text_bold(70, 20, SMOLOS_NAME " Server", COL_WHITE, 2);
    const char *ver = SMOLOS_VERSION_TAG;
    gfx_text_t(W - 20 - (int)strlen(ver) * 8, 24, ver, 0xA9C4E4, 1);
    g_cw = W < 820 ? W - 40 : 780;
    int ch = 470;
    g_x0 = (W - g_cw) / 2;
    g_y0 = 56 + (H - 56 - ch) / 2;
    if (g_y0 < 70) g_y0 = 70;
    gfx_fill_round(g_x0 + 4, g_y0 + 6, g_cw, ch, 14, 0x061A30);   // shadow
    gfx_fill_round(g_x0, g_y0, g_cw, ch, 14, CARD);
    gfx_fill(g_x0 + 30, g_y0 + 238, g_cw - 60, 1, CARD_LN);
    gfx_text_t(20, H - 22, "This screen only shows the status. Everything is done in the web browser.", 0x9DB8D8, 1);
    for (int i = 0; i < NLINES; i++) g_prev[i][0] = 0;
}

static void uptime_str(uint64_t secs, char *out, int cap) {
    uint64_t d = secs / 86400, h = secs / 3600 % 24, m = secs / 60 % 60, s = secs % 60;
    if (d) ksnprintf(out, cap, "%lu day%s %02lu:%02lu:%02lu", (unsigned long)d, d == 1 ? "" : "s", (unsigned long)h, (unsigned long)m, (unsigned long)s);
    else ksnprintf(out, cap, "%02lu:%02lu:%02lu", (unsigned long)h, (unsigned long)m, (unsigned long)s);
}

static uint64_t g_prev_ticks, g_prev_idle;
static int g_cpu;

static void compose(char lines[NLINES][96], uint32_t colors[NLINES]) {
    for (int i = 0; i < NLINES; i++) { lines[i][0] = 0; colors[i] = INK; }
    static smol_stats_t st;
    sysstat_fill(&st);
    if (g_prev_ticks && st.ticks > g_prev_ticks) {
        uint64_t dt = st.ticks - g_prev_ticks, di = st.idle_ticks - g_prev_idle;
        g_cpu = (int)(100 - (di >= dt ? 100 : di * 100 / dt));
    }
    // v5.6 Phase 5: with 2 or more cores, the mean of all cores' use
    static uint64_t prev_busy[8], prev_all[8];
    if (st.cores >= 2) {
        uint64_t b = 0, a = 0;
        for (uint32_t k = 0; k < st.cores && k < 8; k++) {
            if (prev_all[k] && st.core_all[k] > prev_all[k]) { b += st.core_busy[k] - prev_busy[k]; a += st.core_all[k] - prev_all[k]; }
            prev_busy[k] = st.core_busy[k]; prev_all[k] = st.core_all[k];
        }
        if (a) g_cpu = (int)(b >= a ? 100 : b * 100 / a);
    }
    g_prev_ticks = st.ticks; g_prev_idle = st.idle_ticks;
    int ready = !users_demo() && !users_damaged();
    char ip[20]; fmt_ip(st.ip, ip, sizeof(ip));
    const char *local = netcfg_mdns() ? mdns_name() : 0;
    const uint8_t *img; uint32_t isz;
    int no_programs = !st.vol_on_disk && pak_find("webadmind", &img, &isz) != 0;
    if (no_programs) {
        // no IDE disk and so no programs: there is no web admin to open
        ksnprintf(lines[0], 96, "No disk found: this server cannot start");
        colors[0] = WARN;
        ksnprintf(lines[1], 96, "Its programs and C: are on a disk it cannot see. See below.");
    } else if (users_damaged()) {
        ksnprintf(lines[0], 96, "The account list is damaged");
        colors[0] = WARN;
        ksnprintf(lines[1], 96, "C:\\system\\users.cfg could not be read. See the serial log.");
    } else if (ready) {
        ksnprintf(lines[0], 96, "Manage this server in a web browser:");
        ksnprintf(lines[1], 96, "Sign in with an Administrator account (HTTPS).");
    } else {
        ksnprintf(lines[0], 96, "Set up this server in a web browser:");
        ksnprintf(lines[1], 96, "Open one of these addresses on a computer in the same network.");
    }
    if (no_programs) {
        // (no addresses: nothing answers there)
    } else if (!st.ip) {
        ksnprintf(lines[2], 96, "waiting for a network address...");
        colors[2] = WARN;
    } else {
        ksnprintf(lines[2], 96, ready ? "https://%s:5001" : "http://%s:5000", ip);
        colors[2] = LINK;
        if (local) { ksnprintf(lines[3], 96, ready ? "https://%s:5001" : "http://%s:5000", local); colors[3] = LINK; }
    }
    ksnprintf(lines[4], 96, "Server name   %s", setup_computer_name());
    static const char *const src[] = { "no address", "DHCP", "fixed address", "fallback address (no DHCP server answered)" };
    if (!st.link_up) ksnprintf(lines[5], 96, "Network       %s", net_status_str());
    else ksnprintf(lines[5], 96, "Network       %s  %s", st.ip ? ip : "-", src[st.addr_source < 4 ? st.addr_source : 0]);
    if (st.gateway) { char gw[20]; fmt_ip(st.gateway, gw, sizeof(gw)); ksnprintf(lines[6], 96, "Gateway       %s", gw); }
    else ksnprintf(lines[6], 96, "Gateway       -");
    int wa = services_get("webadmin");
    const char *ws = services_status("webadmin");
    ksnprintf(lines[7], 96, "Web admin     %s", no_programs ? "cannot start: its program is on the disk" :
              wa == 1 ? (ws[0] == 'o' && ws[1] == 'n' && ws[2] == ':' ? ws + 4 : ws) : "off (the Terminal: services webadmin on)");
    if (wa != 1 || no_programs) colors[7] = WARN;
    ksnprintf(lines[8], 96, "Setup         %s", users_damaged() ? "the account list is damaged" : ready ? "done" : "not done yet: the first visitor sets it up");
    if (!ready) colors[8] = WARN;
    if (st.vol_on_disk)
        ksnprintf(lines[9], 96, "Storage       C: %lu MiB free of %lu MiB (%s disk)", (unsigned long)(st.vol_free >> 20), (unsigned long)(st.vol_total >> 20),
                  sysdisk_bus());
    else {
        ksnprintf(lines[9], 96, "Storage       NO DISK: C: is in memory and lost at power off");
        colors[9] = WARN;
    }
    char up[40]; uptime_str(st.ticks / 100, up, sizeof(up));
    ksnprintf(lines[10], 96, "Uptime        %s", up);
    uint64_t used = st.mem_total > st.mem_free ? st.mem_total - st.mem_free : 0;
    if (st.cores >= 2)                  // v5.6 Phase 5: the cores, their mean use
        ksnprintf(lines[11], 96, "CPU %3d%%  %u cores  Memory %lu MiB used of %lu MiB", g_cpu, (unsigned)st.cores,
                  (unsigned long)(used >> 20), (unsigned long)(st.mem_total >> 20));
    else
        ksnprintf(lines[11], 96, "CPU %3d%%      Memory %lu MiB used of %lu MiB", g_cpu, (unsigned long)(used >> 20), (unsigned long)(st.mem_total >> 20));
    if (st.vol_on_disk) {
        ksnprintf(lines[12], 96, "The desktop is off on this screen. An Administrator can turn it on");
        ksnprintf(lines[13], 96, "in the web admin: Control Panel > Hardware & Power.");
        colors[12] = colors[13] = INK_2;
    } else {
        ksnprintf(lines[12], 96, "Attach the virtual disk as IDE or SATA (not SCSI or VirtIO Block),");
        ksnprintf(lines[13], 96, "then restart. Until then nothing is kept.");
        colors[12] = colors[13] = WARN;
    }
}

static void draw_gfx(int force) {
    char l[NLINES][96]; uint32_t col[NLINES];
    compose(l, col);
    int y = g_y0 + 30;
    line(0, y, l[0], col[0], 2, force);         y += 30;
    line(1, y, l[1], INK_2, 1, force);          y += 30;
    line(2, y, l[2], col[2], 3, force);         y += 40;
    line(3, y, l[3], col[3], 3, force);
    y = g_y0 + 256;
    for (int i = 4; i <= 11; i++) { line(i, y, l[i], col[i], 1, force); y += 20; }
    y += 10;
    line(12, y, l[12], col[12], 1, force); y += 16;
    line(13, y, l[13], col[13], 1, force);
}

static void draw_text(void) {
    char l[NLINES][96]; uint32_t col[NLINES];
    compose(l, col);
    tcon_clear();
    tcon_puts("  " SMOLOS_NAME " Server " SMOLOS_VERSION_TAG "\n\n");
    for (int i = 0; i < 14; i++) { if (!l[i][0]) continue; tcon_puts("  "); tcon_puts(l[i]); tcon_puts("\n"); if (i == 1 || i == 3 || i == 11) tcon_puts("\n"); }
}

void srv_console_task(void *arg) {
    (void)arg;
    if (!vfs_uses_disk())
        kprintf("[console] no disk: C: is in memory and lost at power off (the screen says so)\n");
    int text = boot_text_only();
    if (!text) draw_frame();
    int n = 0;                            // seconds
    for (int q = 0; !g_stop; q++) {
        if (q % 4 == 0) {
            g_drawing = 1;
            if (!g_stop) { if (text) { if (n % 5 == 0) draw_text(); } else draw_gfx(n == 0); }
            g_drawing = 0;
            n++;
        }
        // v5.5: without the desktop nobody else reaps ended programs (their
        // sockets stay open until then; see proc_reap)
        proc_reap();
        task_sleep_ms(250);
    }
}

// `desktop on`: the window manager takes the screen now. 0 = started.
int srv_console_desktop_now(void) {
    if (g_wm_started || boot_text_only()) return -1;
    g_stop = 1;
    while (g_drawing) sched_yield();
    g_wm_started = 1;
    static char no_user[4];
    if (!task_spawn_kernel("wm", wm_main_task, (void *)no_user)) { g_wm_started = 0; return -1; }
    kprintf("[console] the desktop was turned on\n");
    return 0;
}
void srv_console_mark_wm(void) { g_wm_started = 1; }
// v5.6: the window manager runs (programs may open windows)
int srv_desktop_running(void) { return g_wm_started; }
