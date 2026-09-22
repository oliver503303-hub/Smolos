// SmolOS keyboard codes — shared by the kernel and the user runtime.
#ifndef SMOLOS_KEYS_H
#define SMOLOS_KEYS_H

// Keyboard special key codes (returned by kbd_getc / kbd_poll).
#define KEY_BACKSPACE 0x08
#define KEY_ENTER     0x0A
#define KEY_ESC       0x1B
#define KEY_TAB       0x09
// Extended keys (synthesised from PS/2 0xE0-prefixed scancodes). Picked
// from the C0 control range so they round-trip as `char` and don't
// collide with ASCII printable characters.
#define KEY_UP        0x11
#define KEY_DOWN      0x12
#define KEY_LEFT      0x13
#define KEY_RIGHT     0x14
#define KEY_HOME      0x02
#define KEY_END       0x05
#define KEY_PGUP      0x10
#define KEY_PGDN      0x0F
#define KEY_DELETE    0x7F

#endif
