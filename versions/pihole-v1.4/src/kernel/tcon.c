// SmolOS — VGA text-mode console.
//
// Only used when stage2's text-mode fallback fired (BOOT_FLAG_TEXT_ONLY
// set in boot_info.flags). Writes 80x25 character cells directly into
// the BIOS text framebuffer at 0xB8000. Each cell is two bytes:
//   +0  ASCII character
//   +1  attribute  (low nibble = fg, high nibble = bg)
//
// The framebuffer address, dimensions, and pitch all come from the
// boot_info struct so that if a future stage2 emits a different text
// mode (e.g. 80x50) the kernel side picks it up automatically.

#include "kernel.h"
#include "io.h"

static volatile uint16_t *g_cells;
static uint32_t g_cols;
static uint32_t g_rows;
static uint32_t g_cur_x;
static uint32_t g_cur_y;
static uint8_t  g_attr = 0x0F;        // white on black

// VGA cursor I/O ports — set the hardware text caret to (g_cur_x, g_cur_y)
// so the user sees where the next character will appear.
static void update_hw_cursor(void) {
    uint16_t pos = (uint16_t)(g_cur_y * g_cols + g_cur_x);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(pos >> 8));
}

void tcon_init(boot_info_t *bi) {
    g_cells = (volatile uint16_t *)(uintptr_t)bi->fb_addr;
    g_cols  = bi->width  ? bi->width  : 80;
    g_rows  = bi->height ? bi->height : 25;
    g_cur_x = 0;
    g_cur_y = 0;
    tcon_clear();
}

void tcon_clear(void) {
    uint16_t blank = (uint16_t)' ' | ((uint16_t)g_attr << 8);
    for (uint32_t i = 0; i < g_cols * g_rows; i++) g_cells[i] = blank;
    g_cur_x = g_cur_y = 0;
    update_hw_cursor();
}

void tcon_set_attr(uint8_t attr) { g_attr = attr; }

static void scroll_one_line(void) {
    // Move every row up by one. Last row is wiped to blanks.
    for (uint32_t y = 1; y < g_rows; y++) {
        for (uint32_t x = 0; x < g_cols; x++) {
            g_cells[(y - 1) * g_cols + x] = g_cells[y * g_cols + x];
        }
    }
    uint16_t blank = (uint16_t)' ' | ((uint16_t)g_attr << 8);
    for (uint32_t x = 0; x < g_cols; x++) {
        g_cells[(g_rows - 1) * g_cols + x] = blank;
    }
    if (g_cur_y > 0) g_cur_y--;
}

void tcon_putc(char c) {
    if (!g_cells) return;
    if (c == '\n') {
        g_cur_x = 0;
        g_cur_y++;
    } else if (c == '\r') {
        g_cur_x = 0;
    } else if (c == '\b') {
        if (g_cur_x > 0) g_cur_x--;
        g_cells[g_cur_y * g_cols + g_cur_x] =
            (uint16_t)' ' | ((uint16_t)g_attr << 8);
    } else if (c == '\t') {
        // 4-column hard tab — matches the rest of the kernel.
        do { tcon_putc(' '); } while (g_cur_x % 4);
        return;
    } else {
        g_cells[g_cur_y * g_cols + g_cur_x] =
            (uint16_t)(uint8_t)c | ((uint16_t)g_attr << 8);
        g_cur_x++;
        if (g_cur_x >= g_cols) { g_cur_x = 0; g_cur_y++; }
    }
    while (g_cur_y >= g_rows) scroll_one_line();
    update_hw_cursor();
}

void tcon_puts(const char *s) {
    if (!s) return;
    while (*s) tcon_putc(*s++);
}
