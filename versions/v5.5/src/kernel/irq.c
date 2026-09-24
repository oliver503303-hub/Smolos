// SmolOS — Hardware IRQ dispatch (vectors 32..47 -> IRQ 0..15).

#include "kernel.h"
#include "io.h"

extern void pit_tick(void);
extern void kbd_irq_handler(void);
extern void sched_tick(void);
extern void net_irq_handler(void);

// Read the PIC in-service register (OCW3 = 0x0B) for the master/slave.
static inline uint8_t pic_isr(int slave) {
    uint16_t cmd = slave ? 0xA0 : 0x20;
    outb(cmd, 0x0B);
    return inb(cmd);
}

void irq_dispatch(isr_frame_t *f) {
    uint8_t irq = (uint8_t)(f->vector - 32);

    // Spurious IRQ 7 / 15: the PIC raised the lowest-priority line
    // without latching it. The in-service bit is clear in that case and
    // we must NOT send the EOI that a real IRQ7/15 would get (a spurious
    // IRQ15 still needs the master's EOI for the cascade line).
    if (irq == 7 && !(pic_isr(0) & 0x80)) return;
    if (irq == 15 && !(pic_isr(1) & 0x80)) { outb(0x20, 0x20); return; }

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
        case 9:                 // virtio-net (some QEMU configs)
        case 10:                // virtio-net (some QEMU configs)
        case 11:                // virtio-net (default for QEMU q35/i440fx)
            net_irq_handler();
            break;
        default:
            break;
    }
    pic_send_eoi(irq);
}
