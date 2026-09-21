// SmolOS — PS/2 mouse driver.
//
// The mouse hangs off the second PS/2 port behind the i8042 controller.
// We enable it via the controller, ask it to default + enable streaming,
// then collect 3-byte packets out of port 0x60 every IRQ12.
//
// State (g_mouse) is published to the rest of the kernel for the cursor
// drawer and the window manager to consume.

#include "kernel.h"
#include "io.h"

#define KBC_DATA      0x60
#define KBC_STATUS    0x64
#define KBC_CMD       0x64

#define KBC_OBF       0x01
#define KBC_IBF       0x02
#define KBC_AUX_DATA  0x20

mouse_state_t g_mouse;

static void kbc_wait_in(void)  { for (int i = 0; i < 100000; i++) if (!(inb(KBC_STATUS) & KBC_IBF)) return; }
// Returns 1 when a byte is waiting, 0 on timeout — callers must not
// treat a timed-out read as data.
static int  kbc_wait_out(void) { for (int i = 0; i < 100000; i++) if  (inb(KBC_STATUS) & KBC_OBF)  return 1; return 0; }

static void mouse_write(uint8_t v) {
    kbc_wait_in(); outb(KBC_CMD, 0xD4);
    kbc_wait_in(); outb(KBC_DATA, v);
}

static int mouse_read(uint8_t *out) {
    if (!kbc_wait_out()) return -1;
    *out = inb(KBC_DATA);
    return 0;
}

void mouse_init(void) {
    g_mouse.x = (int)(gfx_w() / 2);
    g_mouse.y = (int)(gfx_h() / 2);
    g_mouse.buttons = 0;
    g_mouse.dirty = 1;

    // The keyboard IRQ is already live at this point and its handler
    // drains port 0x60 on every OBF — including the controller's reply
    // to our config-byte read. Run the whole handshake with IRQs off so
    // the replies land here and not in the scancode translator.
    uint64_t fl = irq_save_cli();

    // Enable aux device (mouse).
    kbc_wait_in(); outb(KBC_CMD, 0xA8);

    // Read controller config, set bit 1 (aux IRQ on), keep clock bits.
    // If the controller never answers, do NOT write a fabricated config
    // byte back (that could disable the keyboard clock) — leave the
    // mouse off and IRQ12 masked.
    kbc_wait_in(); outb(KBC_CMD, 0x20);
    uint8_t cfg = 0;
    if (mouse_read(&cfg) < 0) {
        irq_restore(fl);
        kprintf("[mouse] i8042 did not return its config byte; mouse disabled\n");
        return;
    }
    cfg |= 0x02;       // bit1 = aux IRQ
    cfg &= ~0x20;      // bit5 clear = aux clock enable
    kbc_wait_in(); outb(KBC_CMD, 0x60);
    kbc_wait_in(); outb(KBC_DATA, cfg);

    // Set defaults + enable streaming; each expects an 0xFA ACK.
    uint8_t ack = 0;
    mouse_write(0xF6);
    if (mouse_read(&ack) < 0 || ack != 0xFA) kprintf("[mouse] warn: no ACK for set-defaults\n");
    mouse_write(0xF4);
    if (mouse_read(&ack) < 0 || ack != 0xFA) kprintf("[mouse] warn: no ACK for enable\n");

    // Drain anything still queued (a late ACK) before re-enabling IRQs
    // so the keyboard handler doesn't see it as a keystroke.
    while (inb(KBC_STATUS) & KBC_OBF) (void)inb(KBC_DATA);
    irq_restore(fl);

    pic_unmask(12);
    // also unmask IRQ2 (cascade) so IRQ8..15 reach the CPU
    pic_unmask(2);

    kprintf("[mouse] enabled at %d,%d\n", g_mouse.x, g_mouse.y);
}

static int   pkt_idx = 0;
static uint8_t pkt[3];

void mouse_irq_handler(void) {
    uint8_t st = inb(KBC_STATUS);
    if (!(st & KBC_OBF) || !(st & KBC_AUX_DATA)) return;
    uint8_t b = inb(KBC_DATA);
    pkt[pkt_idx++] = b;

    // First byte must have bit 3 set (always-1) — resync if not.
    if (pkt_idx == 1 && !(b & 0x08)) { pkt_idx = 0; return; }

    if (pkt_idx < 3) return;
    pkt_idx = 0;

    int dx = (int)(int8_t)pkt[1];
    int dy = (int)(int8_t)pkt[2];
    // PS/2 sets bit 6/7 of byte 0 when the X/Y delta couldn't fit in a
    // signed 8-bit. Treating the saturated value as zero is the safe
    // option (we'd otherwise jerk the cursor by an arbitrary amount).
    if (pkt[0] & 0x40) dx = 0;
    if (pkt[0] & 0x80) dy = 0;

    // Clamp the deltas to a sane range BEFORE adding to the screen
    // coords. With bit-7 cleared dx/dy already fits in -128..127, so
    // this is more about future-proofing than fixing a current bug.
    if (dx < -128) dx = -128;
    if (dx >  127) dx =  127;
    if (dy < -128) dy = -128;
    if (dy >  127) dy =  127;

    int W = (int)gfx_w(), H = (int)gfx_h();
    int nx = g_mouse.x + dx;
    int ny = g_mouse.y - dy;          // PS/2 Y is inverted vs screen
    if (nx < 0)       nx = 0;
    if (ny < 0)       ny = 0;
    if (W > 0 && nx >= W) nx = W - 1;
    if (H > 0 && ny >= H) ny = H - 1;
    g_mouse.x = nx;
    g_mouse.y = ny;
    g_mouse.buttons = (uint8_t)(pkt[0] & 0x07);
    g_mouse.dirty = 1;
}
