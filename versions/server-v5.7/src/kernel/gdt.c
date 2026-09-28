// SmolOS — Global Descriptor Table + Task State Segment.
//
// We replace the bare-bones GDT that stage2 set up so we have:
//   0x00 null
//   0x08 kernel code (ring 0, 64-bit)
//   0x10 kernel data (ring 0)
//   0x18 user code   (ring 3, 64-bit)
//   0x20 user data   (ring 3)
//   0x28 TSS (16 bytes, low+high halves)
//
// v5.6: one TSS per core (Server Edition, srv_smp.c): core n's is at
// 0x28 + 16 * n, and cpu_id() (kernel.h) reads the number back from the
// task register. Each has the core's ring-0 stack and its own
// double-fault stack.

#include "kernel.h"

extern void gdt_flush(uint64_t gdtr_addr, uint16_t code_sel, uint16_t data_sel);
extern void tss_flush(uint16_t tss_sel);

#define GDT_ENTRIES (5 + 2 * SMP_MAX)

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
static tss_t       g_tss[SMP_MAX];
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
    g_tss[cpu_id()].rsp0 = rsp0;
}

// core n's TSS descriptor (entries 5 + 2n and 6 + 2n)
static void tss_desc(int n) {
    tss_desc_t *td = (tss_desc_t *)&g_gdt[5 + 2 * n];
    uint64_t base = (uint64_t)&g_tss[n];
    uint32_t limit = sizeof(tss_t) - 1;
    td->limit_low  = (uint16_t)(limit & 0xFFFF);
    td->base_low   = (uint16_t)(base & 0xFFFF);
    td->base_mid   = (uint8_t)((base >> 16) & 0xFF);
    td->access     = 0x89;                      // P=1 DPL=0 type=available 64-bit TSS
    td->flags      = (uint8_t)((limit >> 16) & 0x0F);
    td->base_high  = (uint8_t)((base >> 24) & 0xFF);
    td->base_upper = (uint32_t)(base >> 32);
    td->reserved   = 0;
}

// v5.6: another core's TSS: its kernel stack and double-fault stack
void gdt_add_cpu(int n, uint64_t stack_top, uint64_t df_top) {
    if (n <= 0 || n >= SMP_MAX) return;
    memset(&g_tss[n], 0, sizeof(tss_t));
    g_tss[n].iomap_base = sizeof(tss_t);
    g_tss[n].rsp0 = stack_top;
    g_tss[n].ist[0] = df_top;
    tss_desc(n);
}

// v5.6: on core n: the kernel's GDT and that core's TSS
void gdt_load_cpu(int n) {
    gdt_flush((uint64_t)&g_gdt_ptr, 0x08, 0x10);
    tss_flush((uint16_t)(0x28 + 16 * n));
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

    // TSS (entries 5+6 — TSS descriptor is 16 bytes in long mode); v5.6:
    // the other cores' follow (gdt_add_cpu), not present until then
    for (size_t i = 0; i < sizeof(g_tss[0]); i++) ((uint8_t *)&g_tss[0])[i] = 0;
    g_tss[0].iomap_base = sizeof(tss_t);
    g_tss[0].rsp0 = (uint64_t)&g_kernel_stack[sizeof(g_kernel_stack)];
    // IST1 hosts the double-fault handler — see idt_init.
    g_tss[0].ist[0] = (uint64_t)&g_df_stack[sizeof(g_df_stack)];
    tss_desc(0);

    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base  = (uint64_t)&g_gdt;

    gdt_flush((uint64_t)&g_gdt_ptr, 0x08, 0x10);
    tss_flush(0x28);

    kprintf("[gdt] loaded; rsp0=%p\n", (void *)g_tss[0].rsp0);
}
