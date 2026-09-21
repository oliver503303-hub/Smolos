// SmolOS — "Welcome Tour" wizard. A multi-page introduction window
// with Back/Next/Skip buttons.

#include "kernel.h"
#include "wm.h"

#define MAX_PAGES 6

typedef struct {
    int page;
} tour_state_t;

typedef struct {
    const char *title;
    const char *body;
    color_t     accent;
} tour_page_t;

static const tour_page_t pages[MAX_PAGES] = {
    {"Welcome to SmolOS",
     "This is a tour of the system.\n"
     "Click Next to flip through the major features\n"
     "of your new operating system.\n"
     "\n"
     "Click Skip to close the wizard at any time.",
     COL_BLUE},
    {"The Desktop",
     "The green hills and blue sky behind this window are\n"
     "your desktop. Right-click it to get a context menu.\n"
     "Double-click any icon to launch the app.\n"
     "Drag any window's title bar to move it.",
     COL_XP_TITLE_A},
    {"The Start Menu",
     "Click the green start button at the bottom-left\n"
     "to open the Start menu. Pinned programs are on\n"
     "the left, places and settings on the right, and\n"
     "All Programs lists every app on the system.",
     COL_GREEN},
    {"Apps & Games",
     "SmolOS ships with Notepad, WordPad, Paint,\n"
     "Calculator, Explorer, Terminal, Command Prompt,\n"
     "Charmap, Volume Control, System Monitor,\n"
     "Minesweeper, Solitaire, Tetris, Snake, Pong,\n"
     "Reversi, Tic-Tac-Toe, Breakout, Memory Match,\n"
     "Maze, Game of Life, Image Viewer, and more.",
     COL_RED},
    {"Under the Hood",
     "SmolOS is a real 64-bit kernel:\n"
     "  - Stage1+Stage2 BIOS bootloader\n"
     "  - Long mode w/ identity-mapped 1 GiB\n"
     "  - GDT/TSS, IDT, PIC, PIT, IRQs\n"
     "  - Preemptive scheduler\n"
     "  - Per-process page tables, ring 3\n"
     "  - INT 0x80 syscalls, ramfs",
     COL_DARK_GRAY},
    {"Have Fun!",
     "That concludes the tour.\n"
     "\n"
     "Click Finish to start using SmolOS.\n"
     "If you get stuck, look in the Help item of\n"
     "the Start menu, or right-click anywhere.",
     COL_BLUE},
};

static int tour_event(window_t *w, wm_msg_t *m) {
    tour_state_t *s = (tour_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int btn_w = 80, btn_h = 26;
    int by = cy + ch - btn_h - 14;
    int back_x = cx + cw - btn_w * 3 - 28;
    int next_x = back_x + btn_w + 6;
    int skip_x = next_x + btn_w + 8;

    switch (m->type) {
        case WM_EVT_PAINT: {
            const tour_page_t *p = &pages[s->page];
            // banner
            gfx_gradient_h(cx, cy, cw, 60, p->accent, COL_LIGHT_GRAY);
            gfx_text(cx + 16, cy + 22, p->title, COL_WHITE, p->accent, 3);
            // body
            gfx_fill(cx, cy + 60, cw, ch - 60, w->bg);
            int y = cy + 80;
            const char *q = p->body;
            char line[80];
            int n = 0;
            while (*q) {
                if (*q == '\n' || n == (int)sizeof(line) - 1) {
                    line[n] = 0;
                    gfx_text(cx + 24, y, line, COL_BLACK, w->bg, 1);
                    y += 14; n = 0;
                    if (*q == '\n') { q++; continue; }
                }
                line[n++] = *q++;
            }
            if (n) { line[n] = 0; gfx_text(cx + 24, y, line, COL_BLACK, w->bg, 1); }
            // page indicator
            char ind[16];
            ksnprintf(ind, sizeof(ind), "%d / %d", s->page + 1, MAX_PAGES);
            gfx_text(cx + 12, by + 8, ind, COL_DARK_GRAY, w->bg, 1);
            // buttons
            wm_draw_button(back_x, by, btn_w, btn_h, "< Back", 0);
            wm_draw_button(next_x, by, btn_w,
                           btn_h,
                           s->page == MAX_PAGES - 1 ? "Finish" : "Next >", 0);
            wm_draw_button(skip_x, by, btn_w, btn_h, "Skip", 0);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN:
            if (m->y >= by && m->y < by + btn_h) {
                if (m->x >= back_x && m->x < back_x + btn_w) {
                    if (s->page > 0) s->page--;
                    wm_invalidate(w);
                } else if (m->x >= next_x && m->x < next_x + btn_w) {
                    if (s->page == MAX_PAGES - 1) wm_close(w);
                    else { s->page++; wm_invalidate(w); }
                } else if (m->x >= skip_x && m->x < skip_x + btn_w) {
                    wm_close(w);
                }
            }
            return 0;
        case WM_EVT_KEY:
            if (m->ch == KEY_ENTER) {
                if (s->page == MAX_PAGES - 1) wm_close(w);
                else { s->page++; wm_invalidate(w); }
            } else if (m->ch == KEY_ESC) wm_close(w);
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void tour_launch(void) {
    tour_state_t *s = (tour_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (!wm_create("Welcome to SmolOS",
              (W - 520) / 2, (H - 360) / 2,
              520, 360, COL_LIGHT_GRAY, tour_event, s)) kfree(s);   // 17th window: no slot
}
