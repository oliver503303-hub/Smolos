// SmolOS — 8259 PIC remap to vectors 32..47.

#include "kernel.h"
#include "io.h"

#define PIC1         0x20
#define PIC2         0xA0
#define PIC1_CMD     PIC1
#define PIC1_DATA    (PIC1 + 1)
#define PIC2_CMD     PIC2
#define PIC2_DATA    (PIC2 + 1)
#define PIC_EOI      0x20

void pic_remap(void) {
    uint8_t a1 = inb(PIC1_DATA);
    uint8_t a2 = inb(PIC2_DATA);

    outb(PIC1_CMD, 0x11); io_wait();
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DATA, 32);  io_wait();    // master vector base
    outb(PIC2_DATA, 40);  io_wait();    // slave vector base
    outb(PIC1_DATA, 4);   io_wait();    // slave at IRQ2
    outb(PIC2_DATA, 2);   io_wait();    // cascade identity
    outb(PIC1_DATA, 0x01); io_wait();   // 8086 mode
    outb(PIC2_DATA, 0x01); io_wait();

    // Restore masks (we'll unmask the IRQs we want explicitly).
    outb(PIC1_DATA, a1);
    outb(PIC2_DATA, a2);

    // mask everything by default
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);

    kprintf("[pic] remapped IRQ0..15 -> vec 32..47\n");
}

#ifdef SERVER_BUILD
// v5.6 Phase 4: once the I/O APIC delivers the devices' interrupts
// (srv_ioapic.c), their lines open and close there and the end of an
// interrupt goes to this core's local APIC
extern volatile int g_ioapic_on;
void ioapic_unmask(uint8_t irq);
void ioapic_mask(uint8_t irq);
void lapic_eoi(void);
#endif

void pic_send_eoi(uint8_t irq) {
#ifdef SERVER_BUILD
    if (g_ioapic_on) { lapic_eoi(); return; }
#endif
    if (irq >= 8) outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
}

void pic_mask(uint8_t irq) {
#ifdef SERVER_BUILD
    if (g_ioapic_on) { ioapic_mask(irq); return; }
#endif
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    if (irq >= 8) irq -= 8;
    outb(port, inb(port) | (uint8_t)(1u << irq));
}

void pic_unmask(uint8_t irq) {
#ifdef SERVER_BUILD
    if (g_ioapic_on) { ioapic_unmask(irq); return; }
#endif
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    if (irq >= 8) irq -= 8;
    outb(port, inb(port) & (uint8_t)~(1u << irq));
}
