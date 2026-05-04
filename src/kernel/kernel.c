// SmolOS kernel — splash, login, Ubuntu desktop, then drop into shell.
//
// Build modes:
//   default        - desktop edition: splash, login, WM, ~30 apps.
//   -DPIHOLE_BUILD - Pi-hole Edition: headless DNS sinkhole. No login,
//                    no WM; the framebuffer shows a status panel and
//                    pihole_main_task owns the boot.

#include "kernel.h"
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
// Boot splash: SmolOS logo + progress bar
// ----------------------------------------------------------------------
#ifndef PIHOLE_BUILD
static const char *logo[] = {
    "  SSSSS  M     M  OOOOO  L      OOOOO  SSSSS ",
    " S       MM   MM  O   O  L      O   O  S     ",
    "  SSSS   M M M M  O   O  L      O   O   SSSS ",
    "      S  M  M  M  O   O  L      O   O       S",
    " SSSSS   M     M  OOOOO  LLLLL  OOOOO  SSSSS ",
};

static void draw_splash(void) {
    int W = (int)gfx_w(), H = (int)gfx_h();
    // Aubergine background — kept very minimal so the splash works
    // identically on real HW, KVM, and slow TCG without display.
    gfx_clear(COL_AUBERGINE);

    // Brand caption near the top.
    const char *brand = SMOLOS_NAME " " SMOLOS_EDITION_DESKTOP;
    int brand_w = strlen_(brand) * 8 * 2;
    gfx_text_t((W - brand_w) / 2, H / 2 - 40, brand, COL_WHITE, 2);

    // Version + tagline below.
    const char *tag = SMOLOS_VERSION_TAG "  -  starting up...";
    int tag_w = strlen_(tag) * 8;
    gfx_text_t((W - tag_w) / 2, H / 2, tag, COL_COOL_GREY, 1);

    // Brief animated orange bar so the screen shows life. Kept short
    // so do_login is reachable quickly on every backend.
    int pbw = 400, pbh = 8;
    int px = (W - pbw) / 2;
    int py = H / 2 + 30;
    for (int step = 0; step <= 8; step++) {
        gfx_fill(px, py, pbw * step / 8, pbh, COL_UBUNTU_ORANGE);
        delay(50000);
    }
}

// ----------------------------------------------------------------------
// Login screen
// ----------------------------------------------------------------------
static void draw_login_chrome(int W, int H, const char *user, const char *pwmask) {
    // Aubergine background — Ubuntu greeter look.
    gfx_clear(COL_AUBERGINE);
    // Top brand strip
    gfx_fill(0, 0, W, 32, COL_AUBERGINE_DARK);
    gfx_text(20, 12, SMOLOS_NAME " " SMOLOS_EDITION_DESKTOP " " SMOLOS_VERSION_TAG,
             COL_WHITE, COL_AUBERGINE_DARK, 1);
    gfx_fill(W - 100, 0, 100, 32, COL_UBUNTU_ORANGE);
    gfx_text(W - 90, 12, SMOLOS_VERSION_TAG, COL_WHITE, COL_UBUNTU_ORANGE, 2);

    // login dialog box
    int bw = 520, bh = 280;
    int bx = (W - bw) / 2;
    int by = (H - bh) / 2;

    gfx_fill(bx, by, bw, bh, COL_AUBERGINE_MID);
    gfx_rect(bx, by, bw, bh, COL_UBUNTU_ORANGE);

    // title bar
    int tbh = 32;
    gfx_fill(bx, by, bw, tbh, COL_AUBERGINE_DARK);
    gfx_text(bx + 14, by + 12, "Sign in to SmolOS", COL_WHITE, COL_AUBERGINE_DARK, 1);

    // labels
    gfx_text(bx + 30, by + 70,  "Username:", COL_WHITE, COL_AUBERGINE_MID, 2);
    gfx_text(bx + 30, by + 130, "Password:", COL_WHITE, COL_AUBERGINE_MID, 2);

    // username field
    int fx = bx + 220, fy = by + 66;
    int fw = 260,      fh = 28;
    gfx_fill(fx, fy, fw, fh, COL_WHITE);
    gfx_rect(fx, fy, fw, fh, COL_UBUNTU_ORANGE);
    gfx_text(fx + 6, fy + 6, user, COL_BLACK, COL_WHITE, 2);

    // password field
    int px = bx + 220, py = by + 126;
    gfx_fill(px, py, fw, fh, COL_WHITE);
    gfx_rect(px, py, fw, fh, COL_UBUNTU_ORANGE);
    gfx_text(px + 6, py + 6, pwmask, COL_BLACK, COL_WHITE, 2);

    // OK button — orange Ubuntu accent
    int ow = 120, oh = 36;
    int ox = bx + bw - ow - 30;
    int oy = by + bh - oh - 24;
    gfx_fill(ox, oy, ow, oh, COL_UBUNTU_ORANGE);
    gfx_rect(ox, oy, ow, oh, COL_UBUNTU_ORANGE_LT);
    gfx_text(ox + 36, oy + 12, "Sign In", COL_WHITE, COL_UBUNTU_ORANGE, 1);

    // hint — make the demo nature of the build explicit so nobody
    // mistakes this for an authentication boundary.
    gfx_text(bx + 30, by + bh - 32, "(demo build - any password accepted)",
             COL_COOL_GREY, COL_AUBERGINE_MID, 1);
}

// Returns when login is "successful"; fills `user_out` with the typed username.
static void do_login(char *user_out, int user_max) {
    int W = (int)gfx_w(), H = (int)gfx_h();

    // pre-filled username "ubuntu" (per v1.0 build config)
    char user[64] = "ubuntu";
    int  ulen = 6;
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
    if (boot_text_only()) {
        // No splash, no login. The text-mode build is a developer /
        // recovery shell; auto-login as 'user' and skip straight in.
        const char *u = "user";
        int un = 0; while (u[un]) { g_user[un] = u[un]; un++; }
        g_user[un] = 0;
    } else {
        // Login is still polled — IRQs are off here.
        draw_splash();
        do_login(g_user, sizeof(g_user));
        kprintf("[boot] login ok, user='%s'\n", g_user);
    }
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

    syscall_init();
    fs_init();
    mouse_init();

    // Network bring-up: detect virtio-net, init driver + protocols.
    if (net_init() == 0) {
        net_proto_init();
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
