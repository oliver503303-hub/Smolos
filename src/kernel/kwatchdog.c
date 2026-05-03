// SmolOS — Kernel watchdog.
//
// v1.2 stability addition: a long-running SmolOS used to have nothing
// watching the kernel itself. The Pi-hole edition has a `piwd`
// heartbeat for the pihole task, but if the scheduler itself jams the
// box just goes dark.
//
// kwatchdog_task is a kernel task that samples the PIT IRQ counter
// once per second. As long as IRQs are arriving, the kernel is at
// least responsive enough that we know the box hasn't fully wedged —
// we just emit a heartbeat log line. If IRQs stop arriving for
// `WD_REBOOT_AFTER_S` seconds, we reboot rather than waiting forever
// for someone to power-cycle.
//
// The watchdog itself runs inside the scheduler. If the scheduler is
// completely stuck the watchdog doesn't advance either — but that
// case is unrecoverable without an LAPIC NMI watchdog (which we
// don't have on a single-CPU 8259 box). What this DOES catch is a
// single rogue task that has its IRQs disabled in a loop, then
// re-enables them and the watchdog gets to run again — at which point
// it sees pit_irq_count() didn't advance and reboots.

#include "kernel.h"

#define WD_PERIOD_MS     1000
#define WD_LOG_EVERY_S   30
#define WD_REBOOT_AFTER_S 20

void kwatchdog_task(void *arg) {
    (void)arg;
    uint64_t last_irq = pit_irq_count();
    uint64_t stale_secs = 0;
    uint64_t alive_secs = 0;

    for (;;) {
        task_sleep_ms(WD_PERIOD_MS);

        uint64_t now_irq = pit_irq_count();
        if (now_irq == last_irq) {
            stale_secs++;
            if (stale_secs == 5) {
                kprintf("[kwd] WARN: PIT IRQs stalled %us\n",
                        (unsigned)stale_secs);
            }
            if (stale_secs >= WD_REBOOT_AFTER_S) {
                kprintf("[kwd] PIT IRQs stalled %us — rebooting\n",
                        (unsigned)stale_secs);
                power_reboot();
            }
        } else {
            stale_secs = 0;
            last_irq   = now_irq;
            alive_secs++;
            if ((alive_secs % WD_LOG_EVERY_S) == 0) {
                // Periodic "kernel is alive" line on serial. Useful
                // when the framebuffer is wedged or the VM is
                // headless and you need to know if the box is up.
                kprintf("[kwd] kernel alive: uptime=%lus heap=%luK/%luK\n",
                        (unsigned long)alive_secs,
                        (unsigned long)(kheap_used_bytes() >> 10),
                        (unsigned long)(kheap_total_bytes() >> 10));
            }
        }
    }
}
