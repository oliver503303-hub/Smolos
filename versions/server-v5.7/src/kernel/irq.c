// SmolOS — Hardware IRQ dispatch (vectors 32..47 -> IRQ 0..15).

#include "kernel.h"
#include "io.h"

extern void pit_tick(void);
extern void kbd_irq_handler(void);
extern void sched_tick(void);
extern void net_irq_handler(void);
extern int  net_irq(void);

// Read the PIC in-service register (OCW3 = 0x0B) for the master/slave.
static inline uint8_t pic_isr(int slave) {
    uint16_t cmd = slave ? 0xA0 : 0x20;
    outb(cmd, 0x0B);
    return inb(cmd);
}

#ifdef SERVER_BUILD
// v5.6 Phase 4: interrupts taken, per core and line (each core counts its
// own row; `cpu` shows them)
extern volatile int g_ioapic_on;
static volatile uint64_t g_irqs[SMP_MAX][16];
uint64_t irq_count(int core, int irq) { return core >= 0 && core < SMP_MAX && irq >= 0 && irq < 16 ? g_irqs[core][irq] : 0; }
#endif

void irq_dispatch(isr_frame_t *f) {
    uint8_t irq = (uint8_t)(f->vector - 32);

    // Spurious IRQ 7 / 15: the PIC raised the lowest-priority line
    // without latching it. The in-service bit is clear in that case and
    // we must NOT send the EOI that a real IRQ7/15 would get (a spurious
    // IRQ15 still needs the master's EOI for the cascade line).
    // (v5.6: only while the 8259 delivers)
#ifdef SERVER_BUILD
    if (!g_ioapic_on) {
#endif
    if (irq == 7 && !(pic_isr(0) & 0x80)) return;
    if (irq == 15 && !(pic_isr(1) & 0x80)) { outb(0x20, 0x20); return; }
#ifdef SERVER_BUILD
    }
    int me = cpu_id();
    if (me < SMP_MAX && irq < 16) g_irqs[me][irq]++;
#endif

    rand_add_irq(irq);          // v5.1: interrupt timing feeds the entropy pool
#ifndef PIHOLE_BUILD
    // v5.5: the ACPI power button (SCI, usually IRQ 9, may share its line)
    extern int acpi_sci_irq(void);
    extern void acpi_sci(void);
    if (irq == acpi_sci_irq()) acpi_sci();
    // v5.5: the guest agent's virtio-serial (polled; clear its line)
    extern int qga_irq(void);
    extern void qga_isr(void);
    if (irq == qga_irq()) qga_isr();
#endif
    // v5.6: the network card on its own line only (it ran on every
    // interrupt of 9, 10 and 11, whoever raised it)
    if (irq == net_irq()) net_irq_handler();

    switch (irq) {
        case 0:                 // PIT
            pit_tick();
            pic_send_eoi(irq);
            sched_tick();       // may not return (context switch)
            return;
        case 1:                 // PS/2 keyboard
            kbd_irq_handler();
            break;
        case 12:                // PS/2 mouse
            mouse_irq_handler();
            break;
        default:
            break;
    }
    pic_send_eoi(irq);
#ifdef SERVER_BUILD
    // v5.6 Phase 4: on another core (the network card's line on the
    // network's core) run what the interrupt woke now, not at the next tick
    if (me != 0) sched_preempt();
#endif
}
