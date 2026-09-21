// SmolOS - Music Box: a PC-speaker piano + canned tunes.
//
// One-octave on-screen keyboard mapped to the Z S X D C V G B H N J M
// row (same layout as a tracker). 1-9 plays canned songs.

#include "kernel.h"
#include "wm.h"

typedef struct {
    int      last_note;
    int      playing;
    uint64_t note_off_tick;   // PIT tick to silence a manual note (0 = idle)
} mb_state_t;

#define BASE_MIDI 60     // middle C

// asdfghjkl-style key -> semitone offset
static int key_to_semitone(char c) {
    switch (c) {
        case 'z': case 'Z': return 0;
        case 's': case 'S': return 1;
        case 'x': case 'X': return 2;
        case 'd': case 'D': return 3;
        case 'c': case 'C': return 4;
        case 'v': case 'V': return 5;
        case 'g': case 'G': return 6;
        case 'b': case 'B': return 7;
        case 'h': case 'H': return 8;
        case 'n': case 'N': return 9;
        case 'j': case 'J': return 10;
        case 'm': case 'M': return 11;
        case ',': return 12;
    }
    return -1;
}

// Tunes: zero-terminated arrays of (semitone, ms).
typedef struct { int8_t st; uint16_t ms; } note_t;

// "Twinkle twinkle"
static const note_t tune_twinkle[] = {
    {0,300},{0,300},{7,300},{7,300},{9,300},{9,300},{7,500},
    {5,300},{5,300},{4,300},{4,300},{2,300},{2,300},{0,500},
    {0,0}
};
// Major scale
static const note_t tune_scale[] = {
    {0,200},{2,200},{4,200},{5,200},{7,200},{9,200},{11,200},{12,200},
    {0,0}
};
// Boot fanfare
static const note_t tune_fanfare[] = {
    {0,120},{4,120},{7,120},{12,300},{7,120},{12,400},{0,0}
};
// Mario-ish opening
static const note_t tune_mario[] = {
    {7,120},{7,120},{0,120},{7,180},{12,360},
    {4,180},{0,180},{2,120},{4,180},{2,120},
    {0,0}
};
// "Yankee Doodle" intro
static const note_t tune_yankee[] = {
    {0,200},{0,200},{2,200},{4,200},{0,200},{4,200},{2,400},
    {0,200},{0,200},{2,200},{4,200},{0,400},{-1,400},
    {0,0}
};
// Ode to Joy
static const note_t tune_ode[] = {
    {4,250},{4,250},{5,250},{7,250},{7,250},{5,250},{4,250},{2,250},
    {0,250},{0,250},{2,250},{4,250},{4,375},{2,125},{2,500},
    {0,0}
};

static const note_t *tunes[] = {
    tune_twinkle, tune_scale, tune_fanfare, tune_mario, tune_yankee, tune_ode
};
static const char *tune_names[] = {
    "Twinkle", "C scale", "Fanfare", "Mario", "Yankee D.", "Ode to Joy"
};
#define TUNE_COUNT (sizeof(tunes) / sizeof(tunes[0]))

// Flag set by the play task so the UI can repaint.
static volatile int g_play_active = 0;
static const note_t *g_play_score = 0;

static void play_task(void *arg) {
    (void)arg;
    const note_t *p = g_play_score;
    if (p) {
        for (int i = 0; p[i].ms != 0; i++) {
            if (p[i].st < 0) {
                pcspk_off();
                task_sleep_ms(p[i].ms);
            } else {
                pcspk_beep(pcspk_note_hz(BASE_MIDI + p[i].st), p[i].ms);
                task_sleep_ms(40);
            }
        }
    }
    pcspk_off();
    g_play_active = 0;
    task_exit();
}

static void start_tune(const note_t *score) {
    if (g_play_active) return;
    // Claim the player here, not in the task: two quick key presses
    // would otherwise both get past the check and spawn two tasks.
    g_play_active = 1;
    g_play_score = score;
    if (!task_spawn_kernel("musicbox", play_task, 0)) g_play_active = 0;
}

// 12-key on-screen keyboard.
static const char white_labels[] = "ZXCVBNM";
static const int  white_st[]    = {0, 2, 4, 5, 7, 9, 11};
static const int  black_after[] = {1, 1, 0, 1, 1, 1, 0};   // black above white_n?
static const int  black_st[]    = {1, 3, -1, 6, 8, 10, -1};

static int mb_event(window_t *w, wm_msg_t *m) {
    mb_state_t *s = (mb_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);

            gfx_text(cx + 12, cy + 8,
                     "Music Box - PC speaker piano",
                     COL_BLACK, COL_LIGHT_GRAY, 2);

            gfx_text(cx + 12, cy + 36,
                     "Type Z S X D C V G B H N J M for one octave.",
                     COL_BLACK, COL_LIGHT_GRAY, 1);
            gfx_text(cx + 12, cy + 50,
                     "Press 1..6 to play canned songs.",
                     COL_BLACK, COL_LIGHT_GRAY, 1);

            // tune list
            for (size_t i = 0; i < TUNE_COUNT; i++) {
                char b[40];
                ksnprintf(b, sizeof(b), "%lu) %s", (unsigned long)(i + 1), tune_names[i]);
                gfx_text(cx + 12 + (i % 3) * 160, cy + 70 + (i / 3) * 14,
                         b, COL_BLUE, COL_LIGHT_GRAY, 1);
            }

            // status
            gfx_text(cx + 12, cy + ch - 20,
                     g_play_active ? "STATE: playing..."
                                   : "STATE: ready",
                     g_play_active ? COL_RED : COL_BLACK,
                     COL_LIGHT_GRAY, 1);
            if (s->last_note >= 0) {
                char b[40];
                ksnprintf(b, sizeof(b), "last note: midi %d",
                          BASE_MIDI + s->last_note);
                gfx_text(cx + cw - 180, cy + ch - 20,
                         b, COL_DARK_GRAY, COL_LIGHT_GRAY, 1);
            }

            // keyboard
            int kby = cy + 110;
            int kbh = ch - 110 - 30;
            int wkw = cw / 7;
            int wkh = kbh;
            for (int i = 0; i < 7; i++) {
                int x = cx + i * wkw;
                gfx_fill(x + 2, kby, wkw - 4, wkh, COL_WHITE);
                gfx_rect(x + 2, kby, wkw - 4, wkh, COL_BLACK);
                char lbl[2] = { white_labels[i], 0 };
                gfx_text(x + wkw / 2 - 4, kby + wkh - 18,
                         lbl, COL_DARK_GRAY, COL_WHITE, 2);
                if (s->last_note == white_st[i] && g_play_active) {
                    gfx_fill(x + 4, kby + 2, wkw - 8, wkh - 4, 0xCDE7FF);
                    gfx_text(x + wkw / 2 - 4, kby + wkh - 18,
                             lbl, COL_BLUE, 0xCDE7FF, 2);
                }
            }
            int bkw = wkw / 2;
            int bkh = (kbh * 6) / 10;
            for (int i = 0; i < 7; i++) {
                if (!black_after[i]) continue;
                int x = cx + (i + 1) * wkw - bkw / 2;
                gfx_fill(x, kby, bkw, bkh, COL_BLACK);
                if (s->last_note == black_st[i] && g_play_active) {
                    gfx_fill(x + 2, kby + 2, bkw - 4, bkh - 4, 0x1E40FF);
                }
            }
            return 0;
        }
        case WM_EVT_KEY: {
            char c = m->ch;
            if (c >= '1' && c <= '0' + (int)TUNE_COUNT) {
                start_tune(tunes[c - '1']);
                wm_invalidate(w);
                return 0;
            }
            int st = key_to_semitone(c);
            if (st >= 0) {
                s->last_note = st;
                // Non-blocking: start the tone now and let the 10 Hz
                // timer stop it, instead of stalling the desktop 180 ms.
                pcspk_on(pcspk_note_hz(BASE_MIDI + st));
                s->note_off_tick = pit_ticks() + 18;   // ~180 ms @ 100 Hz
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_TIMER:
            if (s->note_off_tick && pit_ticks() >= s->note_off_tick) {
                s->note_off_tick = 0;
                pcspk_off();
            }
            wm_invalidate(w);
            return 0;
        case WM_EVT_CLOSE:
            s->note_off_tick = 0;
            pcspk_off();
            kfree(s);
            return 0;
        default: return 0;
    }
}

void musicbox_launch(void) {
    mb_state_t *s = (mb_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    s->last_note = -1;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 560, h = 320;
    if (!wm_create("Music Box", (W - w) / 2, (H - h) / 2, w, h,
                   COL_LIGHT_GRAY, mb_event, s)) { kfree(s); return; }
}
