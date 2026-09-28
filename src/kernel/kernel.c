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
#include "users.h"
#include "netcfg.h"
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
#ifdef SERVER_BUILD
    const char *ed = SMOLOS_EDITION_SERVER;
#else
    const char *ed = SMOLOS_EDITION_DESKTOP;
#endif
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

// v5.4: the Welcome (logon) screen runs inside the window manager
// (logon.c), so Log Off can return to it; only first-boot Setup still
// runs here, before the scheduler.
#endif /* !PIHOLE_BUILD */

// The desktop / taskbar / icons are now owned by the WM (wm.c +
// desktop.c). What remains here is just the boot splash and the
// pre-WM login dialog.

// ----------------------------------------------------------------------
// Entry
// ----------------------------------------------------------------------
static char g_user[64] = {0};     // v5.4: the account first-boot Setup made (logged on without asking)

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
#elif defined(SERVER_BUILD)
    kprintf("\n=== %s %s %s booting (build %s) ===\n",
            SMOLOS_NAME, SMOLOS_EDITION_SERVER,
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
#ifdef SERVER_BUILD
    // v5.6 Phase 6: the TSC's rate is measured against the PIT from here
    // on (srv_smp.c): the disk's timings and those of the programs
    // started at boot need it
    extern void smp_tsc_mark(void);
    smp_tsc_mark();
#endif
    ata_init();
#ifdef SERVER_BUILD
    // v5.7: SATA disks and CD drives (srv_ahci.c), then which disk the
    // machine started from (srv_bdev.c): IDE or SATA, it is "the disk"
    extern void ahci_init(void);
    extern void bdev_pick_system(const boot_info_t *bi);
    ahci_init();
    bdev_pick_system(bi);
    extern void bcache_init(void);
    bcache_init();                      // v5.6 Phase 6: the disk cache (srv_bcache.c), before C: is mounted
#endif
    atapi_init();
    // v4.0: the app pack (user programs) comes from the boot medium —
    // the disk on a normal boot, the CD through ATAPI on an installer
    // boot. Setup installs it; the desktop runs programs from it.
    pak_load(bi);

    // v3.3: booted from the installer CD? Run Setup. It either reboots
    // into the installed system or returns to keep booting from the CD.
    if (setup_should_run(bi)) setup_run(bi);
#ifdef SERVER_BUILD
    // v5.6 Phase 6: programs' code shared from the pack (pak.c; a CD boot keeps the pack for Setup)
    extern int pak_share(int keep_first_copy);
    pak_share(bi && bi->boot_sector_size == 2048);
#endif

    syscall_init();
#ifndef PIHOLE_BUILD
    // v5.5: finish growing C: if a power cut interrupted it (vfs_grow.c)
    extern void vfs_grow_recover(void);
    vfs_grow_recover();
#endif
    fs_init();
#ifdef SERVER_BUILD
    ata_apply_config();                 // v5.6 Phase 6: C:\system\disk.cfg (mult=off, io32=off)
    extern void mem_apply_config(void);
    mem_apply_config();                 // v5.6 Phase 6: C:\system\memory.cfg (cache=)
#endif

#ifndef PIHOLE_BUILD
    // v5.4: the accounts (C:\system\users.cfg; upgraded from setup.cfg on
    // a disk from v5.3 or older). The text-mode fallback asks for an
    // Administrator's password itself (tshell.c); the desktop's Welcome
    // screen is part of the window manager (logon.c).
    users_init();
    // v5.5: C: made again over a disk that was made bigger: on a new
    // server by itself, otherwise when an Administrator asked (vfs_grow.c)
    extern void vfs_grow_at_boot(int new_server);
#ifdef SERVER_BUILD
    vfs_grow_at_boot(users_demo());            // (no account was ever made: a new server)
#else
    vfs_grow_at_boot(0);
#endif
#ifdef SERVER_BUILD
    // v5.5: the Server edition is set up from a web browser (webadmind's
    // setup wizard), not on its own screen
    if (setup_first_boot()) kprintf("[boot] first start: set this server up in a web browser\n");
#else
    if (!boot_text_only() && setup_first_boot()) {
        // First start after Setup: computer name, user name, password.
        setup_oobe(g_user, sizeof(g_user));
        kprintf("[boot] first-boot setup done, user='%s'\n", g_user);
    }
#endif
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

#if !defined(PIHOLE_BUILD) && !defined(SERVER_BUILD)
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
    if (!task_spawn_idle(0, idle_task))
        panic("boot: cannot spawn idle task");

#ifdef SERVER_BUILD
    // v5.6: the other cores (up to 8; C:\system\cpu.cfg), each with its
    // own idle task; they sleep until there is work for them. With one
    // core nothing changes (srv_smp.c)
    extern void smp_init(void);
    smp_init();
#endif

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
    netcfg_init();                // v5.5: DHCP or a fixed address, the fallback address, mDNS (C:\\system\\network.cfg)
    services_init();              // v5.0: network services (off by default) from C:\\system\\services.cfg
    extern void acpi_init(void);
    acpi_init();                  // v5.5: the hypervisor's Shutdown (ACPI power button) shuts down cleanly
    extern void qga_init(void);
    qga_init();                   // v5.5: the QEMU guest agent (Proxmox shows the address, shuts down through it)
#ifdef SERVER_BUILD
    // v5.5: the screen shows the web admin's address; the desktop only
    // when an Administrator turned it on
    extern void srv_console_task(void *);
    extern void srv_console_mark_wm(void);
    extern void srv_serial_init(void);
    srv_serial_init();            // v5.5: the serial console (Proxmox's serial terminal): Administrators sign in
    if (setup_desktop_on() && !boot_text_only()) {
        srv_console_mark_wm();
        if (!task_spawn_kernel("wm", wm_main_task, (void *)g_user))
            panic("boot: cannot spawn wm task");
    } else if (!task_spawn_kernel("console", srv_console_task, 0))
        kprintf("[boot] warning: console task spawn failed\n");
    extern void swap_start(void);
    swap_start();                 // v5.6 Phase 6: the encrypted swap file and its pager (srv_swap.c)
    extern void bcache_start_flusher(void);
    bcache_start_flusher();       // v5.7: the writes held in the disk cache go to the disk (srv_bcache.c; a task: after sched_init)
    extern void vm_boot(void);
    vm_boot();                    // VM Station: the machines in C:\system\vms (srv_vm.c)
#else
    if (!task_spawn_kernel("wm", wm_main_task, (void *)g_user))
        panic("boot: cannot spawn wm task");
#endif
    // v5.6 Phase 4: on the network's own core when it has one (srv_smp.c)
    task_t *nt = net_present() ? task_spawn_kernel_on("net", net_task, 0, net_core()) : 0;
    if (net_present() && !nt) kprintf("[boot] warning: net task spawn failed, continuing offline\n");
    net_set_task(nt);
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
#ifdef SERVER_BUILD
        extern void vm_net_poll(void);
        vm_net_poll();            // VM Station: the virtual machines' frames out (srv_vm.c)
#endif
        net_proto_tick();
        // v5.6 Phase 4: on its own core it naps until the card's interrupt
        // (or a packet to itself) wakes it, 20 ms at most
        if (net_core()) net_wait(20);
        else task_sleep_ms(20);
    }
}

// v5.6: every core has one (task.c). It looks for work with interrupts
// off and then sleeps: sti takes effect only after the next instruction,
// so a wake-up that arrives in between ends the hlt at once instead of
// being lost until the next tick.
void idle_task(void *arg) {
    (void)arg;
    for (;;) {
        cli();
        sched_yield();
        __asm__ __volatile__("sti; hlt" ::: "memory");
    }
}
