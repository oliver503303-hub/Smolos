// SmolOS — generic message-box and single-line prompt dialogs
// implemented as ordinary windows. They're not actually modal — they
// just sit on top with focus until you click OK/Cancel.

#include "kernel.h"
#include "wm.h"

#define MSG_BODY_MAX 256

typedef struct {
    char body[MSG_BODY_MAX];
    int  ok_pressed;
} msgbox_state_t;

static int msgbox_event(window_t *w, wm_msg_t *m) {
    msgbox_state_t *s = (msgbox_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);

    int bw = 80, bh = 24;
    int bx = cx + cw - bw - 12;
    int by = cy + ch - bh - 12;

    switch (m->type) {
        case WM_EVT_PAINT: {
            // body text: split on \n and wrapped at word boundaries (v5.1)
            int cols = (cw - 24) / 8;
            if (cols > 79) cols = 79;
            int ty = cy + 12;
            const char *p = s->body;
            char line[80];
            while (*p && ty < by - 12) {
                int n = 0, brk = -1;
                const char *q = p;
                while (*q && *q != '\n' && n < cols) { if (*q == ' ') brk = n; line[n++] = *q++; }
                if (*q && *q != '\n' && brk > 0) { n = brk; q = p + brk + 1; }   // wrap at the last space
                line[n] = 0;
                gfx_text(cx + 12, ty, line, COL_BLACK, w->bg, 1);
                ty += 12;
                if (*q == '\n') q++;
                p = q;
            }

            // OK button
            wm_draw_button(bx, by, bw, bh, "OK", s->ok_pressed);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN:
            if (m->button != 1) return 0;       // right-click never gets an UP
            if (m->x >= bx && m->x < bx + bw && m->y >= by && m->y < by + bh) {
                s->ok_pressed = 1;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_UP:
            if (s->ok_pressed) {
                s->ok_pressed = 0;
                wm_close(w);
            }
            return 0;
        case WM_EVT_BLUR:
            s->ok_pressed = 0;
            return 0;
        case WM_EVT_KEY:
            if (m->ch == KEY_ENTER || m->ch == KEY_ESC) wm_close(w);
            return 0;
        case WM_EVT_CLOSE:
            kfree(s);
            return 0;
        default: return 0;
    }
}

void wm_msgbox(const char *title, const char *body) {
    msgbox_state_t *s = (msgbox_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int n = 0;
    while (body[n] && n < MSG_BODY_MAX - 1) { s->body[n] = body[n]; n++; }
    s->body[n] = 0;

    // v5.1: wider and taller for longer messages (wrapped at ~60 columns)
    int W = (int)gfx_w(), H = (int)gfx_h();
    int longest = 0, cur = 0, lines = 1;
    for (int i = 0; s->body[i]; i++) {
        if (s->body[i] == '\n') { lines++; cur = 0; continue; }
        if (++cur > longest) longest = cur;
    }
    int cols = longest < 42 ? 42 : longest > 60 ? 60 : longest;
    lines += longest > 60 ? (n / 60) + 1 : 0;
    int w = cols * 8 + 24 + 2 * WM_BORDER + 8, h = 90 + lines * 12;
    if (h > 300) h = 300;
    if (!wm_create(title, (W - w) / 2, (H - h) / 2, w, h,
                   COL_LIGHT_GRAY, msgbox_event, s))
        kfree(s);
}

// ---------- Prompt dialog ----------
typedef struct {
    char            label[80];
    char            text[64];
    int             cur;
    int             ok_pressed;
    int             cancel_pressed;
    wm_input_done_t done;
    void           *user;
    int             owner_check;    // user is an app state: verify it's still alive
    wm_handler_t    owner_handler;  // ...and still the same kind of app (kfree recycles addresses)
    int             masked;         // v5.1: password entry, shown as '*'
} prompt_state_t;

// Fire the completion callback unless the owning app window has been
// closed since the prompt opened (its state would be freed/dangling).
static void prompt_finish(prompt_state_t *s) {
    if (!s->done) return;
    if (s->owner_check) {
        window_t *o = wm_find_by_user(s->user);
        if (!o || o->on_event != s->owner_handler) {
            kprintf("[dialog] prompt owner closed; dropping result\n");
            return;
        }
    }
    s->done(s->text, s->user);
}

static int prompt_event(window_t *w, wm_msg_t *m) {
    prompt_state_t *s = (prompt_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int fld_x = cx + 12, fld_y = cy + 36;
    int fld_w = cw - 24, fld_h = 22;
    int bw = 70, bh = 24;
    int ok_x = cx + cw - bw * 2 - 18;
    int can_x = cx + cw - bw - 12;
    int by = cy + ch - bh - 10;

    switch (m->type) {
        case WM_EVT_PAINT:
            gfx_text(cx + 12, cy + 12, s->label, COL_BLACK, w->bg, 1);
            wm_draw_field(fld_x, fld_y, fld_w, fld_h);
            if (s->masked) {
                char stars[sizeof(s->text)];
                int k = 0;
                for (; s->text[k]; k++) stars[k] = '*';
                stars[k] = 0;
                gfx_text(fld_x + 6, fld_y + 6, stars, COL_BLACK, COL_WHITE, 1);
            } else {
                gfx_text(fld_x + 6, fld_y + 6, s->text, COL_BLACK, COL_WHITE, 1);
            }
            // caret
            int tx = fld_x + 6 + 8 * s->cur;
            gfx_vline(tx, fld_y + 4, fld_h - 8, COL_BLACK);
            wm_draw_button(ok_x,  by, bw, bh, "OK",     s->ok_pressed);
            wm_draw_button(can_x, by, bw, bh, "Cancel", s->cancel_pressed);
            return 0;
        case WM_EVT_KEY:
            if (m->ch == KEY_ENTER) {
                prompt_finish(s);
                wm_close(w);
            } else if (m->ch == KEY_ESC) {
                wm_close(w);
            } else if (m->ch == KEY_BACKSPACE) {
                if (s->cur > 0) { s->text[--s->cur] = 0; wm_invalidate(w); }
            } else if (m->ch >= 0x20 && m->ch <= 0x7E && s->cur < (int)sizeof(s->text) - 1) {
                s->text[s->cur++] = m->ch;
                s->text[s->cur] = 0;
                wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_DOWN:
            if (m->button != 1) return 0;
            if (m->x >= ok_x && m->x < ok_x + bw && m->y >= by && m->y < by + bh) {
                s->ok_pressed = 1; wm_invalidate(w);
            } else if (m->x >= can_x && m->x < can_x + bw && m->y >= by && m->y < by + bh) {
                s->cancel_pressed = 1; wm_invalidate(w);
            }
            return 0;
        case WM_EVT_MOUSE_UP:
            if (s->ok_pressed) {
                prompt_finish(s);
                wm_close(w);
            } else if (s->cancel_pressed) {
                wm_close(w);
            }
            return 0;
        case WM_EVT_BLUR:
            s->ok_pressed = s->cancel_pressed = 0;
            return 0;
        case WM_EVT_CLOSE:
            explicit_bzero(s->text, sizeof(s->text));    // may be a password
            kfree(s);
            return 0;
        default: return 0;
    }
}

static void prompt_open(const char *title, const char *prompt, const char *initial,
                        wm_input_done_t done, void *user, int masked) {
    prompt_state_t *s = (prompt_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int n = 0;
    while (prompt[n] && n < (int)sizeof(s->label) - 1) { s->label[n] = prompt[n]; n++; }
    s->label[n] = 0;
    if (initial) {
        int k = 0;
        while (initial[k] && k < (int)sizeof(s->text) - 1) { s->text[k] = initial[k]; k++; }
        s->text[k] = 0;
        s->cur = k;
    }
    s->done = done;
    s->masked = masked;
    s->user = user;
    // Every in-tree caller passes its own window state as `user`; only
    // guard when that is actually the case so a NULL/static user still
    // works.
    window_t *owner = user ? wm_find_by_user(user) : 0;
    s->owner_check   = owner != 0;
    s->owner_handler = owner ? owner->on_event : 0;

    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 380, h = 160;
    if (!wm_create(title, (W - w) / 2, (H - h) / 2, w, h,
                   COL_LIGHT_GRAY, prompt_event, s))
        kfree(s);
}

void wm_prompt(const char *title, const char *prompt,
               const char *initial, wm_input_done_t done, void *user) {
    prompt_open(title, prompt, initial, done, user, 0);
}
// v5.1: the same dialog for a password: the text shows as stars and is
// wiped when the dialog closes.
void wm_prompt_password(const char *title, const char *prompt, wm_input_done_t done, void *user) {
    prompt_open(title, prompt, 0, done, user, 1);
}

