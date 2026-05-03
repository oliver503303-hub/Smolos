// SmolOS — PS/2 keyboard driver.
//
// Two operating modes:
//   * Polled fallback (kbd_getc / kbd_poll) — used before IDT is up.
//   * IRQ-driven (kbd_irq_handler) — used after pic_unmask(1).
// Either mode pushes ASCII into a ring buffer; readers pull from there.

#include "kernel.h"
#include "io.h"

#define KBD_DATA   0x60
#define KBD_STATUS 0x64

static const char scancode_lower[128] = {
    0,    KEY_ESC, '1','2','3','4','5','6','7','8','9','0','-','=', KEY_BACKSPACE,
    '\t', 'q','w','e','r','t','y','u','i','o','p','[',']', KEY_ENTER,
    0,    'a','s','d','f','g','h','j','k','l',';','\'', '`',
    0,    '\\','z','x','c','v','b','n','m',',','.','/',
    0,    '*', 0,   ' ',
};

static const char scancode_upper[128] = {
    0,    KEY_ESC, '!','@','#','$','%','^','&','*','(',')','_','+', KEY_BACKSPACE,
    '\t', 'Q','W','E','R','T','Y','U','I','O','P','{','}', KEY_ENTER,
    0,    'A','S','D','F','G','H','J','K','L',':','"', '~',
    0,    '|','Z','X','C','V','B','N','M','<','>','?',
    0,    '*', 0,   ' ',
};

static bool shift_down = false;
static bool caps_lock  = false;
static bool ctrl_down  = false;

#define RBSZ 256
static volatile char     rb[RBSZ];
static volatile uint32_t rb_head = 0;
static volatile uint32_t rb_tail = 0;
static volatile bool     irq_mode = false;

void kbd_push(char c) {
    // Order matters: store the byte before bumping head so a reader
    // that observes the new head sees a valid byte. The compiler
    // barrier prevents the writes from being reordered.
    uint32_t next = (rb_head + 1) % RBSZ;
    if (next == rb_tail) return;        // drop on overflow
    rb[rb_head] = c;
    __asm__ __volatile__("" ::: "memory");
    rb_head = next;
}

static int rb_empty(void) { return rb_head == rb_tail; }
static char rb_pop(void) {
    // Mirror the producer-side barrier: read the byte before publishing
    // the new tail so a concurrent writer that observes the bumped tail
    // can't reuse the slot while we're still reading from it.
    char c = rb[rb_tail];
    __asm__ __volatile__("" ::: "memory");
    rb_tail = (rb_tail + 1) % RBSZ;
    return c;
}

// Track an in-flight 0xE0 prefix so the next byte is treated as an
// extended scancode (arrow keys, Home/End, Page Up/Down, etc.). Without
// this the press for an arrow key drops the modifier bit and lands on
// some unrelated low scancode.
static bool e0_prefix = false;

// Convert one scancode byte to ASCII (or 0). Updates modifier state.
static char translate(uint8_t sc) {
    if (sc == 0xE0) { e0_prefix = true; return 0; }
    if (e0_prefix) {
        bool release = (sc & 0x80) != 0;
        uint8_t base = sc & 0x7F;
        e0_prefix = false;
        if (release) return 0;
        // Map a handful of useful extended keys; everything else swallowed.
        switch (base) {
            case 0x48: return KEY_UP;
            case 0x50: return KEY_DOWN;
            case 0x4B: return KEY_LEFT;
            case 0x4D: return KEY_RIGHT;
            case 0x47: return KEY_HOME;
            case 0x4F: return KEY_END;
            case 0x49: return KEY_PGUP;
            case 0x51: return KEY_PGDN;
            case 0x53: return KEY_DELETE;
            default:   return 0;
        }
    }
    if (sc == 0x2A || sc == 0x36) { shift_down = true;  return 0; }
    if (sc == 0xAA || sc == 0xB6) { shift_down = false; return 0; }
    if (sc == 0x1D)               { ctrl_down  = true;  return 0; }
    if (sc == 0x9D)               { ctrl_down  = false; return 0; }
    if (sc == 0x3A)               { caps_lock  = !caps_lock; return 0; }
    if (sc & 0x80)                { return 0; }       // ignore other releases

    bool letter = (sc >= 0x10 && sc <= 0x19) ||
                  (sc >= 0x1E && sc <= 0x26) ||
                  (sc >= 0x2C && sc <= 0x32);
    bool upper  = letter ? (shift_down ^ caps_lock) : shift_down;
    char c = upper ? scancode_upper[sc] : scancode_lower[sc];

    // Ctrl+letter -> control char
    if (ctrl_down && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);
    if (ctrl_down && c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 1);
    return c;
}

void kbd_irq_handler(void) {
    if (!(inb(KBD_STATUS) & 1)) return;
    uint8_t sc = inb(KBD_DATA);
    char c = translate(sc);
    if (c) kbd_push(c);
}

void kbd_irq_install(void) {
    irq_mode = true;
    // drain any pending byte before unmasking
    while (inb(KBD_STATUS) & 1) (void)inb(KBD_DATA);
    pic_unmask(1);
}

// ----------------------------------------------------------------------
// Public read API. Works in both modes.
// ----------------------------------------------------------------------
char kbd_getc(void) {
    for (;;) {
        if (!rb_empty()) return rb_pop();
        if (!irq_mode) {
            // polled mode
            if (inb(KBD_STATUS) & 1) {
                uint8_t sc = inb(KBD_DATA);
                char c = translate(sc);
                if (c) return c;
            } else {
                __asm__ __volatile__("pause");
            }
        } else {
            __asm__ __volatile__("hlt");
        }
    }
}

char kbd_poll(void) {
    if (!rb_empty()) return rb_pop();
    if (!irq_mode) {
        if (!(inb(KBD_STATUS) & 1)) return 0;
        uint8_t sc = inb(KBD_DATA);
        return translate(sc);
    }
    return 0;
}
