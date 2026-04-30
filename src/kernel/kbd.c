// SmolOS PS/2 keyboard polling — scan codes -> ASCII.

#include "kernel.h"

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ __volatile__("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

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
static bool caps_lock = false;

// Blocking read; returns ASCII char (or one of KEY_* specials).
char kbd_getc(void) {
    for (;;) {
        // wait for output buffer full
        if (!(inb(KBD_STATUS) & 1)) {
            __asm__ __volatile__("pause");
            continue;
        }
        uint8_t sc = inb(KBD_DATA);

        // shift make/break
        if (sc == 0x2A || sc == 0x36) { shift_down = true;  continue; }
        if (sc == 0xAA || sc == 0xB6) { shift_down = false; continue; }
        // caps lock make
        if (sc == 0x3A) { caps_lock = !caps_lock; continue; }

        if (sc & 0x80) continue; // ignore other key releases

        char c = 0;
        bool letter = (sc >= 0x10 && sc <= 0x19) ||
                      (sc >= 0x1E && sc <= 0x26) ||
                      (sc >= 0x2C && sc <= 0x32);
        bool upper  = letter ? (shift_down ^ caps_lock) : shift_down;

        c = upper ? scancode_upper[sc] : scancode_lower[sc];
        if (c) return c;
    }
}

// Non-blocking peek: returns 0 if no key, otherwise consumes and returns ASCII.
char kbd_poll(void) {
    if (!(inb(KBD_STATUS) & 1)) return 0;
    return kbd_getc();
}
