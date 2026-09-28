// SmolOS — Programmable Interval Timer (channel 0) at requested Hz.
//
// PIT-driven heartbeat for the kernel watchdog: pit_tick bumps a
// monotonic counter that a separate `kwd` kernel task samples every
// few seconds. If the scheduler is alive but stuck on a single task,
// the heartbeat keeps advancing (PIT IRQ fires regardless) but the
// watchdog also makes progress, so the watchdog will catch a
// non-advancing /scheduler/ — see task_sleep_ms(). What this catches
// is the inverse: scheduler advancing but the kernel as a whole
// hung in some IRQ-disabled busy loop.

#include "kernel.h"
#include "io.h"

#define PIT_CMD     0x43
#define PIT_DATA0   0x40
#define PIT_FREQ    1193182

static volatile uint64_t g_ticks = 0;
static volatile uint64_t g_irq_count = 0;       // raw IRQ-arrival counter

void pit_init(uint32_t hz) {
    // The 8253 divisor is 16-bit. Clamp the requested rate to the range
    // it can actually express (~18.2 Hz .. PIT_FREQ Hz) and reject 0 so
    // we don't hit a divide-by-zero on an obviously bad caller.
    if (hz == 0)        hz = 100;
    if (hz > PIT_FREQ)  hz = PIT_FREQ;
    uint32_t divisor = PIT_FREQ / hz;
    if (divisor > 0xFFFF) divisor = 0;      // 8253 encodes 65536 as 0
    if (divisor < 1)      divisor = 1;
    outb(PIT_CMD, 0x36);                    // ch0, lo/hi, mode 3, binary
    outb(PIT_DATA0, (uint8_t)(divisor & 0xFF));
    outb(PIT_DATA0, (uint8_t)((divisor >> 8) & 0xFF));
    kprintf("[pit] %u Hz (divisor %u)\n", hz, divisor);
}

void pit_tick(void) { g_ticks++; g_irq_count++; }
uint64_t pit_ticks(void) { return g_ticks; }
uint64_t pit_irq_count(void) { return g_irq_count; }
