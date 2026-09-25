// SmolOS — Interrupt Descriptor Table.
//
// We install 256 entries pointing at asm stubs (isr_stubs.asm). Each stub
// pushes a fake error code if needed plus the vector number, jumps to a
// common stub which saves all GP regs and calls isr_dispatch().

#include "kernel.h"

extern void idt_load(uint64_t idtr_addr);

// Stubs are emitted by NASM as isr0 .. isr255.
extern void *isr_stub_table[];

typedef struct __attribute__((packed)) {
    uint16_t off_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t off_mid;
    uint32_t off_high;
    uint32_t reserved;
} idt_entry_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} idt_ptr_t;

static idt_entry_t g_idt[256];
static idt_ptr_t   g_idt_ptr;

static void set_gate(int vec, uint64_t handler, uint16_t sel,
                     uint8_t type, uint8_t dpl, uint8_t ist) {
    idt_entry_t *e = &g_idt[vec];
    e->off_low   = (uint16_t)(handler & 0xFFFF);
    e->selector  = sel;
    e->ist       = ist & 0x7;
    e->type_attr = (uint8_t)(0x80 | ((dpl & 3) << 5) | (type & 0x0F));
    e->off_mid   = (uint16_t)((handler >> 16) & 0xFFFF);
    e->off_high  = (uint32_t)((handler >> 32) & 0xFFFFFFFF);
    e->reserved  = 0;
}

void idt_init(void) {
    for (int i = 0; i < 256; i++) {
        // type 0xE = 64-bit interrupt gate, DPL 0
        set_gate(i, (uint64_t)isr_stub_table[i], 0x08, 0xE, 0, 0);
    }
    // #DF (vector 8) runs on IST1 so a kernel stack overflow can still
    // raise an exception on a known-good stack instead of triple-faulting.
    set_gate(8, (uint64_t)isr_stub_table[8], 0x08, 0xE, 0, 1);
    // syscall vector (0x80) needs DPL=3 so user mode can int it
    // Trap gate (0xF), not interrupt gate: a syscall may block on the
    // keyboard (SYS_READ -> hlt) or spin on the PIT-timed ATA path, both
    // of which need IRQs delivered. With an interrupt gate IF was cleared
    // on entry and SYS_READ halted the machine for good.
    set_gate(0x80, (uint64_t)isr_stub_table[0x80], 0x08, 0xF, 3, 0);

    g_idt_ptr.limit = sizeof(g_idt) - 1;
    g_idt_ptr.base  = (uint64_t)&g_idt;
    idt_load((uint64_t)&g_idt_ptr);
    kprintf("[idt] 256 vectors installed (#DF on IST1)\n");
}

// v5.6: another core uses the same table
void idt_load_cpu(void) {
    idt_load((uint64_t)&g_idt_ptr);
}
