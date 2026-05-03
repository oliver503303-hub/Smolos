// SmolOS - shutdown / reset.
//
// Real ACPI shutdown means parsing the FADT, finding PM1a_CNT, writing
// SLP_TYPa | SLP_EN. We don't have a full ACPI parser, so we use the
// well-known QEMU/Bochs/VMware vendor ports first (PIIX4 0xB004, modern
// QEMU 0x604, Bochs 0x8900). On real hardware this is a no-op and we
// fall through to a halt loop.
//
// Reset is easy: pulse the 8042 keyboard controller's CPU reset line.

#include "kernel.h"
#include "io.h"

void power_off(void) {
    // v1.2: flush the SmolFS dirty flag so the next mount comes back
    // clean and skips fsck. Doing this before cli() means a slow disk
    // doesn't lock the box.
    (void)sfs_sync_clean();

    cli();

    // QEMU >= 1.0 ACPI shutdown
    outw(0x604, 0x2000);
    // PIIX4 / older QEMU
    outw(0xB004, 0x2000);
    // VirtualBox
    outw(0x4004, 0x3400);
    // Bochs
    for (const char *p = "Shutdown"; *p; p++) outb(0x8900, (uint8_t)*p);

    // Real hardware: park the CPU.
    for (;;) hlt();
}

void power_reboot(void) {
    (void)sfs_sync_clean();

    cli();

    // Drain the 8042 output buffer.
    for (int i = 0; i < 32; i++) {
        if (!(inb(0x64) & 1)) break;
        (void)inb(0x60);
    }

    // Pulse CPU reset line.
    outb(0x64, 0xFE);

    // If that didn't fire, force a triple fault.
    struct { uint16_t l; uint64_t b; } __attribute__((packed)) idt = {0, 0};
    __asm__ __volatile__("lidt %0; int $0x03" : : "m"(idt));

    for (;;) hlt();
}
