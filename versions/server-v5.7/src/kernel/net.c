// SmolOS — virtio-net (legacy PCI) driver.
//
// Targets the QEMU device exposed by `-nic user,model=virtio-net-pci`.
// Vendor 0x1AF4, device 0x1000 (transitional virtio-net).
//
// We program the legacy I/O-port BAR (BAR0) only — modern (1.0) MMIO
// capabilities are ignored. Negotiated features are limited to MAC
// (and STATUS where available); we deliberately do NOT negotiate
// MRG_RXBUF or VERSION_1, so the on-the-wire virtio-net header is the
// 10-byte legacy struct, which keeps RX parsing trivial.
//
// Two virtqueues:
//   RX (queue 0)  - we hand the device 16 4 KiB buffers, it fills them
//   TX (queue 1)  - we put outbound frames here, prepended by hdr
//
// IRQ wiring: PCI INTx routes to ISA IRQ 11 in QEMU's q35/i440fx
// default. We read the routed line out of PCI config (offset 0x3C)
// and unmask that line on the PIC. The handler reads the device's
// ISR (clears it on read) and pings net_poll() via a flag drained by
// the net kernel task.

#include "kernel.h"
#include "net_own.h"
#include "net.h"
#include "io.h"

// ----- PCI -----
#define VIRTIO_VENDOR     0x1AF4
#define VIRTIO_NET_DEV    0x1000

// ----- Legacy virtio I/O register offsets (relative to BAR0 base) -----
#define VIO_HOST_FEAT     0x00      // u32 R
#define VIO_GUEST_FEAT    0x04      // u32 W
#define VIO_QADDR         0x08      // u32 W   (PFN, i.e. addr >> 12)
#define VIO_QSIZE         0x0C      // u16 R
#define VIO_QSEL          0x0E      // u16 W
#define VIO_QNOTIFY       0x10      // u16 W   (queue index)
#define VIO_STATUS        0x12      // u8  RW
#define VIO_ISR           0x13      // u8  R   (clears on read)
#define VIO_DEV_CFG       0x14      // device-specific config (no MSI-X)

// Status bits
#define VS_ACK            0x01
#define VS_DRIVER         0x02
#define VS_DRIVER_OK      0x04
#define VS_FEATURES_OK    0x08
#define VS_FAILED         0x80

// Feature bits (subset)
#define VIRTIO_NET_F_MAC      (1u << 5)
#define VIRTIO_NET_F_STATUS   (1u << 16)

// ----- Virtqueue layout -----
#define VQ_SIZE        256
#define VQ_BUFS        16
#define VQ_BUF_BYTES   2048

#define VRING_DESC_F_NEXT     1
#define VRING_DESC_F_WRITE    2

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} virtq_desc_t;

typedef struct __attribute__((packed)) {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[VQ_SIZE];
    uint16_t used_event;
} virtq_avail_t;

typedef struct __attribute__((packed)) {
    uint32_t id;
    uint32_t len;
} virtq_used_elem_t;

typedef struct __attribute__((packed)) {
    uint16_t flags;
    uint16_t idx;
    virtq_used_elem_t ring[VQ_SIZE];
    uint16_t avail_event;
} virtq_used_t;

// 12 KiB-aligned static arena per queue.
//   page 0: descriptors  (16 * 256 = 4096 bytes, exactly fills a page)
//   page 1: avail        (6 + 2*256 + 2 = 520 bytes, padded to 4096)
//   page 2: used         (6 + 8*256 + 2 = 2056 bytes, padded to 4096)
#define VQ_AREA_SIZE (3 * 4096)
static uint8_t g_rx_area[VQ_AREA_SIZE] __attribute__((aligned(4096)));
static uint8_t g_tx_area[VQ_AREA_SIZE] __attribute__((aligned(4096)));

typedef struct {
    // The device writes `used` (and reads desc/avail) via DMA — volatile
    // so the reap loops reload idx each iteration instead of hoisting it.
    volatile virtq_desc_t  *desc;
    volatile virtq_avail_t *avail;
    volatile virtq_used_t  *used;
    uint16_t       last_used;
    uint16_t       free_head;       // simple LIFO of free descriptor indexes
    uint16_t       free_count;
} vq_t;

static vq_t g_rx, g_tx;

// 10-byte legacy virtio-net header that prefixes every packet on the
// wire. We never set the offload bits so it's just zeroes for TX.
typedef struct __attribute__((packed)) {
    uint8_t  flags;
    uint8_t  gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
} vnet_hdr_t;

// Per-buffer storage: header + ethernet payload, contiguous. v5.6: TX
// descriptor d always carries g_tx_bufs[d], so a buffer is written again
// only after the device has given its descriptor back (a round robin over
// the buffers reused one the device was still reading once more than 16
// frames were on their way).
static uint8_t g_rx_bufs[VQ_BUFS][VQ_BUF_BYTES] __attribute__((aligned(16)));
static uint8_t g_tx_bufs[VQ_BUFS][VQ_BUF_BYTES] __attribute__((aligned(16)));
static uint8_t  g_tx_inflight[VQ_BUFS];   // descriptor handed to the device, not yet reaped

// ----- Driver state -----
static int       g_present;
static uint16_t  g_iobase;
static uint8_t   g_irq;
static uint8_t   g_mac[6];
static uint16_t  g_link_status;     // last STATUS field, 1 = up if F_STATUS
static int       g_have_status_feat;
static volatile uint32_t g_isr_pending;

static uint32_t g_rx_pkts, g_tx_pkts, g_rx_bytes, g_tx_bytes;

// ----- I/O wrappers -----
static inline uint8_t  vio_inb(uint16_t off) { return inb(g_iobase + off); }
static inline uint16_t vio_inw(uint16_t off) { return inw(g_iobase + off); }
static inline uint32_t vio_inl(uint16_t off) { return inl(g_iobase + off); }
static inline void vio_outb(uint16_t off, uint8_t v)  { outb(g_iobase + off, v); }
static inline void vio_outw(uint16_t off, uint16_t v) { outw(g_iobase + off, v); }
static inline void vio_outl(uint16_t off, uint32_t v) { outl(g_iobase + off, v); }

static void status_set_bit(uint8_t bit) {
    vio_outb(VIO_STATUS, vio_inb(VIO_STATUS) | bit);
}

// ----- PCI helpers -----
static int find_virtio_net(uint8_t *bus, uint8_t *slot, uint8_t *fn) {
    int n = pci_count();
    for (int i = 0; i < n; i++) {
        const pci_dev_t *d = pci_at(i);
        if (d->vendor == VIRTIO_VENDOR && d->device == VIRTIO_NET_DEV) {
            *bus  = d->bus;
            *slot = d->slot;
            *fn   = d->fn;
            return 1;
        }
    }
    return 0;
}

// Walk BAR0..BAR5 for an I/O-space BAR (low bit set).
static uint16_t find_io_bar(uint8_t bus, uint8_t slot, uint8_t fn) {
    for (int b = 0; b < 6; b++) {
        uint32_t bar = pci_read32(bus, slot, fn, 0x10 + b * 4);
        if (bar & 1) return (uint16_t)(bar & ~0x3);
    }
    return 0;
}

// ----- Virtqueue setup -----
static void vq_setup_area(uint8_t *area, vq_t *vq) {
    vq->desc  = (volatile virtq_desc_t  *)(area + 0);
    vq->avail = (volatile virtq_avail_t *)(area + 4096);
    vq->used  = (volatile virtq_used_t  *)(area + 8192);
    for (int i = 0; i < VQ_AREA_SIZE; i++) area[i] = 0;
    // Build a free list: every descriptor's `next` points at i+1. v5.6:
    // only the first VQ_BUFS, one per buffer (descriptor d <-> buffer d);
    // the ring itself keeps the device's VQ_SIZE entries.
    for (int i = 0; i < VQ_BUFS - 1; i++) vq->desc[i].next = (uint16_t)(i + 1);
    vq->desc[VQ_BUFS - 1].next = 0xFFFF;
    vq->free_head  = 0;
    vq->free_count = VQ_BUFS;
    vq->last_used  = 0;
}

static int vq_alloc_desc(vq_t *vq) {
    if (vq->free_count == 0) return -1;
    int idx = vq->free_head;
    vq->free_head = vq->desc[idx].next;
    vq->free_count--;
    return idx;
}

static void vq_free_desc(vq_t *vq, int idx) {
    vq->desc[idx].next = vq->free_head;
    vq->free_head = (uint16_t)idx;
    vq->free_count++;
}

static void vq_publish(vq_t *vq, int desc_idx) {
    uint16_t pos = vq->avail->idx % VQ_SIZE;
    vq->avail->ring[pos] = (uint16_t)desc_idx;
    __asm__ __volatile__("" ::: "memory");
    vq->avail->idx++;
}

// Push every RX buffer on the avail ring — device fills them as packets
// come in. Each buffer is described by a single descriptor with WRITE.
static void rx_refill_all(void) {
    for (int i = 0; i < VQ_BUFS; i++) {
        int d = vq_alloc_desc(&g_rx);
        if (d < 0) break;
        g_rx.desc[d].addr  = (uint64_t)(uintptr_t)g_rx_bufs[i];
        g_rx.desc[d].len   = VQ_BUF_BYTES;
        g_rx.desc[d].flags = VRING_DESC_F_WRITE;
        g_rx.desc[d].next  = 0;
        vq_publish(&g_rx, d);
    }
    vio_outw(VIO_QNOTIFY, 0);   // RX queue
}

// ----- Public API -----
int net_present(void)         { return g_present; }
int net_irq(void)             { return g_present ? g_irq : -1; }
const uint8_t *net_mac(void)  { return g_mac; }
const char *net_chipset(void) { return g_present ? "virtio-net (legacy PCI)" : "(none)"; }
uint32_t net_rx_packets(void) { return g_rx_pkts; }
uint32_t net_tx_packets(void) { return g_tx_pkts; }
uint32_t net_rx_bytes(void)   { return g_rx_bytes; }
uint32_t net_tx_bytes(void)   { return g_tx_bytes; }

int net_link_up(void) {
    if (!g_present) return 0;
    if (!g_have_status_feat) return 1;   // no feature -> assume up
    return (g_link_status & 1) != 0;
}

// ----- Init -----
int net_init(void) {
    uint8_t bus, slot, fn;
    if (!find_virtio_net(&bus, &slot, &fn)) {
        kprintf("[net] no virtio-net device on PCI\n");
        return -1;
    }
    g_iobase = find_io_bar(bus, slot, fn);
    if (!g_iobase) {
        kprintf("[net] virtio-net found at %u:%u.%u but has no I/O BAR\n",
                bus, slot, fn);
        return -1;
    }
    g_irq = pci_read8(bus, slot, fn, 0x3C);
    if (g_irq == 0xFF) g_irq = 11;       // reasonable QEMU default

    // Enable bus master + I/O space in PCI command register.
    uint32_t cmd = pci_read32(bus, slot, fn, 0x04);
    cmd |= (1u << 0) | (1u << 2);       // I/O space, bus master
    // pci_write32 isn't exposed; reuse the read addr trick.
    outl(0xCF8, (uint32_t)0x80000000 | ((uint32_t)bus<<16) |
                ((uint32_t)slot<<11) | ((uint32_t)fn<<8) | 0x04);
    outl(0xCFC, cmd);

    kprintf("[net] virtio-net at %u:%u.%u  iobase=0x%x irq=%u\n",
            bus, slot, fn, g_iobase, g_irq);

    // Reset.
    vio_outb(VIO_STATUS, 0);
    status_set_bit(VS_ACK);
    status_set_bit(VS_DRIVER);

    // Negotiate features: MAC + STATUS only.
    uint32_t host = vio_inl(VIO_HOST_FEAT);
    uint32_t want = 0;
    if (host & VIRTIO_NET_F_MAC)    want |= VIRTIO_NET_F_MAC;
    if (host & VIRTIO_NET_F_STATUS) { want |= VIRTIO_NET_F_STATUS; g_have_status_feat = 1; }
    vio_outl(VIO_GUEST_FEAT, want);

    // Read the MAC out of device config (offset 0x14 with no MSI-X).
    for (int i = 0; i < 6; i++) g_mac[i] = vio_inb(VIO_DEV_CFG + i);

    // Set up RX queue (queue 0).
    vq_setup_area(g_rx_area, &g_rx);
    vio_outw(VIO_QSEL, 0);
    uint16_t qsz = vio_inw(VIO_QSIZE);
    if (qsz != VQ_SIZE) {
        kprintf("[net] WARN: device queue size %u != driver %u, refusing\n",
                qsz, VQ_SIZE);
        vio_outb(VIO_STATUS, VS_FAILED);
        return -1;
    }
    vio_outl(VIO_QADDR, (uint32_t)((uintptr_t)g_rx_area >> 12));

    // Set up TX queue (queue 1).
    vq_setup_area(g_tx_area, &g_tx);
    vio_outw(VIO_QSEL, 1);
    qsz = vio_inw(VIO_QSIZE);
    if (qsz != VQ_SIZE) {
        vio_outb(VIO_STATUS, VS_FAILED);
        return -1;
    }
    vio_outl(VIO_QADDR, (uint32_t)((uintptr_t)g_tx_area >> 12));

    status_set_bit(VS_DRIVER_OK);

    rx_refill_all();

    if (g_have_status_feat) {
        // STATUS field is u16 at devcfg + 6.
        g_link_status = vio_inw(VIO_DEV_CFG + 6);
    }

    g_present = 1;
    char macs[24];
    net_mac_str(g_mac, macs, sizeof(macs));
    kprintf("[net] up. MAC=%s link=%s\n",
            macs, net_link_up() ? "up" : "down");

    // Unmask the IRQ line the device sits on.
    pic_unmask(g_irq);
    return 0;
}

static void tx_reap(void);

// ----- TX -----
#ifdef SERVER_BUILD
// VM Station (srv_vm.c): the server's own frames to a virtual machine on
// it go to that machine and not to the wire (broadcasts to both); frames
// from the wire for a virtual machine go to it only (broadcasts to both)
int vm_net_host_tx(const uint8_t *f, uint32_t len);
int vm_net_from_wire(const uint8_t *f, uint32_t len);
int net_send_wire(const void *data, uint32_t len);
int net_send_frame(const void *data, uint32_t len) {
    if (len >= 14 && vm_net_host_tx(data, len)) return (int)len;
    return net_send_wire(data, len);
}
#define net_send_frame net_send_wire
#endif
// v5.6: the whole send with interrupts off. TCP sends with them off, but
// ARP, UDP and ICMP send with them on, from the net task and from other
// tasks: a switch in the middle let a second sender take the same
// descriptor or change the free list under the first.
int net_send_frame(const void *data, uint32_t len) {
    if (!g_present) return -1;
    if (len == 0 || len > VQ_BUF_BYTES - sizeof(vnet_hdr_t)) return -1;

    uint64_t fl = irq_save_cli();
    // Reclaim finished transmits first. All buffers still on their way:
    // the frame is dropped (TCP sends it again, UDP callers retry).
    tx_reap();
    int d = vq_alloc_desc(&g_tx);
    if (d < 0) { irq_restore(fl); return -1; }

    uint8_t *buf = g_tx_bufs[d];
    vnet_hdr_t *h = (vnet_hdr_t *)buf;
    for (size_t i = 0; i < sizeof(*h); i++) ((uint8_t *)h)[i] = 0;
    memcpy(buf + sizeof(*h), data, len);

    g_tx.desc[d].addr  = (uint64_t)(uintptr_t)buf;
    g_tx.desc[d].len   = (uint32_t)(sizeof(*h) + len);
    g_tx.desc[d].flags = 0;             // device READS this buffer
    g_tx.desc[d].next  = 0;
    g_tx_inflight[d] = 1;
    vq_publish(&g_tx, d);
    vio_outw(VIO_QNOTIFY, 1);

    g_tx_pkts++;
    g_tx_bytes += len;
    irq_restore(fl);
    return (int)len;
}
#ifdef SERVER_BUILD
#undef net_send_frame
#endif

// ----- RX drain -----
static void rx_drain(void) {
    // Bound the drain so a device that keeps the used ring perpetually
    // ahead can't pin the net task forever.
    int budget = VQ_SIZE;
    while (g_rx.last_used != g_rx.used->idx && budget-- > 0) {
        uint16_t pos = g_rx.last_used % VQ_SIZE;
        volatile virtq_used_elem_t *e = &g_rx.used->ring[pos];
        uint32_t id  = e->id;
        uint32_t got = e->len;
        g_rx.last_used++;

        // Trust nothing the device wrote: the id must be one of our RX
        // descriptors, the buffer address must be one of our RX buffers,
        // and the byte count must fit in it.
        int id_ok = id < VQ_BUFS;
        uint8_t *buf = id_ok ? (uint8_t *)(uintptr_t)g_rx.desc[id].addr : 0;
        int buf_ok = buf && buf >= &g_rx_bufs[0][0] &&
                     buf < &g_rx_bufs[VQ_BUFS - 1][0] + VQ_BUF_BYTES &&
                     ((buf - &g_rx_bufs[0][0]) % VQ_BUF_BYTES) == 0;
        if (id_ok && buf_ok && got <= VQ_BUF_BYTES) {
            // Strip the 10-byte legacy virtio-net header.
            if (got >= sizeof(vnet_hdr_t)) {
                uint32_t plen = got - sizeof(vnet_hdr_t);
#ifdef SERVER_BUILD
                if (!(plen >= 14 && vm_net_from_wire(buf + sizeof(vnet_hdr_t), plen)))
#endif
                net_proto_rx(buf + sizeof(vnet_hdr_t), plen);
                g_rx_pkts++;
                g_rx_bytes += plen;
            }
            // Re-arm this descriptor for another receive.
            g_rx.desc[id].addr  = (uint64_t)(uintptr_t)buf;
            g_rx.desc[id].len   = VQ_BUF_BYTES;
            g_rx.desc[id].flags = VRING_DESC_F_WRITE;
            g_rx.desc[id].next  = 0;
            vq_publish(&g_rx, id);
        }
    }
    vio_outw(VIO_QNOTIFY, 0);
}

// Reclaim TX descriptors the device has signalled done (interrupts off:
// the free list is shared with net_send_frame).
static void tx_reap(void) {
    int budget = VQ_SIZE;
    while (g_tx.last_used != g_tx.used->idx && budget-- > 0) {
        uint16_t pos = g_tx.last_used % VQ_SIZE;
        uint32_t id  = g_tx.used->ring[pos].id;
        g_tx.last_used++;
        // Only free descriptors we actually handed out: a repeated or
        // bogus id from the device would otherwise double-link the free
        // list and hand two future frames the same descriptor.
        if (id < VQ_BUFS && g_tx_inflight[id]) {
            g_tx_inflight[id] = 0;
            vq_free_desc(&g_tx, (int)id);
        }
    }
}

// ----- IRQ + poll path -----
void net_irq_handler(void) {
    if (!g_present) return;
    // ISR clears on read; just record the pending bit.
    (void)vio_inb(VIO_ISR);
    g_isr_pending = 1;
    net_kick();                         // v5.6 Phase 4: the net task on its own core
}

// v5.6 Phase 4: the net task (kernel.c) and what wakes it. On the
// network's own core it naps between rounds; the card's interrupt (on any
// core) and a packet sent to this machine itself wake it at once.
static task_t *g_net_task;
static volatile int g_net_work;
void net_set_task(task_t *t) { g_net_task = t; }
void net_kick(void) {
    if (!net_core() || !g_net_task) return;
    __atomic_store_n(&g_net_work, 1, __ATOMIC_RELEASE);
    task_wake(g_net_task);
}
void net_wait(uint32_t ms) { task_nap_until(&g_net_work, ms); }

void net_poll(void) {
    if (!g_present) return;
    NET_OWNED();
    if (g_isr_pending) {
        g_isr_pending = 0;
    }
    // Always drain — RX may have queued without an IRQ if we missed it.
    rx_drain();
    uint64_t fl = irq_save_cli();
    tx_reap();
    irq_restore(fl);
    if (g_have_status_feat) {
        g_link_status = vio_inw(VIO_DEV_CFG + 6);
    }
}

// ----- Formatting helpers -----
static char to_hex(int n) { return (char)((n < 10) ? '0' + n : 'a' + (n - 10)); }

void net_ip_str(uint32_t ip, char *out, int cap) {
    if (cap <= 0) return;
    char buf[32];
    int n = ksnprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                      (unsigned)((ip >> 24) & 0xFF),
                      (unsigned)((ip >> 16) & 0xFF),
                      (unsigned)((ip >>  8) & 0xFF),
                      (unsigned)((ip      ) & 0xFF));
    int copy = (n < cap - 1) ? n : cap - 1;
    for (int i = 0; i < copy; i++) out[i] = buf[i];
    out[copy] = 0;
}

void net_mac_str(const uint8_t *mac, char *out, int cap) {
    if (cap < 18) { if (cap > 0) out[0] = 0; return; }
    int j = 0;
    for (int i = 0; i < 6; i++) {
        out[j++] = to_hex((mac[i] >> 4) & 0xF);
        out[j++] = to_hex(mac[i] & 0xF);
        if (i < 5) out[j++] = ':';
    }
    out[j] = 0;
}

int net_parse_ip(const char *s, uint32_t *out) {
    uint32_t parts[4] = {0,0,0,0};
    int idx = 0, val = 0, digits = 0;
    for (const char *p = s; ; p++) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            digits++;
            if (val > 255) return 0;
        } else if (*p == '.' || *p == 0) {
            if (digits == 0) return 0;
            if (idx > 3) return 0;
            parts[idx++] = (uint32_t)val;
            val = 0; digits = 0;
            if (*p == 0) break;
        } else {
            return 0;
        }
    }
    if (idx != 4) return 0;
    *out = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return 1;
}
