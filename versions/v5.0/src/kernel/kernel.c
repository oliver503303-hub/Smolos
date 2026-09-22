// SmolOS kernel — splash, login, Ubuntu desktop, then drop into shell.
//
// Build modes:
//   default        - desktop edition: splash, login, WM, ~30 apps.
//   -DPIHOLE_BUILD - Pi-hole Edition: headless DNS sinkhole. No login,
//                    no WM; the framebuffer shows a status panel and
//                    pihole_main_task owns the boot.

#include "kernel.h"
#ifndef PIHOLE_BUILD
#include "tcp.h"
#include "socket.h"
#include "services.h"
#endif
#include "io.h"
#include "net.h"
#include "smolos/version.h"
#ifdef PIHOLE_BUILD
#include "pihole.h"
#include "pihole2.h"
#endif

#ifndef PIHOLE_BUILD
static void delay(uint64_t loops) {
    for (volatile uint64_t i = 0; i < loops; i++) __asm__ __volatile__("pause");
}
#endif

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }

// ----------------------------------------------------------------------
// Boot splash: black screen, product name, sliding blue progress blocks
// (the classic early-2000s boot look, drawn with our own primitives).
// ----------------------------------------------------------------------
#ifndef PIHOLE_BUILD
static void draw_splash(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    gfx_clear(COL_BLACK);

    // Product name: big white "SmolOS" with a small blue orb logo.
    const char *name = SMOLOS_NAME;
    int nw = strlen_(name) * 8 * 4;
    int nx = (W - nw - 60) / 2 + 60;
    int ny = H / 2 - 70;
    gfx_fill_round(nx - 60, ny - 2, 40, 40, 8, 0x1E5CD8);
    gfx_gradient_v_round(nx - 58, ny, 36, 36, 8, 3, 0x6FB8FF, 0x1A4FC0);
    gfx_text_t(nx - 48, ny + 12, "S", COL_WHITE, 2);
    gfx_text_t(nx + 2, ny + 2, name, 0x303030, 4);
    gfx_text_bold(nx, ny, name, COL_WHITE, 4);
    const char *ed = SMOLOS_EDITION_DESKTOP;
    gfx_text_t(nx + nw - strlen_(ed) * 8 * 2, ny + 36, ed, 0xF0A030, 2);

    // Progress trough with three sliding blue blocks.
    int pw = 160, ph = 14;
    int px = (W - pw) / 2, py = H / 2 + 40;
    gfx_rect(px, py, pw, ph, 0x8A8A8A);
    gfx_rect(px + 1, py + 1, pw - 2, ph - 2, 0x3A3A3A);
    for (int frame = 0; frame < 44; frame++) {
        gfx_fill(px + 2, py + 2, pw - 4, ph - 4, COL_BLACK);
        for (int b = 0; b < 3; b++) {
            int bx = px + 2 + (frame * 8 - b * 12);
            if (bx < px + 2 || bx + 10 > px + pw - 2) continue;
            gfx_gradient_v(bx, py + 3, 10, ph - 6, 0x6FB8FF, 0x1A4FC0);
        }
        delay(12000);
    }
    gfx_text_t((W - 29 * 8) / 2, H - 40, "SmolOS " SMOLOS_VERSION_TAG "  -  starting up", 0x808080, 1);
    delay(40000);
}

// ----------------------------------------------------------------------
// Login: "Welcome" screen — blue gradient, dark bands top and bottom
// with an orange rule, user tile on the right, password prompt.
// ----------------------------------------------------------------------
static const char *g_login_hint = "Demo build: any password is accepted. Enter";
static const char *g_login_err  = 0;

static void draw_login_chrome(int W, int H, const char *user, const char *pwmask, int field) {
    int band_top = 90, band_bot = 70;
    gfx_gradient_v(0, band_top, W, H - band_top - band_bot, COL_XP_WELCOME_A, COL_XP_WELCOME_B);
    gfx_fill(0, 0, W, band_top, COL_XP_WELCOME_BAND);
    gfx_fill(0, band_top, W, 2, COL_XP_WELCOME_LINE);
    gfx_fill(0, H - band_bot, W, band_bot, COL_XP_WELCOME_BAND);
    gfx_fill(0, H - band_bot, W, 2, COL_XP_WELCOME_LINE);
    // Small logo in the top band.
    gfx_fill_round(24, 27, 36, 36, 8, 0x1E5CD8);
    gfx_gradient_v_round(26, 29, 32, 32, 7, 3, 0x6FB8FF, 0x1A4FC0);
    gfx_text_t(37, 41, "S", COL_WHITE, 2);
    gfx_text_bold(72, 36, SMOLOS_NAME, COL_WHITE, 2);
    gfx_text_t(72 + 8 * 2 * 6 + 8, 40, SMOLOS_EDITION_DESKTOP " " SMOLOS_VERSION_TAG, 0xC8D8F8, 1);

    // Centre divider (soft vertical line).
    int mid = W / 2;
    gfx_gradient_v(mid - 1, band_top + 40, 2, H - band_top - band_bot - 80, 0x8FA8E8, 0x6F8CD8);

    // Left: "Welcome" + hint.
    gfx_text_t(mid - 300 + 2, H / 2 - 60 + 2, "Welcome", 0x1F3C8C, 4);
    gfx_text_bold(mid - 300, H / 2 - 60, "Welcome", COL_WHITE, 4);
    gfx_text_t(mid - 300, H / 2 - 10, "To begin, click your user name", 0xDCE6FA, 1);

    // Right: user tile.
    int tx = mid + 40, ty = H / 2 - 60;
    int selected = 1;
    if (selected) gfx_fill_round(tx - 10, ty - 10, 360, 100, 6, 0x4E74D8);
    gfx_fill_round(tx, ty, 56, 56, 4, COL_WHITE);
    gfx_fill(tx + 4, ty + 4, 48, 48, 0x9CC8F8);
    gfx_image_draw(tx + 4, ty + 4, &img_userpic);
    // username (editable when field == 0)
    color_t ubg = field == 0 ? COL_WHITE : 0x4E74D8;
    if (field == 0) gfx_fill(tx + 70, ty - 2, 240, 24, COL_WHITE);
    gfx_text(tx + 74, ty + 2, user, field == 0 ? COL_BLACK : COL_WHITE, ubg, 2);
    // password
    gfx_text_t(tx + 70, ty + 32, "Type your password", COL_WHITE, 1);
    gfx_fill(tx + 70, ty + 46, 190, 22, COL_WHITE);
    gfx_rect(tx + 70, ty + 46, 190, 22, field == 1 ? 0xF0A030 : 0x7F9DB9);
    gfx_text(tx + 76, ty + 53, pwmask, COL_BLACK, COL_WHITE, 1);
    // green "go" arrow button
    gfx_fill_round(tx + 268, ty + 46, 26, 22, 4, 0x2E7B1F);
    gfx_gradient_v_round(tx + 269, ty + 47, 24, 20, 4, 3, 0x6FCF55, 0x2E7B1F);
    for (int i = 0; i < 6; i++) gfx_fill(tx + 276 + i, ty + 52 + i, 1, 11 - 2 * i, COL_WHITE);

    // Bottom band: turn off hint + note.
    gfx_image_draw(24, H - band_bot + 27, &icon_poweroff_16);
    gfx_text_t(48, H - band_bot + 31, "Turn off computer", COL_WHITE, 1);
    gfx_text_t(W - 8 * (int)strlen(g_login_hint) - 24, H - band_bot + 31,
               g_login_hint, 0xC8D8F8, 1);
    if (g_login_err)
        gfx_text_t(mid + 40, H / 2 + 60, g_login_err, 0xFFD060, 1);
}

// Returns when login is "successful"; fills `user_out` with the typed username.
static void do_login(char *user_out, int user_max) {
    int W = (int)gfx_w(), H = (int)gfx_h();

    char user[64] = "user";
    int  ulen = 4;
    char pw[64]   = {0};
    int  plen = 0;
    char pwmask[64] = {0};
    // v3.3: an installed system has an account from Setup.
    const char *acct = setup_account_name();
    if (acct) {
        ulen = 0;
        while (acct[ulen] && ulen < 30) { user[ulen] = acct[ulen]; ulen++; }
        user[ulen] = 0;
        g_login_hint = "Type the password you chose in Setup, then Enter";
    }
    g_login_err = 0;

    int field = 1; // 0 = username, 1 = password (Tab toggles)

    draw_login_chrome(W, H, user, pwmask, field);

    for (;;) {
        char c = kbd_getc();
        if (c == KEY_ENTER) {
            if (field == 0) { field = 1; draw_login_chrome(W, H, user, pwmask, field); continue; }
            // Without a Setup account any password is accepted; with
            // one, the name and password must match setup.cfg.
            if (setup_check_password(user, pw)) break;
            g_login_err = "The user name or password is incorrect. Try again.";
            plen = 0; pw[0] = 0; pwmask[0] = 0;
            draw_login_chrome(W, H, user, pwmask, field);
            continue;
        }
        if (c == '\t') {
            field ^= 1;
            draw_login_chrome(W, H, user, pwmask, field);
            continue;
        }
        if (c == KEY_BACKSPACE) {
            if (field == 0 && ulen > 0)      { user[--ulen] = 0; }
            else if (field == 1 && plen > 0) { pw[--plen] = 0; pwmask[plen] = 0; }
        } else if (c >= 0x20 && c <= 0x7E) {
            if (field == 0 && ulen < 14) {
                user[ulen++] = c; user[ulen] = 0;
            } else if (field == 1 && plen < 22) {
                pw[plen] = c; pwmask[plen] = '*';
                plen++; pw[plen] = 0; pwmask[plen] = 0;
            }
        } else {
            continue;           // arrows etc: nothing to redraw
        }
        draw_login_chrome(W, H, user, pwmask, field);
    }
    if (ulen == 0) { user[0] = 'u'; user[1] = 's'; user[2] = 'e'; user[3] = 'r'; user[4] = 0; ulen = 4; }

    int n = ulen < user_max - 1 ? ulen : user_max - 1;
    for (int i = 0; i < n; i++) user_out[i] = user[i];
    user_out[n] = 0;
}
#endif /* !PIHOLE_BUILD */

// The desktop / taskbar / icons are now owned by the WM (wm.c +
// desktop.c). What remains here is just the boot splash and the
// pre-WM login dialog.

// ----------------------------------------------------------------------
// Entry
// ----------------------------------------------------------------------
static char g_user[64] = {0};

const char *current_user(void) { return g_user; }

#ifdef PIHOLE_BUILD
// Minimal "Pi-hole Edition booting" splash. The full status panel is
// owned by pihole_main_task and starts repainting once the scheduler
// is live; this is just the pre-scheduler placeholder.
static void draw_pihole_splash(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    gfx_clear(COL_AUBERGINE);
    gfx_fill(0, 0, W, 32, COL_AUBERGINE_DARK);
    gfx_text(20, 12,
             SMOLOS_NAME " " SMOLOS_EDITION_PIHOLE " " SMOLOS_VERSION_TAG,
             COL_WHITE, COL_AUBERGINE_DARK, 1);
    gfx_fill(W - 160, 0, 160, 32, COL_UBUNTU_ORANGE);
    gfx_text(W - 150, 12, "DNS sinkhole", COL_WHITE,
             COL_UBUNTU_ORANGE, 1);

    const char *msg = "headless DNS sinkhole — initialising...";
    int mw = strlen_(msg) * 8;
    gfx_text((W - mw) / 2, H / 2 - 10, msg, COL_COOL_GREY,
             COL_AUBERGINE, 1);
}
#endif

// Diagnostic helper: paint a single white-on-red character into the VGA
// text framebuffer at row 1, column `col`. Bypasses tcon and serial so
// it works even before they're initialised.
static inline void alive_mark(int col, char ch) {
    volatile unsigned short *cell =
        (volatile unsigned short *)(unsigned long)(0xB8000 + 160 + col * 2);
    *cell = (unsigned short)((unsigned char)ch) | (unsigned short)0x4F00;
}

void kmain(boot_info_t *bi) {
    alive_mark(4, 'C');         // kmain entry reached
    serial_init();
    alive_mark(6, 'D');         // serial_init returned
#ifdef PIHOLE_BUILD
    kprintf("\n=== %s %s %s booting (build %s) ===\n",
            SMOLOS_NAME, SMOLOS_EDITION_PIHOLE,
            SMOLOS_VERSION_TAG, SMOLOS_BUILD_DATE);
#else
    kprintf("\n=== %s %s %s booting (build %s) ===\n",
            SMOLOS_NAME, SMOLOS_EDITION_DESKTOP,
            SMOLOS_VERSION_TAG, SMOLOS_BUILD_DATE);
#endif
    kprintf("[boot] fb=%p %ux%u %ubpp flags=0x%x\n",
            (void *)bi->fb_addr, bi->width, bi->height, bi->bpp, bi->flags);
    alive_mark(8, 'E');         // first kprintfs survived

    gfx_init(bi);
    alive_mark(10, 'F');        // gfx_init returned
    if (boot_text_only()) {
        tcon_init(bi);
        tcon_puts(SMOLOS_NAME " " SMOLOS_VERSION_TAG
                  " - text-only fallback (VESA unavailable)\n");
        tcon_puts("ramfs (volatile, no GUI)\n\n");
    }
    pmm_init();
    // v1.3 P1: feed the BIOS E820 map. With a real map, PMM only frees
    // bits that the BIOS marked as type=1 usable, so PCI MMIO holes
    // and ACPI reclaim regions never get handed out.
    pmm_consume_e820((const mmap_entry_t *)(uintptr_t)bi->mmap_addr,
                     bi->mmap_count);
    // Fence off the linear framebuffer before anyone allocates from PMM.
    // On real hardware (and some QEMU VBE modes) the FB lands inside
    // [PMM_BASE..PMM_LIMIT) and would otherwise be handed out to apps.
    if (!boot_text_only())
        pmm_reserve_range(gfx_fb_phys(), gfx_fb_size());
    // v4.2: linear map of all RAM so frames above 1 GiB are usable.
    pmm_init_physmap();
    kheap_init();

    // Bring up the interrupt machinery (still masked) and install a real
    // GDT with a TSS. We do this before login so that bad keystrokes
    // can't take us down with a triple fault.
    gdt_init();
    idt_init();
    pic_remap();

#ifdef PIHOLE_BUILD
    if (!boot_text_only()) draw_pihole_splash();
    // No login on the Pi-hole edition — it's headless. The username
    // string is only used to label the legacy text shell, which we
    // don't spawn either; "pihole" is purely cosmetic for kprintf.
    int n = 6;
    const char *u = "pihole";
    for (int i = 0; i < n; i++) g_user[i] = u[i];
    g_user[n] = 0;
#else
    // v3.3: the login moved below fs_init so it can read the account
    // Setup created (setup.cfg). Only the splash stays here.
    if (!boot_text_only()) draw_splash();
#endif

    // Switch to IRQ-driven keyboard now that IDT is up, plus PIT @ 100 Hz.
    kbd_irq_install();
    pit_init(100);
    pic_unmask(0);                  // PIT
    sti();

    cpu_init();
    rtc_init();
    rand_init();
    pcspk_init();
    pci_init();
    ata_init();
    atapi_init();
    // v4.0: the app pack (user programs) comes from the boot medium —
    // the disk on a normal boot, the CD through ATAPI on an installer
    // boot. Setup installs it; the desktop runs programs from it.
    pak_load(bi);

    // v3.3: booted from the installer CD? Run Setup. It either reboots
    // into the installed system or returns to keep booting from the CD.
    if (setup_should_run(bi)) setup_run(bi);

    syscall_init();
    fs_init();

#ifndef PIHOLE_BUILD
    if (boot_text_only()) {
        // No login. The text-mode build is a developer / recovery
        // shell; auto-login as 'user' and skip straight in.
        const char *u = "user";
        int un = 0; while (u[un]) { g_user[un] = u[un]; un++; }
        g_user[un] = 0;
    } else if (setup_first_boot()) {
        // First start after Setup: computer name, user name, password.
        setup_oobe(g_user, sizeof(g_user));
        kprintf("[boot] first-boot setup done, user='%s'\n", g_user);
    } else {
        do_login(g_user, sizeof(g_user));
        kprintf("[boot] login ok, user='%s'\n", g_user);
    }
#endif
    mouse_init();

    // Network bring-up: detect virtio-net, init driver + protocols.
    if (net_init() == 0) {
        net_proto_init();
#ifndef PIHOLE_BUILD
        tcp_init();                   // v5.0
        sock_init();
#endif
    }

#ifdef PIHOLE_BUILD
    // Install the UDP/53 hook + reset stats before any tasks start so
    // that the very first inbound DNS query lands on the real handler.
    pihole_init();
    // v2.0: cache, resolver shim, web UI, DHCP server, audit log,
    // policy. Each subsystem degrades cleanly if its dependencies
    // aren't ready (e.g. SmolFS not mounted -> qdb is RAM-only).
    pihole_v2_init();
#endif

#ifndef PIHOLE_BUILD
    if (boot_text_only()) {
        // No scheduler in text-only mode — PIT IRQ is unmasked but the
        // tick handler is harmless without a sched_start. Run the text
        // shell directly on the boot stack and never return.
        extern void text_shell_run(void);
        text_shell_run();
        for (;;) hlt();
    }
#endif

    // Stand up the scheduler. The window manager owns the desktop and
    // dispatches input from now on; the legacy text shell is one app
    // among many (Terminal in the Programs menu).
    sched_init();
    extern void wm_main_task(void *);
    extern void idle_task(void *);
    extern void net_task(void *);
    extern void kwatchdog_task(void *);
    // Treat boot-time spawn failure as fatal: with an idle or WM task
    // missing the system has no way to make progress, and the previous
    // behaviour (silent NULL return) just produced confusing
    // downstream symptoms hours later.
    if (!task_spawn_kernel("idle", idle_task, 0))
        panic("boot: cannot spawn idle task");

    // Kernel watchdog: monitors PIT IRQ advancement. Best-effort — if
    // it can't spawn we're not in worse shape than v1.1, just unmonitored.
    if (!task_spawn_kernel("kwd", kwatchdog_task, 0))
        kprintf("[boot] warning: kernel watchdog spawn failed\n");

#ifdef PIHOLE_BUILD
    // Pi-hole edition: the network is the whole point of this edition,
    // but as of v1.4 a missing NIC is no longer fatal. The status panel
    // already renders "no NIC" via net_status_str(), and net_proto_tick
    // / net_poll early-return when net_present() is false, so the main
    // task and watchdog run cleanly in an offline degraded mode. The
    // operator gets a loud warning on serial + screen; whoever boots
    // pihole without virtio-net can then attach one and reboot.
    if (!net_present()) {
        kprintf("[boot] warning: no NIC detected — pihole running offline "
                "(install virtio-net-pci for DNS service)\n");
    } else if (!task_spawn_kernel("net", net_task, 0)) {
        kprintf("[boot] warning: net task spawn failed, continuing offline\n");
    }
    if (!task_spawn_kernel("pihole", pihole_main_task, 0))
        panic("pihole: cannot spawn main task");
    if (!task_spawn_kernel("piwd", pihole_watchdog_task, 0))
        kprintf("[boot] warning: pihole watchdog spawn failed\n");
    // v2.0 background tasks. None are fatal — pihole continues to
    // forward queries even if a v2 task fails to spawn.
    if (!task_spawn_kernel("p2res", pihole2_resolver_task, 0))
        kprintf("[boot] warning: pihole2 resolver task spawn failed\n");
    if (!task_spawn_kernel("p2dhcp", pihole2_dhcpd_task, 0))
        kprintf("[boot] warning: pihole2 dhcpd task spawn failed\n");
    if (!task_spawn_kernel("p2audit", pihole2_audit_task, 0))
        kprintf("[boot] warning: pihole2 audit task spawn failed\n");
    if (!task_spawn_kernel("p2web", pihole2_webui_task, 0))
        kprintf("[boot] warning: pihole2 webui task spawn failed\n");
#else
    services_init();              // v5.0: network services (off by default) from C:\\system\\services.cfg
    if (!task_spawn_kernel("wm", wm_main_task, (void *)g_user))
        panic("boot: cannot spawn wm task");
    if (net_present() && !task_spawn_kernel("net", net_task, 0))
        kprintf("[boot] warning: net task spawn failed, continuing offline\n");
#endif
    sched_start();
}

void net_task(void *arg) {
    (void)arg;
    // Drain RX, run protocol timers. 100 Hz tick is fine for our needs;
    // virtio-net IRQ also calls net_poll indirectly via the flag the
    // handler sets, but we poll unconditionally to stay correct even if
    // we miss an interrupt.
    for (;;) {
        net_poll();
        net_proto_tick();
        task_sleep_ms(20);
    }
}

void idle_task(void *arg) {
    (void)arg;
    for (;;) {
        sched_yield();
        hlt();
    }
}
