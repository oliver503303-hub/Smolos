// SmolOS - PCI configuration space (mechanism #1) + bus enumeration.

#include "kernel.h"
#include "io.h"

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

static uint32_t pci_make_addr(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off) {
    return (uint32_t)0x80000000
         | ((uint32_t)bus  << 16)
         | ((uint32_t)slot << 11)
         | ((uint32_t)fn   << 8)
         | (off & 0xFC);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off) {
    outl(PCI_CONFIG_ADDRESS, pci_make_addr(bus, slot, fn, off));
    return inl(PCI_CONFIG_DATA);
}

uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off) {
    uint32_t v = pci_read32(bus, slot, fn, off & 0xFC);
    return (uint16_t)((v >> ((off & 2) * 8)) & 0xFFFF);
}

uint8_t pci_read8(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off) {
    uint32_t v = pci_read32(bus, slot, fn, off & 0xFC);
    return (uint8_t)((v >> ((off & 3) * 8)) & 0xFF);
}

#define PCI_MAX 64
static pci_dev_t g_devs[PCI_MAX];
static int g_dev_count = 0;

static const char *class_name(uint8_t class_, uint8_t sub) {
    switch (class_) {
        case 0x00: return "Legacy device";
        case 0x01:
            switch (sub) {
                case 0x01: return "IDE controller";
                case 0x06: return "SATA controller";
                default:   return "Mass storage";
            }
        case 0x02: return "Network controller";
        case 0x03: return "Display controller";
        case 0x04: return "Multimedia";
        case 0x05: return "Memory controller";
        case 0x06:
            switch (sub) {
                case 0x00: return "Host bridge";
                case 0x01: return "ISA bridge";
                case 0x04: return "PCI-PCI bridge";
                default:   return "Bridge";
            }
        case 0x07: return "Comms / serial";
        case 0x08: return "System peripheral";
        case 0x09: return "Input device";
        case 0x0A: return "Docking station";
        case 0x0B: return "Processor";
        case 0x0C:
            switch (sub) {
                case 0x03: return "USB controller";
                default:   return "Serial bus";
            }
        case 0x0D: return "Wireless";
        case 0xFF: return "(none)";
        default:   return "Other";
    }
}

const char *pci_vendor_name(uint16_t vendor) {
    switch (vendor) {
        case 0x8086: return "Intel";
        case 0x1022: return "AMD";
        case 0x10DE: return "NVIDIA";
        case 0x1002: return "AMD/ATI";
        case 0x1234: return "QEMU/Bochs";
        case 0x1AF4: return "Red Hat (virtio)";
        case 0x10EC: return "Realtek";
        case 0x14E4: return "Broadcom";
        case 0x15AD: return "VMware";
        case 0x80EE: return "VirtualBox";
        case 0x1B36: return "Red Hat (QEMU)";
        case 0x1414: return "Microsoft";
        default:     return "?";
    }
}

static void check_function(uint8_t bus, uint8_t slot, uint8_t fn) {
    uint32_t id = pci_read32(bus, slot, fn, 0x00);
    uint16_t vendor = (uint16_t)(id & 0xFFFF);
    if (vendor == 0xFFFF) return;

    if (g_dev_count >= PCI_MAX) return;
    pci_dev_t *d = &g_devs[g_dev_count++];
    d->bus    = bus;
    d->slot   = slot;
    d->fn     = fn;
    d->vendor = vendor;
    d->device = (uint16_t)((id >> 16) & 0xFFFF);
    uint32_t cls = pci_read32(bus, slot, fn, 0x08);
    d->revision = (uint8_t)(cls & 0xFF);
    d->prog_if  = (uint8_t)((cls >> 8) & 0xFF);
    d->subclass = (uint8_t)((cls >> 16) & 0xFF);
    d->class_   = (uint8_t)((cls >> 24) & 0xFF);
    d->name = class_name(d->class_, d->subclass);
}

static void check_slot(uint8_t bus, uint8_t slot) {
    uint16_t vendor = pci_read16(bus, slot, 0, 0x00);
    if (vendor == 0xFFFF) return;
    check_function(bus, slot, 0);
    uint8_t header = pci_read8(bus, slot, 0, 0x0E);
    if (header & 0x80) {
        for (uint8_t fn = 1; fn < 8; fn++) check_function(bus, slot, fn);
    }
}

void pci_init(void) {
    g_dev_count = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            check_slot((uint8_t)bus, (uint8_t)slot);
            if (g_dev_count >= PCI_MAX) goto done;
        }
    }
done:
    kprintf("[pci] enumerated %d devices\n", g_dev_count);
}

int pci_count(void) { return g_dev_count; }

const pci_dev_t *pci_at(int i) {
    if (i < 0 || i >= g_dev_count) return 0;
    return &g_devs[i];
}
