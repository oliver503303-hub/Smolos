// SmolOS kernel — splash, login, Win98 desktop, then drop into shell.

#include "kernel.h"
#include "io.h"

static void delay(uint64_t loops) {
    for (volatile uint64_t i = 0; i < loops; i++) __asm__ __volatile__("pause");
}

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }

// ----------------------------------------------------------------------
// Boot splash: SmolOS logo + progress bar
// ----------------------------------------------------------------------
static const char *logo[] = {
    "  SSSSS  M     M  OOOOO  L      OOOOO  SSSSS ",
    " S       MM   MM  O   O  L      O   O  S     ",
    "  SSSS   M M M M  O   O  L      O   O   SSSS ",
    "      S  M  M  M  O   O  L      O   O       S",
    " SSSSS   M     M  OOOOO  LLLLL  OOOOO  SSSSS ",
};

static void draw_splash(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    gfx_clear(COL_TEAL);

    // logo area centered, scale 2 -> each char = 16px wide, 16px tall
    int scale = 2;
    int char_w = 8 * scale;
    int char_h = 8 * scale;
    int rows = sizeof(logo) / sizeof(logo[0]);
    int max_cols = strlen_(logo[0]);
    int logo_w = char_w * max_cols;
    int logo_h = char_h * rows;
    int lx = (W - logo_w) / 2;
    int ly = H / 2 - logo_h - 40;

    for (int i = 0; i < rows; i++)
        gfx_text_t(lx, ly + i * char_h, logo[i], COL_WHITE, scale);

    // tagline
    const char *tag = "Starting up...";
    int tag_w = strlen_(tag) * 8 * 2;
    gfx_text_t((W - tag_w) / 2, ly + logo_h + 20, tag, COL_WHITE, 2);

    // progress bar frame
    int pbw = 400, pbh = 24;
    int px = (W - pbw) / 2;
    int py = ly + logo_h + 80;
    gfx_fill(px, py, pbw, pbh, COL_LIGHT_GRAY);
    gfx_bevel(px, py, pbw, pbh, true);

    // animate bar fill from 0 to 100%
    for (int p = 0; p <= pbw - 4; p += 8) {
        gfx_fill(px + 2, py + 2, p, pbh - 4, COL_ELECTRIC);
        delay(2000000);
    }
    delay(20000000);
}

// ----------------------------------------------------------------------
// Login screen
// ----------------------------------------------------------------------
static void draw_login_chrome(int W, int H, const char *user, const char *pwmask) {
    gfx_clear(COL_TEAL);

    // login dialog box
    int bw = 480, bh = 240;
    int bx = (W - bw) / 2;
    int by = (H - bh) / 2;

    gfx_fill(bx, by, bw, bh, COL_LIGHT_GRAY);
    gfx_bevel(bx, by, bw, bh, false);

    // title bar
    int tbh = 24;
    gfx_fill(bx + 3, by + 3, bw - 6, tbh, COL_BLUE);
    gfx_text(bx + 10, by + 11, "Welcome to SmolOS", COL_WHITE, COL_BLUE, 1);

    // labels
    gfx_text(bx + 30, by + 60,  "Username:", COL_BLACK, COL_LIGHT_GRAY, 2);
    gfx_text(bx + 30, by + 110, "Password:", COL_BLACK, COL_LIGHT_GRAY, 2);

    // username field
    int fx = bx + 200, fy = by + 56;
    int fw = 240,      fh = 28;
    gfx_fill(fx, fy, fw, fh, COL_WHITE);
    gfx_bevel(fx, fy, fw, fh, true);
    gfx_text(fx + 6, fy + 6, user, COL_BLACK, COL_WHITE, 2);

    // password field
    int px = bx + 200, py = by + 106;
    gfx_fill(px, py, fw, fh, COL_WHITE);
    gfx_bevel(px, py, fw, fh, true);
    gfx_text(px + 6, py + 6, pwmask, COL_BLACK, COL_WHITE, 2);

    // OK button
    int ow = 100, oh = 30;
    int ox = bx + bw - ow - 30;
    int oy = by + bh - oh - 20;
    gfx_fill(ox, oy, ow, oh, COL_LIGHT_GRAY);
    gfx_bevel(ox, oy, ow, oh, false);
    gfx_text(ox + 36, oy + 8, "OK", COL_BLACK, COL_LIGHT_GRAY, 2);

    // hint
    gfx_text(bx + 30, by + bh - 28, "Press ENTER to log in",
             COL_DARK_GRAY, COL_LIGHT_GRAY, 1);
}

// Returns when login is "successful"; fills `user_out` with the typed username.
static void do_login(char *user_out, int user_max) {
    int W = (int)gfx_w(), H = (int)gfx_h();

    // pre-filled username "user" (per build config)
    char user[64] = "user";
    int  ulen = 4;
    char pw[64]   = {0};
    int  plen = 0;
    char pwmask[64] = {0};

    int field = 0; // 0 = username, 1 = password

    draw_login_chrome(W, H, user, pwmask);

    for (;;) {
        char c = kbd_getc();
        if (c == KEY_ENTER) {
            if (field == 0) { field = 1; continue; }
            // any password accepted -> done
            break;
        }
        if (c == '\t') {
            field ^= 1;
            continue;
        }
        if (c == KEY_BACKSPACE) {
            if (field == 0 && ulen > 0)      { user[--ulen] = 0; }
            else if (field == 1 && plen > 0) { pw[--plen] = 0; pwmask[plen] = 0; }
        } else if (c >= 0x20 && c <= 0x7E) {
            if (field == 0 && ulen < (int)sizeof(user) - 1) {
                user[ulen++] = c; user[ulen] = 0;
            } else if (field == 1 && plen < (int)sizeof(pw) - 1) {
                pw[plen] = c; pwmask[plen] = '*';
                plen++; pw[plen] = 0; pwmask[plen] = 0;
            }
        }
        draw_login_chrome(W, H, user, pwmask);
    }

    int n = ulen < user_max - 1 ? ulen : user_max - 1;
    for (int i = 0; i < n; i++) user_out[i] = user[i];
    user_out[n] = 0;
}

// ----------------------------------------------------------------------
// Desktop: Win98-style teal background, taskbar, Start, icons
// ----------------------------------------------------------------------
// Geometry of the clock pill on the taskbar — cached so the clock_task
// can repaint just that region without redrawing the whole desktop.
static int g_clock_x, g_clock_y, g_clock_w, g_clock_h;
static int g_clock_ready = 0;

void taskbar_set_clock(const char *s) {
    if (!g_clock_ready) return;
    gfx_fill(g_clock_x, g_clock_y, g_clock_w, g_clock_h, COL_LIGHT_GRAY);
    gfx_bevel(g_clock_x, g_clock_y, g_clock_w, g_clock_h, true);
    gfx_text(g_clock_x + 10, g_clock_y + 8, s, COL_BLACK, COL_LIGHT_GRAY, 1);
}

static void draw_taskbar(int W, int H, const char *user) {
    int tbh = 36;
    int ty = H - tbh;

    // taskbar background
    gfx_fill(0, ty, W, tbh, COL_LIGHT_GRAY);
    gfx_hline(0, ty, W, COL_WHITE);

    // start button
    int sw = 90, sh = 28;
    int sx = 4, sy = ty + 4;
    gfx_fill(sx, sy, sw, sh, COL_LIGHT_GRAY);
    gfx_bevel(sx, sy, sw, sh, false);
    // Start "flag" square (4 colors)
    int fsz = 14, fx = sx + 6, fy = sy + 7;
    gfx_fill(fx,         fy,         fsz/2, fsz/2, COL_RED);
    gfx_fill(fx + fsz/2, fy,         fsz/2, fsz/2, COL_GREEN);
    gfx_fill(fx,         fy + fsz/2, fsz/2, fsz/2, COL_ELECTRIC);
    gfx_fill(fx + fsz/2, fy + fsz/2, fsz/2, fsz/2, COL_YELLOW);
    gfx_text(sx + 28, sy + 8, "Start", COL_BLACK, COL_LIGHT_GRAY, 2);

    // clock at right
    g_clock_w = 90; g_clock_h = 28;
    g_clock_x = W - g_clock_w - 4; g_clock_y = ty + 4;
    g_clock_ready = 1;
    taskbar_set_clock("--:--:--");

    // username pill before clock
    int uw = 160, uh = 28;
    int ux = g_clock_x - uw - 8, uy = ty + 4;
    gfx_fill(ux, uy, uw, uh, COL_LIGHT_GRAY);
    gfx_bevel(ux, uy, uw, uh, true);
    gfx_text(ux + 8, uy + 8, "User: ", COL_BLACK, COL_LIGHT_GRAY, 1);
    gfx_text(ux + 56, uy + 8, user, COL_BLUE, COL_LIGHT_GRAY, 1);
}

static void draw_icon(int x, int y, color_t face, const char *label) {
    // icon box
    gfx_fill(x, y, 48, 48, face);
    gfx_bevel(x, y, 48, 48, false);
    // small inner dot to suggest detail
    gfx_fill(x + 12, y + 12, 24, 24, COL_WHITE);
    gfx_bevel(x + 12, y + 12, 24, 24, true);
    // label
    gfx_text_t(x - 4, y + 56, label, COL_WHITE, 1);
}

static void draw_desktop(const char *user) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    gfx_clear(COL_TEAL);

    draw_icon(24,  24,  COL_ELECTRIC,   "MyComputer");
    draw_icon(24,  120, COL_YELLOW,     "Documents");
    draw_icon(24,  216, COL_RED,        "RecycleBin");
    draw_icon(24,  312, COL_GREEN,      "Network");

    // Compact welcome banner above the shell console.
    int bw = 980, bh = 64;
    int bx = 16, by = 340;
    gfx_fill(bx, by, bw, bh, COL_LIGHT_GRAY);
    gfx_bevel(bx, by, bw, bh, false);
    gfx_fill(bx + 3, by + 3, bw - 6, 22, COL_BLUE);
    gfx_text(bx + 10, by + 10, "Welcome - SmolOS", COL_WHITE, COL_BLUE, 1);
    char hello[80];
    ksnprintf(hello, sizeof(hello),
              "Hello, %s — you're running a 64-bit preemptive kernel.",
              user);
    gfx_text(bx + 14, by + 36, hello, COL_BLACK, COL_LIGHT_GRAY, 1);
    gfx_text(bx + 14, by + 50, "Type 'help' in the terminal below.",
             COL_DARK_GRAY, COL_LIGHT_GRAY, 1);

    draw_taskbar(W, H, user);
}

// ----------------------------------------------------------------------
// Entry
// ----------------------------------------------------------------------
static char g_user[64] = {0};

const char *current_user(void) { return g_user; }

void kmain(boot_info_t *bi) {
    serial_init();
    kprintf("\n=== SmolOS booting ===\n");
    kprintf("[boot] fb=%p %ux%u %ubpp\n",
            (void *)bi->fb_addr, bi->width, bi->height, bi->bpp);

    gfx_init(bi);
    pmm_init();
    kheap_init();

    // Bring up the interrupt machinery (still masked) and install a real
    // GDT with a TSS. We do this before login so that bad keystrokes
    // can't take us down with a triple fault.
    gdt_init();
    idt_init();
    pic_remap();

    // Login is still polled — IRQs are off here.
    draw_splash();
    do_login(g_user, sizeof(g_user));
    kprintf("[boot] login ok, user='%s'\n", g_user);

    // Switch to IRQ-driven keyboard now that IDT is up, plus PIT @ 100 Hz.
    kbd_irq_install();
    pit_init(100);
    pic_unmask(0);                  // PIT
    sti();

    syscall_init();
    fs_init();
    mouse_init();

    draw_desktop(g_user);

    // Stand up the scheduler and spawn the shell task. sched_start never
    // returns — control flows from here on through task_t contexts.
    sched_init();
    extern void clock_task(void *);
    extern void idle_task(void *);
    task_spawn_kernel("idle",  idle_task,  0);
    task_spawn_kernel("clock", clock_task, (void *)g_user);
    task_spawn_kernel("shell", shell_main, (void *)g_user);
    sched_start();
}

// ----------------------------------------------------------------------
// Built-in kernel tasks (the shell lives in shell.c).
// ----------------------------------------------------------------------
void idle_task(void *arg) {
    (void)arg;
    for (;;) {
        sched_yield();
        hlt();
    }
}

// Updates the clock pill on the taskbar. Runs forever in its own task.
extern void taskbar_set_clock(const char *s);
void clock_task(void *arg) {
    (void)arg;
    for (;;) {
        // ticks since boot @ 100 Hz -> seconds total
        uint64_t t = pit_ticks() / 100;
        uint32_t s = (uint32_t)(t % 60);
        uint32_t m = (uint32_t)((t / 60) % 60);
        uint32_t h = (uint32_t)((t / 3600) % 24);
        char buf[16];
        ksnprintf(buf, sizeof(buf), "%02u:%02u:%02u", h, m, s);
        taskbar_set_clock(buf);
        task_sleep_ms(1000);
    }
}
