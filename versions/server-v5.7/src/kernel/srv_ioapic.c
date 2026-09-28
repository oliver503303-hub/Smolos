// SmolOS Server v5.6 Phase 4: the I/O APIC.
//
// With 2 or more cores the devices' interrupts stop going through the
// 8259 PIC (which reaches core 0 only) and go through the I/O APIC, which
// can send each line to any core: the network card's line to the
// network's own core (core 1), everything else (the PIT, the keyboard,
// the mouse, the ACPI power button, the guest agent) to core 0 as
// before. A line the network card shares goes to its core whole (the
// power button's and the guest agent's handlers only set flags and may
// run on any core).
//
// The switch happens once, at the end of smp_init (srv_smp.c), with
// interrupts off: every I/O APIC line masked; the lines the 8259 had open
// programmed (vector 32 + ISA line, polarity and trigger from the MADT's
// overrides, the destination core) and opened; the 8259 fully masked;
// core 0's LINT0 (the 8259's wire) masked. Then the PIT's tick must still
// arrive within 100 ms; if it does not, everything goes back to the 8259
// and the log says so. From then on pic_unmask/pic_mask (pic.c) open and
// close I/O APIC lines, and an interrupt's EOI goes to the local APIC.
//
// Not used with one core, without an I/O APIC in the MADT, or with
// "ioapic=off" in C:\system\cpu.cfg: then the 8259 stays, as v5.5.
#include "kernel.h"
#include "io.h"
#include "spinlock.h"

#define IOREGSEL   0x00
#define IOWIN      0x10
#define IO_VER     0x01
#define IO_RED(n)  (0x10 + 2 * (n))

#define RED_MASK   (1u << 16)
#define RED_LEVEL  (1u << 15)
#define RED_LOW    (1u << 13)

static volatile uint32_t *g_io;             // the I/O APIC's two registers (below 4 GiB: identity mapped)
static uint32_t g_gsi_base;                 // the GSI of its pin 0
static int      g_pins;                     // redirection entries
static spinlock_t g_iolock = SPINLOCK_INIT("ioapic");   // (a leaf: nothing is called under it)
volatile int    g_ioapic_on;                // the switch was made: pic.c goes through here
static uint8_t  g_dest[16];                 // ISA line -> the local APIC id it goes to
static uint8_t  g_dest_core[16];            // ... and that core's number
static struct { uint8_t used, src; uint32_t gsi; uint16_t flags; } g_ovr[16];   // the MADT's overrides (bus 0)

// srv_smp.c's MADT walk
void ioapic_note(uint32_t pa, uint32_t gsi_base) {
    if (g_io || !pa) return;
    g_io = (volatile uint32_t *)(uintptr_t)pa;
    g_gsi_base = gsi_base;
}
void ioapic_note_override(uint8_t bus, uint8_t src, uint32_t gsi, uint16_t flags) {
    if (bus != 0 || src >= 16) return;
    for (int i = 0; i < 16; i++)
        if (!g_ovr[i].used) { g_ovr[i].used = 1; g_ovr[i].src = src; g_ovr[i].gsi = gsi; g_ovr[i].flags = flags; return; }
}

// ISA line -> GSI, active low, level triggered (the MADT's override, else
// the ISA default: the same number, active high, edge)
static void isa_route(int irq, uint32_t *gsi, int *low, int *level) {
    *gsi = (uint32_t)irq; *low = 0; *level = 0;
    for (int i = 0; i < 16; i++) {
        if (!g_ovr[i].used || g_ovr[i].src != irq) continue;
        *gsi = g_ovr[i].gsi;
        int pol = g_ovr[i].flags & 3, trig = (g_ovr[i].flags >> 2) & 3;
        *low = pol == 3;                    // 01 high, 11 low, 00 the bus's default (ISA: high)
        *level = trig == 3;                 // 01 edge, 11 level, 00 the bus's default (ISA: edge)
        return;
    }
}

static uint32_t io_rd(uint32_t r) { g_io[IOREGSEL / 4] = r; return g_io[IOWIN / 4]; }
static void io_wr(uint32_t r, uint32_t v) { g_io[IOREGSEL / 4] = r; g_io[IOWIN / 4] = v; }

// the pin of ISA line irq, -1 if this I/O APIC has none for it
static int isa_pin(int irq) {
    uint32_t gsi; int low, level;
    isa_route(irq, &gsi, &low, &level);
    if (gsi < g_gsi_base || gsi - g_gsi_base >= (uint32_t)g_pins) return -1;
    return (int)(gsi - g_gsi_base);
}

// program ISA line irq's pin (masked or open)
static void route(int irq, int open) {
    if (irq == 2) return;                   // the 8259's cascade: never
    int pin = isa_pin(irq);
    if (pin < 0) return;
    uint32_t gsi; int low, level;
    isa_route(irq, &gsi, &low, &level);
    uint32_t lo = (uint32_t)(32 + irq) | (low ? RED_LOW : 0) | (level ? RED_LEVEL : 0) | (open ? 0 : RED_MASK);
    uint64_t fl = spin_lock_irqsave(&g_iolock);
    io_wr(IO_RED(pin), RED_MASK);           // masked while it changes
    io_wr(IO_RED(pin) + 1, (uint32_t)g_dest[irq] << 24);
    io_wr(IO_RED(pin), lo);
    spin_unlock_irqrestore(&g_iolock, fl);
}

// pic.c, once the switch is made
void ioapic_unmask(uint8_t irq) { if (irq < 16) route(irq, 1); }
void ioapic_mask(uint8_t irq)   { if (irq < 16) route(irq, 0); }
int  ioapic_line_core(uint8_t irq) { return g_ioapic_on && irq < 16 ? g_dest_core[irq] : 0; }

extern void smp_lint0(int extint);          // srv_smp.c: core 0's wire from the 8259 (ExtINT) or masked
extern void kbd_irq_handler(void);

// The switch (srv_smp.c, end of smp_init, on core 0). net_irq: the network
// card's ISA line (-1: none); net_apic/net_core: its core; apic0: core
// 0's local APIC id. 1 when the I/O APIC delivers from now on.
int ioapic_switch(int net_irq, int net_core, uint8_t net_apic, uint8_t apic0) {
    if (!g_io) { kprintf("[ioapic] none in the MADT: the 8259 PIC stays\n"); return 0; }
    if ((uintptr_t)g_io >= (4ull << 30)) { kprintf("[ioapic] above 4 GiB: the 8259 PIC stays\n"); return 0; }
    uint32_t ver = io_rd(IO_VER);
    if (ver == 0xFFFFFFFFu) { kprintf("[ioapic] does not answer: the 8259 PIC stays\n"); return 0; }
    g_pins = (int)((ver >> 16) & 0xFF) + 1;
    // where each line goes: the network card's line to its core, the rest
    // to core 0 (a line the card shares goes with it)
    int net_pin = net_irq >= 0 && net_irq < 16 ? isa_pin(net_irq) : -1;
    for (int irq = 0; irq < 16; irq++) {
        int to_net = net_core > 0 && net_irq >= 0 && (irq == net_irq || (net_pin >= 0 && isa_pin(irq) == net_pin));
        g_dest[irq] = to_net ? net_apic : apic0;
        g_dest_core[irq] = to_net ? (uint8_t)net_core : 0;
    }
    uint64_t fl = irq_save_cli();
    uint8_t m1 = inb(0x21), m2 = inb(0xA1);
    uint16_t open = (uint16_t)~(m1 | (m2 << 8));
    for (int p = 0; p < g_pins; p++) { io_wr(IO_RED(p) + 1, 0); io_wr(IO_RED(p), RED_MASK | (uint32_t)(32 + (p & 15))); }
    outb(0x21, 0xFF);                       // the 8259 says nothing more
    outb(0xA1, 0xFF);
    smp_lint0(0);
    g_ioapic_on = 1;
    for (int irq = 0; irq < 16; irq++) if (open & (1u << irq)) route(irq, 1);
    irq_restore(fl);
    // the PIT's tick must go on (100 ms of waiting at most)
    uint64_t t0 = pit_ticks();
    for (long i = 0; pit_ticks() == t0 && i < 200000000L; i++) __asm__ __volatile__("pause");
    if (pit_ticks() == t0) {
        fl = irq_save_cli();
        for (int p = 0; p < g_pins; p++) io_wr(IO_RED(p), RED_MASK);
        g_ioapic_on = 0;
        smp_lint0(1);
        outb(0x21, m1);
        outb(0xA1, m2);
        irq_restore(fl);
        kprintf("[ioapic] the timer's interrupt did not arrive through it: back to the 8259 PIC\n");
        return 0;
    }
    // a key or mouse byte that came during the switch would hold the
    // keyboard controller's line forever: take it now
    for (int i = 0; i < 16 && (inb(0x64) & 1); i++) {
        if (inb(0x64) & 0x20) mouse_irq_handler(); else kbd_irq_handler();
    }
    for (int irq = 0; irq < 16; irq++) {
        if (!(open & (1u << irq)) || irq == 2) continue;
        uint32_t gsi; int low, level;
        isa_route(irq, &gsi, &low, &level);
        kprintf("[ioapic] IRQ %d -> pin %d (%s, %s) to core %d%s\n", irq, isa_pin(irq),
                level ? "level" : "edge", low ? "active low" : "active high", g_dest_core[irq],
                irq == net_irq ? ": the network card" : "");
    }
    kprintf("[ioapic] %d pins; the devices' interrupts go through it now (the 8259 PIC is off)\n", g_pins);
    return 1;
}
