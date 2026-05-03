// SmolOS — Global Descriptor Table + Task State Segment.
//
// We replace the bare-bones GDT that stage2 set up so we have:
//   0x00 null
//   0x08 kernel code (ring 0, 64-bit)
//   0x10 kernel data (ring 0)
//   0x18 user code   (ring 3, 64-bit)
//   0x20 user data   (ring 3)
//   0x28 TSS (16 bytes, low+high halves)

#include "kernel.h"

extern void gdt_flush(uint64_t gdtr_addr, uint16_t code_sel, uint16_t data_sel);
extern void tss_flush(uint16_t tss_sel);

#define GDT_ENTRIES 7

typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  flags;        // limit_high(4) | flags(4)
    uint8_t  base_high;
} gdt_desc_t;

typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  flags;
    uint8_t  base_high;
    uint32_t base_upper;
    uint32_t reserved;
} tss_desc_t;

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp0;          // ring 0 stack
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} tss_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} gdt_ptr_t;

static gdt_desc_t  g_gdt[GDT_ENTRIES];
static tss_t       g_tss;
static gdt_ptr_t   g_gdt_ptr;
static uint8_t     g_kernel_stack[16 * 1024] __attribute__((aligned(16)));
// Dedicated stack for the double-fault handler. If a kernel stack
// overflow walks off a task stack into nothing, the CPU can still take
// #DF on this known-good stack via TSS IST1 instead of triple-faulting.
static uint8_t     g_df_stack[4 * 1024]    __attribute__((aligned(16)));

uint64_t tss_ist1_top(void) {
    return (uint64_t)&g_df_stack[sizeof(g_df_stack)];
}

static void set_entry(int i, uint8_t access, uint8_t flags) {
    g_gdt[i].limit_low = 0xFFFF;
    g_gdt[i].base_low  = 0;
    g_gdt[i].base_mid  = 0;
    g_gdt[i].access    = access;
    g_gdt[i].flags     = (0x0F) | (flags & 0xF0);
    g_gdt[i].base_high = 0;
}

void tss_set_kernel_stack(uint64_t rsp0) {
    g_tss.rsp0 = rsp0;
}

void gdt_init(void) {
    // null
    g_gdt[0].limit_low = 0; g_gdt[0].base_low = 0; g_gdt[0].base_mid = 0;
    g_gdt[0].access = 0; g_gdt[0].flags = 0; g_gdt[0].base_high = 0;

    // kernel code:  P=1 DPL=0 S=1 type=exec/read    flags: L=1 (long mode)
    set_entry(1, 0x9A, 0xA0);
    // kernel data:  P=1 DPL=0 S=1 type=read/write
    set_entry(2, 0x92, 0xA0);
    // user code:    P=1 DPL=3 S=1 type=exec/read    L=1
    set_entry(3, 0xFA, 0xA0);
    // user data:    P=1 DPL=3 S=1 type=read/write
    set_entry(4, 0xF2, 0xA0);

    // TSS (entries 5+6 — TSS descriptor is 16 bytes in long mode)
    for (size_t i = 0; i < sizeof(g_tss); i++) ((uint8_t *)&g_tss)[i] = 0;
    g_tss.iomap_base = sizeof(g_tss);
    g_tss.rsp0 = (uint64_t)&g_kernel_stack[sizeof(g_kernel_stack)];
    // IST1 hosts the double-fault handler — see idt_init.
    g_tss.ist[0] = (uint64_t)&g_df_stack[sizeof(g_df_stack)];

    tss_desc_t *td = (tss_desc_t *)&g_gdt[5];
    uint64_t base = (uint64_t)&g_tss;
    uint32_t limit = sizeof(g_tss) - 1;
    td->limit_low  = (uint16_t)(limit & 0xFFFF);
    td->base_low   = (uint16_t)(base & 0xFFFF);
    td->base_mid   = (uint8_t)((base >> 16) & 0xFF);
    td->access     = 0x89;                      // P=1 DPL=0 type=available 64-bit TSS
    td->flags      = (uint8_t)((limit >> 16) & 0x0F);
    td->base_high  = (uint8_t)((base >> 24) & 0xFF);
    td->base_upper = (uint32_t)(base >> 32);
    td->reserved   = 0;

    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base  = (uint64_t)&g_gdt;

    gdt_flush((uint64_t)&g_gdt_ptr, 0x08, 0x10);
    tss_flush(0x28);

    kprintf("[gdt] loaded; rsp0=%p\n", (void *)g_tss.rsp0);
}
