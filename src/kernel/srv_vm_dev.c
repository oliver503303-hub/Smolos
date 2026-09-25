// SmolOS Server: VM Station's small PC (srv_vm.h). Every register is an I/O
// port: an 8259 pair with its ELCR, an 8254 (channel 0 and the channel-2
// gate on port 0x61), two 16550 serial ports (COM1 at 0x3F8 on IRQ 4, the
// guest's console; COM2 at 0x2F8 on IRQ 3, the agent's channel), the CMOS
// clock, PCI configuration (type 1) with legacy virtio devices: up to three
// disks (IRQ 10, 5, 12) and a network card (IRQ 11). A port nobody answers
// reads as all ones; the first 16 are noted for `vm stat`.
//
// These run in the VM's own task on its reserved core, between two runs of
// the guest; the guest's memory is touched only through vm_gp (checked
// against the guest's RAM). A disk request moves the task to core 0 for the
// file I/O and back (vm_blk_io, srv_vm.c); the network card's frames go
// through rings the network's core fills and empties (srv_vm.c).
#include "kernel.h"
#include "srv_vm.h"

#define PIT_HZ 1193182ull
static inline uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }

int vm_ram_ok(vm_t *V, uint64_t gpa, uint64_t len) {
    return gpa < V->ram_size && len <= V->ram_size - gpa;
}
void *vm_gp(vm_t *V, uint64_t gpa, uint64_t len) {
    uint64_t o = gpa & (VM_CHUNK - 1);
    if (!vm_ram_ok(V, gpa, len) || o + len > VM_CHUNK) return 0;
    return (uint8_t *)pmm_p2v(V->chunk[gpa / VM_CHUNK]) + o;
}
int vm_copy(vm_t *V, uint64_t gpa, void *buf, uint64_t len, int to) {
    if (!vm_ram_ok(V, gpa, len)) return -1;
    uint8_t *b = buf;
    while (len) {
        uint64_t o = gpa & (VM_CHUNK - 1), k = VM_CHUNK - o < len ? VM_CHUNK - o : len;
        uint8_t *g = (uint8_t *)pmm_p2v(V->chunk[gpa / VM_CHUNK]) + o;
        if (to) memcpy(g, b, k); else memcpy(b, g, k);
        gpa += k; b += k; len -= k;
    }
    return 0;
}

void vm_uart_put(vm_uart_t *u, char c) {
    u->out[u->out_n % VM_CON] = c;
    __atomic_add_fetch(&u->out_n, 1, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------- 8259 pair
static int prio(uint8_t m) { if (!m) return 8; int p = 0; while (!(m & (1 << p))) p++; return p; }
static int pic_irq(vm_pic_t *s) {
    uint8_t m = s->irr & ~s->imr;
    int p = prio(m);
    if (p == 8) return -1;
    return p < prio(s->isr) ? p : -1;
}
static void pic_line(vm_t *V, int irq, int level) {
    if (irq < 0 || irq > 15) return;                     // (only the 16 lines the pair has)
    vm_pic_t *s = &V->pic[irq >> 3];
    uint8_t m = 1 << (irq & 7);
    if (s->elcr & m) { if (level) { s->irr |= m; s->lines |= m; } else { s->irr &= ~m; s->lines &= ~m; } }
    else { if (level) { if (!(s->lines & m)) s->irr |= m; s->lines |= m; } else s->lines &= ~m; }
}
static void cascade(vm_t *V) {
    if (pic_irq(&V->pic[1]) >= 0) V->pic[0].irr |= 4; else V->pic[0].irr &= ~4;
}
int vmdev_pending(vm_t *V) { cascade(V); return pic_irq(&V->pic[0]) >= 0; }
int vmdev_ack(vm_t *V) {
    cascade(V);
    vm_pic_t *m = &V->pic[0];
    int irq = pic_irq(m);
    if (irq < 0) return -1;
    int vec;
    if (irq == 2) {
        vm_pic_t *s = &V->pic[1];
        int i2 = pic_irq(s);
        if (i2 < 0) i2 = 7;
        else { if (!(s->elcr & (1 << i2))) s->irr &= ~(1 << i2); if (!s->aeoi) s->isr |= 1 << i2; }
        vec = s->base + i2;
    } else {
        if (!(m->elcr & (1 << irq))) m->irr &= ~(1 << irq);
        vec = m->base + irq;
    }
    if (!m->aeoi) m->isr |= 1 << irq;
    cascade(V);
    return vec;
}
static void pic_out(vm_t *V, int idx, int a0, uint8_t v) {
    vm_pic_t *s = &V->pic[idx];
    if (!a0) {
        if (v & 0x10) { s->step = 1; s->need4 = v & 1; s->imr = 0; s->isr = 0; s->irr = 0; s->read_isr = 0; s->aeoi = 0; }
        else if (v & 0x08) { if (v & 2) s->read_isr = v & 1; }
        else {
            int cmd = v >> 5;
            if (cmd == 1) { int p = prio(s->isr); if (p != 8) s->isr &= ~(1 << p); }
            else if (cmd == 3) s->isr &= ~(1 << (v & 7));
        }
    } else {
        switch (s->step) {
        case 0: s->imr = v; break;
        case 1: s->base = v & 0xF8; s->step = 2; break;
        case 2: s->step = s->need4 ? 3 : 0; break;
        default: s->aeoi = (v >> 1) & 1; s->step = 0; break;
        }
    }
    s->irr |= s->lines & s->elcr;                // (level lines stay requested)
}
static uint8_t pic_in(vm_t *V, int idx, int a0) { vm_pic_t *s = &V->pic[idx]; return a0 ? s->imr : (s->read_isr ? s->isr : s->irr); }

// ---------------------------------------------------------------- 8254 channel 0
static void pit_arm(vm_t *V) {
    uint64_t n = V->pit.n ? V->pit.n : 65536;
    V->pit.period = n * V->tsc_hz / PIT_HZ;
    if (!V->pit.period) V->pit.period = 1;
    V->pit.start = rdtsc();
    V->pit.deadline = V->pit.start + V->pit.period;
    V->pit.periodic = (V->pit.mode == 2 || V->pit.mode == 3 || V->pit.mode == 6 || V->pit.mode == 7);
    V->pit.armed = 1;
}
static void pit_check(vm_t *V) {
    if (!V->pit.armed) return;
    uint64_t now = rdtsc();
    if (now < V->pit.deadline) return;
    pic_line(V, 0, 1); pic_line(V, 0, 0);
    V->n_pit++;
    if (V->pit.periodic) {
        V->pit.deadline += V->pit.period;
        if (V->pit.deadline < now) V->pit.deadline = now + V->pit.period;   // missed ticks are dropped
    } else V->pit.armed = 0;
}
static uint16_t pit_count(vm_t *V) {
    uint64_t n = V->pit.n ? V->pit.n : 65536;
    if (!V->pit.armed) return 0;
    uint64_t per = V->tsc_hz / PIT_HZ ? V->tsc_hz / PIT_HZ : 1;
    uint64_t el = (rdtsc() - V->pit.start) / per;
    return (uint16_t)(V->pit.periodic ? n - el % n : (el >= n ? 0 : n - el));
}
static void pit_out(vm_t *V, uint16_t port, uint8_t v) {
    if (port == 0x43) {
        int ch = v >> 6;
        if (ch != 0) return;
        if (((v >> 4) & 3) == 0) { V->pit.latch = pit_count(V); V->pit.latched = 1; V->pit.lflip = 0; return; }
        V->pit.access = (v >> 4) & 3; V->pit.mode = (v >> 1) & 7; V->pit.wflip = 0; V->pit.armed = 0;
    } else if (port == 0x40) {
        if (V->pit.access == 3) {
            if (!V->pit.wflip) { V->pit.wlow = v; V->pit.wflip = 1; return; }
            V->pit.n = V->pit.wlow | ((uint32_t)v << 8); V->pit.wflip = 0;
        } else if (V->pit.access == 1) V->pit.n = v;
        else V->pit.n = (uint32_t)v << 8;
        pit_arm(V);
    }
}
static uint8_t pit_in(vm_t *V, uint16_t port) {
    if (port != 0x40) return 0xFF;
    uint16_t c = V->pit.latched ? V->pit.latch : pit_count(V);
    uint8_t r = V->pit.lflip ? (c >> 8) : (c & 0xFF);
    if (V->pit.lflip) V->pit.latched = 0;
    V->pit.lflip ^= 1;
    return r;
}

// ---------------------------------------------------------------- 16550 (COM1, COM2)
static void uart_irq(vm_t *V, vm_uart_t *u) {
    int rx = u->rxh != u->rxt;
    int lvl = (((u->ier & 1) && rx) || ((u->ier & 2) && u->thre)) && (u->mcr & 8);
    if (lvl != u->line) { u->line = lvl; pic_line(V, u->irq, lvl); }
}
static void uart_out(vm_t *V, vm_uart_t *u, int r, uint8_t v) {
    int dlab = u->lcr & 0x80;
    switch (r) {
    case 0:
        if (dlab) { u->dll = v; break; }
        if (u->mcr & 0x10) { int n = (u->rxt + 1) % 64; if (n != u->rxh) { u->rx[u->rxt] = v; u->rxt = n; } }
        else vm_uart_put(u, (char)v);
        u->thre = 1;
        break;
    case 1: if (dlab) u->dlm = v; else { u->ier = v & 0x0F; if (v & 2) u->thre = 1; } break;
    case 2: u->fcr = v; if (v & 2) u->rxh = u->rxt = 0; break;
    case 3: u->lcr = v; break;
    case 4: u->mcr = v & 0x1F; break;
    case 7: u->scr = v; break;
    }
    uart_irq(V, u);
}
static uint8_t uart_in(vm_t *V, vm_uart_t *u, int r) {
    int dlab = u->lcr & 0x80;
    uint8_t x = 0xFF;
    switch (r) {
    case 0:
        if (dlab) { x = u->dll; break; }
        x = 0;
        if (u->rxh != u->rxt) { x = u->rx[u->rxh]; u->rxh = (u->rxh + 1) % 64; }
        break;
    case 1: x = dlab ? u->dlm : u->ier; break;
    case 2: {
        int rx = u->rxh != u->rxt;
        if ((u->ier & 1) && rx) x = 0x04;
        else if ((u->ier & 2) && u->thre) { x = 0x02; u->thre = 0; }
        else x = 0x01;
        if (u->fcr & 1) x |= 0xC0;
        break;
    }
    case 3: x = u->lcr; break;
    case 4: x = u->mcr; break;
    case 5: x = 0x60 | (u->rxh != u->rxt ? 1 : 0); break;
    case 6:
        if (u->mcr & 0x10) x = ((u->mcr & 2) ? 0x10 : 0) | ((u->mcr & 1) ? 0x20 : 0) | ((u->mcr & 4) ? 0x40 : 0) | ((u->mcr & 8) ? 0x80 : 0);
        else x = 0xB0;
        break;
    case 7: x = u->scr; break;
    }
    uart_irq(V, u);
    return x;
}
static void uart_feed(vm_t *V, vm_uart_t *u) {  // bytes typed for the guest
    while (u->in_r != __atomic_load_n(&u->in_w, __ATOMIC_ACQUIRE)) {
        int n = (u->rxt + 1) % 64;
        if (n == u->rxh) break;
        u->rx[u->rxt] = u->in[u->in_r % VM_IN];
        u->rxt = n;
        u->in_r++;
    }
    uart_irq(V, u);
}

// ---------------------------------------------------------------- CMOS clock
static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static uint8_t cmos_read(uint8_t i) {
    rtc_time_t t;
    switch (i & 0x7F) {
    case 0x0A: return 0x26;                     // UIP clear
    case 0x0B: return 0x02;                     // 24 h, BCD
    case 0x0C: return 0;
    case 0x0D: return 0x80;                     // valid
    }
    rtc_read(&t);
    switch (i & 0x7F) {
    case 0x00: return bcd(t.second);
    case 0x02: return bcd(t.minute);
    case 0x04: return bcd(t.hour);
    case 0x07: return bcd(t.day);
    case 0x08: return bcd(t.month);
    case 0x09: return bcd(t.year % 100);
    case 0x32: return bcd(t.year / 100);
    }
    return 0;
}

// ---------------------------------------------------------------- CPUID
static void cpuid_host(uint32_t l, uint32_t s, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ __volatile__("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(l), "c"(s));
}
// what the guest sees: a KVM signature with kvmclock; no APIC, no XSAVE/AVX,
// no SVM, one logical CPU
void vmdev_cpuid(uint32_t l, uint32_t s, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    uint32_t ha, hb, hc, hd;
    *a = *b = *c = *d = 0;
    if (l == 0x40000000) { *a = 0x40000001; memcpy(b, "KVMK", 4); memcpy(c, "VMKV", 4); memcpy(d, "M\0\0\0", 4); return; }
    if (l == 0x40000001) { *a = (1u << 3) | (1u << 1) | (1u << 24); return; }   // CLOCKSOURCE2, NOP_IO_DELAY, STABLE_BIT
    cpuid_host(l & 0x80000000u, 0, &ha, &hb, &hc, &hd);
    uint32_t max = ha;
    if (l < 0x80000000u) { if (max > 7) max = 7; }
    else if (max > 0x80000008u) max = 0x80000008u;
    if (l > max) return;
    cpuid_host(l, s, &ha, &hb, &hc, &hd);
    switch (l) {
    case 0: *a = max; *b = hb; *c = hc; *d = hd; break;
    case 1:
        *a = ha; *b = hb & 0x0000FFFF;
        *c = (hc & ((1u<<0)|(1u<<1)|(1u<<9)|(1u<<13)|(1u<<19)|(1u<<20)|(1u<<22)|(1u<<23)|(1u<<25)|(1u<<30))) | (1u << 31);
        *d = hd & ((1u<<0)|(1u<<2)|(1u<<3)|(1u<<4)|(1u<<5)|(1u<<6)|(1u<<8)|(1u<<11)|(1u<<13)|(1u<<15)|(1u<<16)|(1u<<17)|(1u<<19)|(1u<<23)|(1u<<24)|(1u<<25)|(1u<<26));
        break;
    case 7: if (s == 0) { *b = hb & ((1u<<3)|(1u<<7)|(1u<<8)|(1u<<9)|(1u<<19)|(1u<<20)); } break;
    case 0x80000000u: *a = max; *b = hb; *c = hc; *d = hd; break;
    case 0x80000001u:
        *a = ha;
        *c = hc & ((1u<<0)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<8));
        *d = hd & ((1u<<0)|(1u<<2)|(1u<<3)|(1u<<4)|(1u<<5)|(1u<<6)|(1u<<8)|(1u<<11)|(1u<<13)|(1u<<15)|(1u<<16)|(1u<<17)|(1u<<20)|(1u<<22)|(1u<<23)|(1u<<24)|(1u<<26)|(1u<<29));
        break;
    case 0x80000002u: case 0x80000003u: case 0x80000004u: case 0x80000005u: case 0x80000006u:
        *a = ha; *b = hb; *c = hc; *d = hd; break;
    case 0x80000008u: *a = ha & 0xFFFF; break;
    default: break;
    }
}

// ---------------------------------------------------------------- PCI + legacy virtio
// 00:00.0 host bridge; 00:01.0-00:03.0 disks (vda, vdb, vdc); 00:04.0 the network card
#define VD_NET (1 + VM_DISKS)
static int vd_present(vm_t *V, int dev) {
    if (dev == 0) return 1;
    if (dev >= 1 && dev <= VM_DISKS) return V->disk[dev - 1].h >= 0;
    return dev == VD_NET && V->net;
}
static void vd_irq(vm_t *V, vm_vdev_t *d) { pic_line(V, d->line, d->isr & 1); }
static uint32_t pci_cfg_read(vm_t *V, int dev, int reg) {
    if (dev > VD_NET || !vd_present(V, dev)) return 0xFFFFFFFFu;
    vm_vdev_t *d = &V->vd[dev];
    switch (reg) {
    case 0x00: return dev == 0 ? 0x00081B36u : ((uint32_t)d->id << 16) | 0x1AF4;
    case 0x04: return d->cmd;
    case 0x08: return dev == 0 ? 0x06000000u : dev == VD_NET ? 0x02000000u : 0x01000000u;
    case 0x10: if (!dev) return 0; return d->bar_probe ? ((~(uint32_t)(d->iosize - 1)) | 1) : ((uint32_t)d->iobase | 1);
    case 0x2C: return dev == 0 ? 0 : ((uint32_t)(dev == VD_NET ? 1 : 2) << 16) | 0x1AF4;
    case 0x3C: return dev == 0 ? 0 : (1u << 8) | d->line;
    }
    return 0;
}
static void pci_cfg_write(vm_t *V, int dev, int reg, uint32_t v) {
    if (dev > VD_NET || dev == 0 || !vd_present(V, dev)) return;
    vm_vdev_t *d = &V->vd[dev];
    if (reg == 0x04) d->cmd = (uint16_t)v;
    else if (reg == 0x10) { if (v == 0xFFFFFFFFu) d->bar_probe = 1; else { d->bar_probe = 0; d->iobase = (uint16_t)(v & ~(uint32_t)(d->iosize - 1)); } }
    // (the interrupt line, 0x3C, is read-only: a guest's own value would
    // index the 8259 pair, pic_line, with anything up to 255)
}
static void vd_reset(vm_t *V, vm_vdev_t *d) {
    d->guest_feat = 0; d->status = 0; d->isr = 0; d->qsel = 0; d->more = 0;
    for (int i = 0; i < 2; i++) { d->q[i].pfn = 0; d->q[i].last = 0; }
    vd_irq(V, d);
}
// the legacy ring's layout: descriptors, the available ring, the used ring (page-aligned)
static uint64_t vq_used(vm_vdev_t *d, int qi) { uint64_t b = (uint64_t)d->q[qi].pfn << 12; uint32_t n = d->q[qi].num; return (b + 16ull * n + 4 + 2ull * n + 2 + 4095) & ~4095ull; }
static void vq_push(vm_t *V, vm_vdev_t *d, int qi, uint16_t head, uint32_t len) {
    uint64_t u = vq_used(d, qi);
    uint32_t n = d->q[qi].num;
    uint16_t *uidx = vm_gp(V, u + 2, 2);
    if (!uidx) return;
    uint32_t *el = vm_gp(V, u + 4 + 8ull * (*uidx % n), 8);
    if (!el) return;
    el[0] = head; el[1] = len;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    *uidx = (uint16_t)(*uidx + 1);
}
typedef struct { uint64_t addr; uint32_t len; uint16_t flags, next; } __attribute__((packed)) vdesc_t;
static vdesc_t *vq_desc(vm_t *V, vm_vdev_t *d, int qi, uint16_t i) { return vm_gp(V, ((uint64_t)d->q[qi].pfn << 12) + 16ull * (i % d->q[qi].num), 16); }
static int vq_avail(vm_t *V, vm_vdev_t *d, int qi, uint16_t *head) {
    if (!d->q[qi].pfn || !d->q[qi].num) return 0;
    uint64_t a = ((uint64_t)d->q[qi].pfn << 12) + 16ull * d->q[qi].num;
    uint16_t *idx = vm_gp(V, a + 2, 2);
    if (!idx || d->q[qi].last == *idx) return 0;
    uint16_t *r = vm_gp(V, a + 4 + 2ull * (d->q[qi].last % d->q[qi].num), 2);
    if (!r) return 0;
    *head = *r; d->q[qi].last++;
    return 1;
}

// virtio-blk: every request's buffers checked inside guest RAM; the data moves
// between the disk file and guest RAM on core 0 (vm_blk_io)
// The requests waiting are served in one visit to core 0 (the files are
// core 0's), about 1 MiB of data a visit: a kick can queue a hundred
// requests, and served all at once they held the guest's core for tens
// of seconds (Linux: "soft lockup"). The rest is served at the next turns
// of the VM's loop (vmdev_work), the guest running in between.
#define BLK_BUDGET (1u << 20)
static void blk_work(vm_t *V, vm_vdev_t *d) {
    uint16_t head;
    int did = 0, at0 = 0;
    uint64_t moved = 0;
    vm_disk_t *dk = &V->disk[d->disk];
    d->more = 0;
    while (1) {
        if (moved >= BLK_BUDGET) { d->more = 1; break; }       // (the next turn looks again)
        if (!vq_avail(V, d, 0, &head)) break;
        vdesc_t *x = vq_desc(V, d, 0, head);
        uint32_t written = 0;
        uint8_t st = 0;
        uint32_t *h = x && x->len >= 16 ? vm_gp(V, x->addr, 16) : 0;
        if (!h || !(x->flags & 1)) { vq_push(V, d, 0, head, 0); V->n_blk_err++; did = 1; continue; }
        uint32_t type = h[0];
        uint64_t sector;
        memcpy(&sector, h + 2, 8);
        uint64_t off = sector * 512;
        vdesc_t *cur = vq_desc(V, d, 0, x->next);
        int guard = 0;
        while (cur && (cur->flags & 1) && guard++ < 256) {  // data descriptors (the last one is the status)
            int err = 0;
            if (!vm_ram_ok(V, cur->addr, cur->len) || cur->len > (1u << 20)) st = 1;
            else if (st) { }                                 // (a segment before failed: the request did)
            else if (type == 0 || type == 1) {
                if (off > dk->size || cur->len > dk->size - off || (type == 1 && dk->ro)) st = 1;
                else {
                    if (!at0) { task_hop(0); at0 = 1; }
                    vm_blk_io(V, d->disk, type == 1, off, cur->addr, cur->len, &err);
                    moved += cur->len;
                    if (err) st = 1;
                    else if (type == 0) written += cur->len;
                }
            } else if (type == 8) {                          // GET_ID (20 bytes)
                char id[20];
                memset(id, 0, sizeof(id));
                memcpy(id, "smolos-vm-disk", 14);
                vm_copy(V, cur->addr, id, cur->len < 20 ? cur->len : 20, 1);
                written += cur->len;
            } else if (type != 4) st = 2;                    // (4: FLUSH, below)
            off += cur->len;
            cur = vq_desc(V, d, 0, cur->next);
        }
        if (type == 4 && !st) {                          // FLUSH: the direct way's writes on the disk for good
            if (!at0) { task_hop(0); at0 = 1; }
            if (vm_blk_flush(V, d->disk) < 0) st = 1;
        }
        uint8_t *sp = cur ? vm_gp(V, cur->addr, 1) : 0;
        if (sp) { *sp = st; written++; }
        if (st) V->n_blk_err++;
        vq_push(V, d, 0, head, written);
        V->n_blk++;
        did = 1;
    }
    if (at0) task_hop(V->core);
    if (did) { d->isr |= 1; vd_irq(V, d); }
}
static void blk_notify(vm_t *V, vm_vdev_t *d) { blk_work(V, d); }
// (the VM's loop, interrupts on) disk requests a kick left waiting
void vmdev_work(vm_t *V) {
    for (int k = 1; k <= VM_DISKS; k++)
        if (V->vd[k].more && vd_present(V, k)) blk_work(V, &V->vd[k]);
}
int vmdev_busy(vm_t *V) {
    for (int k = 1; k <= VM_DISKS; k++) if (V->vd[k].more) return 1;
    return 0;
}

static int ring_put(vm_ring_t *q, const void *d, uint32_t n) {
    if (n > 1536) return -1;
    uint32_t w = q->w;
    if (w - __atomic_load_n(&q->r, __ATOMIC_ACQUIRE) >= VM_NRING) return -1;
    memcpy(q->buf[w % VM_NRING], d, n);
    q->len[w % VM_NRING] = (uint16_t)n;
    __atomic_store_n(&q->w, w + 1, __ATOMIC_RELEASE);
    return 0;
}
// virtio-net: a frame out must carry the VM's own MAC as its source
static void net_tx(vm_t *V, vm_vdev_t *d) {
    uint16_t head;
    uint8_t f[1600];
    int did = 0;
    while (vq_avail(V, d, 1, &head)) {
        uint32_t n = 0;
        int guard = 0;
        vdesc_t *x = vq_desc(V, d, 1, head);
        while (x && guard++ < 64) {
            // (n <= sizeof(f) always: no sum that could wrap around)
            if (x->len <= sizeof(f) - n && vm_copy(V, x->addr, f + n, x->len, 0) == 0) n += x->len;
            if (!(x->flags & 1)) break;
            x = vq_desc(V, d, 1, x->next);
        }
        if (n > 10 + 14 && !memcmp(f + 10 + 6, V->mac, 6)) {
            if (ring_put(V->txq, f + 10, n - 10) == 0) V->n_txf++; else V->n_txdrop++;
        } else V->n_txdrop++;
        vq_push(V, d, 1, head, 0);
        did = 1;
    }
    if (did) { d->isr |= 1; vd_irq(V, d); vm_net_kick(V); }
}
static void net_rx(vm_t *V, vm_vdev_t *d) {     // frames from the wire into the guest's buffers
    int did = 0;
    vm_ring_t *q = V->rxq;
    while (q->r != __atomic_load_n(&q->w, __ATOMIC_ACQUIRE) && d->q[0].pfn && (d->status & 4)) {
        uint16_t head;
        if (!vq_avail(V, d, 0, &head)) break;
        uint32_t r = q->r, n = q->len[r % VM_NRING];
        uint8_t f[10 + 1536];
        memset(f, 0, 10);                                // the legacy header: nothing offloaded
        memcpy(f + 10, q->buf[r % VM_NRING], n);
        uint32_t total = 10 + n, done = 0;
        int guard = 0;
        vdesc_t *x = vq_desc(V, d, 0, head);
        while (x && done < total && guard++ < 64) {
            if (!(x->flags & 2)) break;
            uint32_t k = x->len < total - done ? x->len : total - done;
            if (vm_copy(V, x->addr, f + done, k, 1) < 0) break;
            done += k;
            if (!(x->flags & 1)) break;
            x = vq_desc(V, d, 0, x->next);
        }
        __atomic_store_n(&q->r, r + 1, __ATOMIC_RELEASE);
        vq_push(V, d, 0, head, done);
        V->n_rxf++;
        did = 1;
    }
    if (did) { d->isr |= 1; vd_irq(V, d); }
}
static int vd_of_port(vm_t *V, uint16_t port) {
    for (int i = 1; i <= VD_NET; i++)
        if (vd_present(V, i) && V->vd[i].iobase && port >= V->vd[i].iobase && port < V->vd[i].iobase + V->vd[i].iosize) return i;
    return -1;
}
static uint32_t vd_in(vm_t *V, int di, int r, int size) {
    vm_vdev_t *d = &V->vd[di];
    switch (r) {
    case 0: return d->host_feat;
    case 4: return d->guest_feat;
    case 8: return d->q[d->qsel & 1].pfn;
    case 12: return d->qsel < d->nq ? 256 : 0;
    case 14: return d->qsel;
    case 18: return d->status;
    case 19: { uint8_t x = d->isr; d->isr = 0; vd_irq(V, d); return x; }
    }
    if (r >= 20) {
        uint8_t cfg[16];
        memset(cfg, 0, sizeof(cfg));
        if (di == VD_NET) memcpy(cfg, V->mac, 6);
        else {
            // capacity; size_max and seg_max (VIRTIO_BLK_F_SIZE_MAX, _SEG_MAX):
            // without them Linux sent segments of 1.25 MiB, refused (EIO)
            uint64_t sec = V->disk[di - 1].size / 512;
            uint32_t smax = 1u << 20, segs = 126;
            memcpy(cfg, &sec, 8); memcpy(cfg + 8, &smax, 4); memcpy(cfg + 12, &segs, 4);
        }
        uint32_t v = 0;
        for (int i = 0; i < size && r - 20 + i < 16; i++) v |= (uint32_t)cfg[r - 20 + i] << (8 * i);
        return v;
    }
    return 0xFFFFFFFFu;
}
static void vd_out(vm_t *V, int di, int r, uint32_t v) {
    vm_vdev_t *d = &V->vd[di];
    switch (r) {
    case 4: d->guest_feat = v & d->host_feat; break;
    case 8: if (d->qsel < d->nq) { d->q[d->qsel].pfn = v; d->q[d->qsel].num = 256; d->q[d->qsel].last = 0; } break;
    case 14: d->qsel = (uint16_t)v; break;
    case 16: if (di != VD_NET) blk_notify(V, d); else if (v == 1) net_tx(V, d); else net_rx(V, d); break;
    case 18: d->status = (uint8_t)v; if (!v) vd_reset(V, d); break;
    }
}

// ---------------------------------------------------------------- the port bus
static void note_port(vm_t *V, uint16_t port) {
    if (V->n_unk >= 16) return;
    for (int i = 0; i < V->n_unk; i++) if (V->unk_ports[i] == port) return;
    V->unk_ports[V->n_unk++] = port;
}
static uint32_t ones(int size) { return size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0xFFFFFFFFu; }

uint32_t vmdev_in(vm_t *V, uint16_t port, int size) {
    if (port == 0x20 || port == 0x21) return pic_in(V, 0, port & 1);
    if (port == 0xA0 || port == 0xA1) return pic_in(V, 1, port & 1);
    if (port == 0x4D0 || port == 0x4D1) return V->pic[port & 1].elcr;
    if (port >= 0x40 && port <= 0x43) return pit_in(V, port);
    if (port == 0x61) return 0x20;
    if (port == 0x70) return V->cmos_idx;
    if (port == 0x71) return cmos_read(V->cmos_idx);
    if (port == 0xCF8 && size == 4) return V->pci_addr;
    if (port >= 0xCFC && port <= 0xCFF) {
        if (!(V->pci_addr & 0x80000000u) || ((V->pci_addr >> 16) & 0xFF) || ((V->pci_addr >> 8) & 7)) return ones(size);
        uint32_t v = pci_cfg_read(V, (V->pci_addr >> 11) & 31, V->pci_addr & 0xFC) >> (8 * (port - 0xCFC));
        return size == 1 ? (v & 0xFF) : size == 2 ? (v & 0xFFFF) : v;
    }
    { int di = vd_of_port(V, port); if (di > 0) return vd_in(V, di, port - V->vd[di].iobase, size); }
    if (port >= 0x3F8 && port <= 0x3FF) return uart_in(V, &V->uart[0], port - 0x3F8);
    if (port >= 0x2F8 && port <= 0x2FF) return uart_in(V, &V->uart[1], port - 0x2F8);
    if (port == 0x60 || port == 0x64) return 0xFF;               // no keyboard controller
    note_port(V, port);
    return ones(size);
}

void vmdev_out(vm_t *V, uint16_t port, int size, uint32_t v) {
    if (port == 0x20 || port == 0x21) { pic_out(V, 0, port & 1, (uint8_t)v); return; }
    if (port == 0xA0 || port == 0xA1) { pic_out(V, 1, port & 1, (uint8_t)v); return; }
    if (port == 0x4D0 || port == 0x4D1) { V->pic[port & 1].elcr = (uint8_t)v & (port == 0x4D0 ? 0xF8 : 0xDE); return; }
    if (port >= 0x40 && port <= 0x43) { pit_out(V, port, (uint8_t)v); return; }
    if (port >= 0x3F8 && port <= 0x3FF) { uart_out(V, &V->uart[0], port - 0x3F8, (uint8_t)v); return; }
    if (port >= 0x2F8 && port <= 0x2FF) { uart_out(V, &V->uart[1], port - 0x2F8, (uint8_t)v); return; }
    if (port == 0x64 && (v & 0xFF) == 0xFE) { vm_stop_why(V, "the guest restarted (keyboard controller)"); return; }
    if (port == 0x92 && (v & 1)) { vm_stop_why(V, "the guest restarted (port 92)"); return; }
    if (port == 0xCF9 && (v & 4)) { vm_stop_why(V, "the guest restarted (port CF9)"); return; }
    if (port == 0x80 || port == 0x61) return;
    if (port == 0x70) { V->cmos_idx = (uint8_t)v; return; }
    if (port == 0x71) return;
    if (port == 0xCF8 && size == 4) { V->pci_addr = v; return; }
    if (port >= 0xCFC && port <= 0xCFF) {
        if (!(V->pci_addr & 0x80000000u) || ((V->pci_addr >> 16) & 0xFF) || ((V->pci_addr >> 8) & 7)) return;
        int dev = (V->pci_addr >> 11) & 31, reg = V->pci_addr & 0xFC, sh = 8 * (port - 0xCFC);
        uint32_t old = pci_cfg_read(V, dev, reg), mask = (size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
        if (reg == 0x10 && size == 4) pci_cfg_write(V, dev, reg, v);
        else pci_cfg_write(V, dev, reg, (old & ~mask) | ((v << sh) & mask));
        return;
    }
    { int di = vd_of_port(V, port); if (di > 0) { vd_out(V, di, port - V->vd[di].iobase, v); return; } }
    note_port(V, port);
}

void vmdev_tick(vm_t *V) {
    pit_check(V);
    uart_feed(V, &V->uart[0]);
    uart_feed(V, &V->uart[1]);
    if (V->net) net_rx(V, &V->vd[VD_NET]);
}

// the devices as a PC starts them
void vmdev_reset(vm_t *V) {
    memset(V->pic, 0, sizeof(V->pic));
    V->pic[0].imr = V->pic[1].imr = 0xFF;
    memset(&V->pit, 0, sizeof(V->pit));
    for (int i = 0; i < 2; i++) {
        vm_uart_t *u = &V->uart[i];
        u->ier = u->lcr = u->mcr = u->scr = u->dll = u->dlm = u->fcr = 0;
        u->thre = 1; u->rxh = u->rxt = 0; u->line = 0;
        u->irq = i == 0 ? 4 : 3;
    }
    memset(V->vd, 0, sizeof(V->vd));
    for (int k = 0; k < VM_DISKS; k++) {
        vm_vdev_t *d = &V->vd[1 + k];
        d->id = 0x1001; d->iobase = (uint16_t)(0xC040 + 0x40 * k); d->iosize = 0x40; d->nq = 1; d->disk = k;
        d->line = k == 0 ? 10 : k == 1 ? 5 : 12;
        d->host_feat = (1u << 1) | (1u << 2) | (1u << 9) | (V->disk[k].ro ? (1u << 5) : 0);   // SIZE_MAX, SEG_MAX, FLUSH, RO
    }
    vm_vdev_t *n = &V->vd[VD_NET];
    n->id = 0x1000; n->iobase = 0xC100; n->iosize = 0x40; n->line = 11; n->nq = 2;
    n->host_feat = 1u << 5;                                         // VIRTIO_NET_F_MAC
    V->pci_addr = 0;
    V->cmos_idx = 0;
}
