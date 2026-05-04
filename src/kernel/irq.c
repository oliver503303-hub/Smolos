// SmolOS — Hardware IRQ dispatch (vectors 32..47 -> IRQ 0..15).

#include "kernel.h"

extern void pit_tick(void);
extern void kbd_irq_handler(void);
extern void sched_tick(void);
extern void net_irq_handler(void);

void irq_dispatch(isr_frame_t *f) {
    uint8_t irq = (uint8_t)(f->vector - 32);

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
