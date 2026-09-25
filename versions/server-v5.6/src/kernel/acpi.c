// SmolOS — the ACPI power button (v5.5).
//
// A hypervisor's "Shutdown" (Proxmox, `virsh shutdown`, QEMU's
// system_powerdown) presses the virtual machine's ACPI power button. We
// find the FADT (RSDP -> RSDT/XSDT -> "FACP"), switch the chipset into
// ACPI mode (SMI_CMD <- ACPI_ENABLE), enable the power button event
// (PWRBTN_EN in PM1_EN) and listen on the SCI interrupt. A press starts
// the clean shutdown of shutdown.c: services and programs stop, the disk
// is left idle, then the power goes off.
//
// Only the fixed power-button event is used: no AML interpreter, no
// sleep states. The interrupt handler only notes the press; a small
// task does the rest outside interrupt context.
#include "kernel.h"
#include "io.h"

typedef struct __attribute__((packed)) {
    char     sig[8];
    uint8_t  csum;
    char     oem[6];
    uint8_t  rev;
    uint32_t rsdt;
    uint32_t len;
    uint64_t xsdt;
    uint8_t  xcsum;
    uint8_t  res[3];
} rsdp_t;

typedef struct __attribute__((packed)) {
    char     sig[4];
    uint32_t len;
    uint8_t  rev, csum;
    char     oem[6], oem_table[8];
    uint32_t oem_rev, creator, creator_rev;
} sdt_t;

static uint16_t g_evt_a, g_evt_b, g_evt_len, g_cnt_a;
static uint8_t  g_sci = 0xFF;
static volatile int g_pressed;
static int g_ready;

extern int system_shutdown_now(int reboot);

static int sum_ok(const void *p, uint32_t n) {
    uint8_t s = 0;
    for (uint32_t i = 0; i < n; i++) s = (uint8_t)(s + ((const uint8_t *)p)[i]);
    return s == 0;
}

static const rsdp_t *scan(uint64_t from, uint64_t len) {
    for (uint64_t a = from; a + sizeof(rsdp_t) <= from + len; a += 16) {
        const rsdp_t *r = (const rsdp_t *)pmm_p2v(a);
        if (!memcmp(r->sig, "RSD PTR ", 8) && sum_ok(r, 20)) return r;
    }
    return 0;
}

// the end of what pmm_p2v() can reach: the identity map below 1 GiB, the
// physmap (whole GiBs) above
static uint64_t map_end(void) {
    uint64_t top = pmm_top() < PMM_LOW_LIMIT ? PMM_LOW_LIMIT : pmm_top();
    return (top + (1ull << 30) - 1) & ~((1ull << 30) - 1);
}
// a table the firmware describes, checked (inside the map, length, checksum), or 0
static const sdt_t *table_at(uint64_t pa) {
    if (!pa || pa + sizeof(sdt_t) > map_end()) return 0;
    const sdt_t *t = (const sdt_t *)pmm_p2v(pa);
    if (t->len < sizeof(sdt_t) || t->len > (1u << 20) || pa + t->len > map_end()) return 0;
    return sum_ok(t, t->len) ? t : 0;
}

static const sdt_t *find(const rsdp_t *r, const char *sig) {
    const sdt_t *root = 0;
    int wide = 0;
    if (r->rev >= 2 && r->xsdt && r->len >= 36 && r->len <= 64 && sum_ok(r, r->len)) { root = table_at(r->xsdt); wide = 1; }
    if (!root) { root = table_at(r->rsdt); wide = 0; }
    if (!root) return 0;
    uint32_t n = (root->len - (uint32_t)sizeof(sdt_t)) / (wide ? 8 : 4);
    const uint8_t *e = (const uint8_t *)root + sizeof(sdt_t);
    for (uint32_t i = 0; i < n && i < 64; i++) {
        uint64_t pa = 0;
        if (wide) memcpy(&pa, e + 8 * i, 8);
        else { uint32_t p32; memcpy(&p32, e + 4 * i, 4); pa = p32; }
        const sdt_t *t = table_at(pa);
        if (t && !memcmp(t->sig, sig, 4)) return t;
    }
    return 0;
}

static void acpi_task(void *arg) {
    (void)arg;
    for (;;) {
        task_sleep_ms(200);
        if (g_pressed) {
            g_pressed = 0;
            kprintf("[acpi] the power button was pressed: shutting down\n");
            system_shutdown_now(0);
        }
    }
}

// the firmware's RSDP (the EBDA's first KiB, then the BIOS area), or 0
static const rsdp_t *rsdp(void) {
    uint64_t bda = 0x40E;                              // the EBDA segment, in the BIOS data area
    __asm__ __volatile__("" : "+r"(bda));              // (a computed address, not a constant array)
    uint16_t ebda_seg = *(volatile uint16_t *)pmm_p2v(bda);
    const rsdp_t *r = 0;
    if (ebda_seg) r = scan((uint64_t)ebda_seg << 4, 1024);
    if (!r) r = scan(0xE0000, 0x20000);
    return r;
}

// v5.6: an ACPI table by its signature ("APIC" = the MADT, srv_smp.c),
// checked (inside the map, length, checksum); 0 if there is none
const void *acpi_table(const char *sig, uint32_t *len) {
    const rsdp_t *r = rsdp();
    const sdt_t *t = r ? find(r, sig) : 0;
    if (t && len) *len = t->len;
    return t;
}

void acpi_init(void) {
    const rsdp_t *r = rsdp();
    if (!r) { kprintf("[acpi] no RSDP: the power button is not available\n"); return; }
    const sdt_t *f = find(r, "FACP");
    if (!f || f->len < 89) { kprintf("[acpi] no FADT: the power button is not available\n"); return; }
    const uint8_t *b = (const uint8_t *)f;
    uint16_t sci; uint32_t smi_cmd, evt_a, evt_b, cnt_a;
    memcpy(&sci, b + 46, 2);
    memcpy(&smi_cmd, b + 48, 4);
    uint8_t acpi_enable = b[52];
    memcpy(&evt_a, b + 56, 4);
    memcpy(&evt_b, b + 60, 4);
    memcpy(&cnt_a, b + 64, 4);
    uint8_t evt_len = b[88];
    if (!evt_a || evt_a > 0xFFFF || !cnt_a || cnt_a > 0xFFFF || evt_len < 4 || sci > 15) {
        kprintf("[acpi] the FADT has no usable PM1 registers\n");
        return;
    }
    g_evt_a = (uint16_t)evt_a; g_evt_b = evt_b <= 0xFFFF ? (uint16_t)evt_b : 0;
    g_evt_len = evt_len; g_cnt_a = (uint16_t)cnt_a; g_sci = (uint8_t)sci;
    // ACPI mode: the firmware hands the events to us (SCI_EN)
    if (!(inw(g_cnt_a) & 1) && smi_cmd && smi_cmd <= 0xFFFF && acpi_enable) {
        outb((uint16_t)smi_cmd, acpi_enable);
        for (int i = 0; i < 300 && !(inw(g_cnt_a) & 1); i++) {
            uint64_t t = pit_ticks();
            while (pit_ticks() == t) __asm__ __volatile__("pause");
        }
    }
    if (!(inw(g_cnt_a) & 1)) { kprintf("[acpi] the chipset did not switch to ACPI mode\n"); return; }
    // clear a stale press, then enable the power button event
    outw(g_evt_a, 1u << 8);
    uint16_t en = (uint16_t)(g_evt_a + g_evt_len / 2);
    outw(en, (uint16_t)(inw(en) | (1u << 8)));
    if (g_evt_b) {
        outw(g_evt_b, 1u << 8);
        uint16_t enb = (uint16_t)(g_evt_b + g_evt_len / 2);
        outw(enb, (uint16_t)(inw(enb) | (1u << 8)));
    }
    if (!task_spawn_kernel("acpi", acpi_task, 0)) { kprintf("[acpi] cannot start its task\n"); return; }
    g_ready = 1;
    pic_unmask(g_sci);
    if (g_sci >= 8) pic_unmask(2);
    kprintf("[acpi] power button ready (SCI irq %d, PM1a events 0x%x)\n", g_sci, g_evt_a);
}

int acpi_sci_irq(void) { return g_ready ? g_sci : -1; }

// from irq_dispatch (interrupts off): note a press, clear the status
void acpi_sci(void) {
    if (!g_ready) return;
    uint16_t s = inw(g_evt_a);
    if (s & (1u << 8)) { outw(g_evt_a, 1u << 8); g_pressed = 1; }
    if (g_evt_b) {
        uint16_t t = inw(g_evt_b);
        if (t & (1u << 8)) { outw(g_evt_b, 1u << 8); g_pressed = 1; }
    }
}
