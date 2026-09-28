// SmolOS — a clean shutdown or restart (v5.5).
//
// Used by the web admin (Sign out > Shut down / Restart), the Terminal's
// `shutdown` and `restart`, and the ACPI power button (the hypervisor's
// "Shutdown"): the network services and every program are stopped
// first, the file system is left idle (no write half done), then the
// power goes off. Runs on its own kernel task, so a program that asks for
// it gets its answer out before it is stopped itself.
#include "kernel.h"
#include "io.h"
#include "vfs.h"
#include "services.h"
#include "users.h"

static volatile int g_going;
static int g_reboot;

static void shutdown_task(void *arg) {
    (void)arg;
    task_sleep_ms(300);                          // let the caller's answer reach the network
    // a backup's freeze (qga.c) must not keep the services from stopping
    if (vfs_thaw()) kprintf("[power] C: was frozen for a backup: thawed\n");
    kprintf("[power] %s: stopping the services and programs\n", g_reboot ? "restart" : "shut down");
    services_stop_all();
    for (int round = 0; round < 60; round++) {  // up to 6 s
        proc_info_t pi;
        int left = 0;
        for (int j = 0; proc_info_at(j, &pi); j++) {
            if (pi.zombie) continue;
            left++;
            proc_kill(pi.pid);
        }
        if (!left) break;
        task_sleep_ms(100);
    }
#ifdef SERVER_BUILD
    extern void vm_stop_all(void);
    vm_stop_all();                               // VM Station: the virtual machines, before the disk goes idle
#endif
    vfs_quiesce();
    kprintf("[power] the disk is idle: %s\n", g_reboot ? "restarting" : "power off");
    if (g_reboot) power_reboot();
    power_off();
}

// No permission check: the ACPI power button, and the callers below.
int system_shutdown_now(int reboot) {
    uint64_t fl = irq_save_cli();
    if (g_going) { irq_restore(fl); return 0; }
    g_going = 1;
    irq_restore(fl);
    g_reboot = reboot;
    if (!task_spawn_kernel("shutdown", shutdown_task, 0)) {
        kprintf("[power] cannot start the shutdown task: switching off at once\n");
        if (reboot) power_reboot();
        power_off();
    }
    return 0;
}

// Administrators (as SYS_POWER_OFF). Returns at once; 0 or USERS_EDENIED.
int system_shutdown(int reboot) {
    if (!users_caller_is_admin()) return USERS_EDENIED;
    return system_shutdown_now(reboot);
}

int system_shutting_down(void) { return g_going; }
