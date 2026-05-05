// SmolOS - PC speaker driver. Uses PIT channel 2 to generate a square
// wave routed to the speaker amplifier via the keyboard controller's
// gate (port 0x61, bits 0 and 1).

#include "kernel.h"
#include "io.h"

#define PIT_CH2  0x42
#define PIT_CMD  0x43
#define KBC_CTL  0x61

void pcspk_on(uint32_t freq_hz) {
    if (freq_hz < 20)    freq_hz = 20;
    if (freq_hz > 20000) freq_hz = 20000;

    uint32_t div = 1193180 / freq_hz;

    outb(PIT_CMD, 0xB6);                        // ch2, lobyte/hibyte, square wave
    outb(PIT_CH2, (uint8_t)(div & 0xFF));
    outb(PIT_CH2, (uint8_t)((div >> 8) & 0xFF));

    uint8_t v = inb(KBC_CTL);
    if ((v & 3) != 3) outb(KBC_CTL, v | 3);     // gate + speaker on
}

void pcspk_off(void) {
    uint8_t v = inb(KBC_CTL);
    outb(KBC_CTL, v & 0xFC);
}

void pcspk_beep(uint32_t freq_hz, uint32_t ms) {
    pcspk_on(freq_hz);
    task_sleep_ms(ms);
    pcspk_off();
}

// Equal-tempered scale, A4 = 440 Hz. Index 0 = C0.
static const uint16_t note_freq[12 * 9] = {
      16,   17,   18,   19,   20,   21,   23,   24,   25,   27,   29,   30,
      32,   34,   36,   38,   41,   43,   46,   49,   51,   55,   58,   61,
      65,   69,   73,   77,   82,   87,   92,   97,  103,  110,  116,  123,
     130,  138,  146,  155,  164,  174,  184,  195,  207,  220,  233,  246,
     261,  277,  293,  311,  329,  349,  369,  391,  415,  440,  466,  493,
     523,  554,  587,  622,  659,  698,  739,  783,  830,  880,  932,  987,
    1046, 1108, 1174, 1244, 1318, 1396, 1479, 1567, 1661, 1760, 1864, 1975,
    2093, 2217, 2349, 2489, 2637, 2793, 2959, 3135, 3322, 3520, 3729, 3951,
    4186, 4434, 4698, 4978, 5274, 5587, 5919, 6271, 6644, 7040, 7458, 7902,
};

uint32_t pcspk_note_hz(int midi) {
    if (midi < 12) midi = 12;
    if (midi >= 12 + (int)(sizeof(note_freq) / sizeof(note_freq[0])))
        midi = 12 + (int)(sizeof(note_freq) / sizeof(note_freq[0])) - 1;
    return note_freq[midi - 12];
}

void pcspk_init(void) {
    pcspk_off();
    kprintf("[pcspk] PIT ch2 ready\n");
}
