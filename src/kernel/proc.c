// SmolOS — processes (v4.0).
//
// A process is a ring-3 program from the app pack (pak.c) running in
// its own address space (vmm.c) on its own kernel task (task.c). It
// talks to the kernel only through INT 0x80 (syscall.c) and to the
// desktop through windows the kernel creates on its behalf: each user
// window has a screen-sized 32-bit back-buffer that the kernel maps
// into the process (read/write) and blits into the window's content
// area when the window manager repaints. Input arrives as events in a
// per-process queue; the process blocks in SYS_EVENT_WAIT when it is
// empty.
//
// Lifetime: proc_spawn -> RUNNING -> (SYS_EXIT | fault | proc_kill) ->
// ZOMBIE -> reaped by the parent's SYS_WAIT, or by proc_reap() from the
// window-manager loop for processes the kernel launched (ppid 0) and
// for orphans. Reaping closes the windows, frees the back-buffers and
// the event queue, and destroys the address space. Nothing is freed
// while the process's task could still be running on it: a task marks
// itself ZOMBIE (task_exit) and the reaper runs on the WM task.
//
// Locking: the process table is touched from the WM task (proxy
// handlers, reaper), from process tasks (syscalls) and from the
// exception path. Short critical sections run under irq_save_cli();
// window-manager calls go through wm_lock()/wm_unlock().

#include "kernel.h"
#include "vfs.h"
#include "socket.h"
#include "wm.h"
#include "io.h"
#include "smolos/abi.h"
#include "users.h"

#define PROC_MAX     16
#define PROC_NAME    24
#define PROC_WINS    SMOL_MAX_WINDOWS_PER_PROC

enum { P_FREE = 0, P_RUNNING, P_ZOMBIE };

typedef struct {
    int       used;
    int       id;                 // window id handed to the process (slot index)
    window_t *w;
    uint32_t *fb;                 // kernel view (pmm_p2v of fb_pa), page-aligned
    uint64_t  fb_pa;
    uint64_t  fb_bytes;
    uint64_t  fb_frames;
    uint64_t  user_va;
    int       fb_w, fb_h;         // stride = screen width; fb_h rows allocated (window height, grows on resize)
    uint32_t  bg;
    uint64_t  close_req_tick;     // first X click; second one after 2 s kills
    struct proc *p;
} uwin_t;

struct proc {
    int          state;
    int          pid, ppid;
    char         name[PROC_NAME];
    uint64_t     pml4;
    task_t      *task;
    int          task_tid;        // v5.5: task's id at spawn (the slot is reused once the task is gone)
    uint64_t     brk, brk_start;
    uint64_t     frames;          // data frames mapped (for Task Manager)
    int          exit_code;
    int          killed;          // asynchronous kill requested; task is/will be a zombie
    int          in_call;         // v5.1: inside a system call that may hold a kernel lock
    int          kill_pending;    // v5.1: kill requested while in_call; done on the way out
    char         status[96];      // v5.1: SYS_SVC_STATUS text (daemons)
    smol_event_t *evq;
    int          eq_head, eq_tail, eq_count;
    uwin_t       win[PROC_WINS];
    uint64_t     start_tick;
    int          fds[SMOL_FD_MAX];   // v5.0: VFS handle per fd (-1 free); 0..2 reserved
    char         cwd[SMOL_PATH_MAX]; // canonical "/a/b"
    uint32_t     uid;                // v5.4: the user who started it (the task's uid is who it acts as)
    int          mm_busy;            // v5.6 Phase 6: mm_lock (its page tables) is taken ...
    task_t      *mm_owner;           // ... by this task (0 before the scheduler runs)
    int          mm_owner_id;        // (its id: a task's slot is reused)
};

static proc_t g_procs[PROC_MAX];
static int    g_next_pid = 1;

#define VMM_PTE_RW     0x002
#define VMM_PTE_US     0x004
#define VMM_PTE_SHARED (1ULL << 9)

// ----------------------------------------------------------------------
// Table helpers
// ----------------------------------------------------------------------
static proc_t *proc_by_pid(int pid) {
    if (pid <= 0) return 0;
    for (int i = 0; i < PROC_MAX; i++)
        if (g_procs[i].state != P_FREE && g_procs[i].pid == pid) return &g_procs[i];
    return 0;
}

proc_t *proc_current(void) {
    task_t *t = task_current();
    return t ? (proc_t *)task_get_proc(t) : 0;
}

int proc_pid(const proc_t *p)  { return p ? p->pid : 0; }
int proc_ppid(const proc_t *p) { return p ? p->ppid : 0; }
const char *proc_name(const proc_t *p) { return p ? p->name : "?"; }

int proc_count(void) {
    int n = 0;
    for (int i = 0; i < PROC_MAX; i++) if (g_procs[i].state != P_FREE) n++;
    return n;
}

int proc_info_at(int idx, proc_info_t *out) {
    int n = 0;
    for (int i = 0; i < PROC_MAX; i++) {
        proc_t *p = &g_procs[i];
        if (p->state == P_FREE) continue;
        if (n++ != idx) continue;
        out->pid = p->pid; out->ppid = p->ppid;
        strncpy(out->name, p->name, sizeof(out->name) - 1);
        out->name[sizeof(out->name) - 1] = 0;
        out->zombie = p->state == P_ZOMBIE;
        out->mem_kib = (uint32_t)((p->frames * PAGE_SIZE) >> 10);
        int wins = 0;
        for (int k = 0; k < PROC_WINS; k++) if (p->win[k].used) wins++;
        out->windows = wins;
        out->uptime_ticks = pit_ticks() - p->start_tick;
        out->uid = p->uid;
        return 1;
    }
    return 0;
}

// Which process (if any) owns this window? Used by Task Manager.
proc_t *proc_window_owner(const window_t *w) {
    if (!w || !w->used || w->on_event != uwin_event) return 0;
    uwin_t *u = (uwin_t *)w->user;
    return u ? u->p : 0;
}

// ----------------------------------------------------------------------
// v5.6 Phase 6: mm_lock. A process's page tables change only with its
// mm_lock taken, a task mutex (kernel code, core 0): in the program's own
// calls (brk, its windows), when the window manager grows a window buffer
// (uwin_grow: a task holding wm_lock may take it, never the other way
// round), when `cpu selftest` moves a page (srv_smp.c), and before the
// reaper destroys the address space. Its holder never blocks and never
// waits for memory (a kill takes a blocked program for one that holds no
// lock); if the holder died with it all the same (a fault in kernel code),
// the next task that wants it takes it over.
// ----------------------------------------------------------------------
static void mm_lock(proc_t *p) {
    task_t *me = task_current();
    for (;;) {
        uint64_t fl = irq_save_cli();
        task_t *o = p->mm_owner;
        int dead = p->mm_busy && o && (task_id(o) != p->mm_owner_id || task_is_dead(o));
        if (!p->mm_busy || dead) {
            p->mm_busy = 1;
            p->mm_owner = me;
            p->mm_owner_id = task_id(me);
            irq_restore(fl);
            if (dead) kprintf("[proc] '%s' pid=%d: the memory lock's holder ended with it: taken over\n", p->name, p->pid);
            return;
        }
        irq_restore(fl);
        sched_yield();
    }
}
static void mm_unlock(proc_t *p) {
    uint64_t fl = irq_save_cli();
    p->mm_busy = 0;
    p->mm_owner = 0;
    irq_restore(fl);
}

// ----------------------------------------------------------------------
// Event queue
// ----------------------------------------------------------------------
static void evq_push(proc_t *p, const smol_event_t *ev) {
    if (!p->evq || p->state != P_RUNNING) return;
    uint64_t fl = irq_save_cli();
    if (p->eq_count > 0) {
        // Coalesce bursts: a TIMER or MOUSE_MOVE for the same window
        // that is already the newest queued event is not queued twice.
        smol_event_t *last = &p->evq[(p->eq_tail + SMOL_EVQ_CAP - 1) % SMOL_EVQ_CAP];
        if ((ev->type == SMOL_EV_TIMER || ev->type == SMOL_EV_MOUSE_MOVE) &&
            last->type == ev->type && last->win == ev->win) {
            if (ev->type == SMOL_EV_MOUSE_MOVE) *last = *ev;
            irq_restore(fl);
            return;
        }
    }
    if (p->eq_count >= SMOL_EVQ_CAP) {
        // Full: drop the oldest TIMER if there is one, else the oldest.
        p->eq_head = (p->eq_head + 1) % SMOL_EVQ_CAP;
        p->eq_count--;
    }
    p->evq[p->eq_tail] = *ev;
    p->eq_tail = (p->eq_tail + 1) % SMOL_EVQ_CAP;
    p->eq_count++;
    irq_restore(fl);
    if (p->task && task_id(p->task) == p->task_tid) task_wake(p->task);   // (not a reused slot)
}

static void ev_fill_window(smol_event_t *ev, const uwin_t *u) {
    window_t *w = u->w;
    ev->win = u->id;
    if (!w) return;                                // rect stays 0: ignored by the runtime
    ev->wx = w->x; ev->wy = w->y; ev->ww = w->w; ev->wh = w->h;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    ev->cx = cx; ev->cy = cy; ev->cw = cw; ev->chh = ch;
}

// Called by the process's task (SYS_EVENT_WAIT). Returns 1 with an
// event, 0 if none and !block, -1 if the process is being killed.
int proc_event_wait(proc_t *p, smol_event_t *out, int block) {
    for (;;) {
        uint64_t fl = irq_save_cli();
        if (p->killed) { irq_restore(fl); return -1; }
        if (p->eq_count > 0) {
            *out = p->evq[p->eq_head];
            p->eq_head = (p->eq_head + 1) % SMOL_EVQ_CAP;
            p->eq_count--;
            irq_restore(fl);
            return 1;
        }
        if (!block) { irq_restore(fl); return 0; }
        task_block_current();          // marks BLOCKED; a wake flips it back
        irq_restore(fl);
        sched_yield();
    }
}

// ----------------------------------------------------------------------
// Windows — kernel side proxy. Runs on the WM task.
// ----------------------------------------------------------------------
int uwin_event(window_t *w, wm_msg_t *m) {
    uwin_t *u = (uwin_t *)w->user;
    if (!u || !u->p) return 0;                     // orphaned: let it close
    // wm_create() focuses the new window (a FOCUS callback) before
    // proc_win_create() has stored u->w; without this guard the event
    // was filled from a NULL window (garbage rect read from page 0).
    if (!u->w) return 0;
    proc_t *p = u->p;
    if (p->state != P_RUNNING || p->killed) return 0;

    switch (m->type) {
        case WM_EVT_PAINT: {
            int cx, cy, cw, ch;
            wm_get_content_rect(w, &cx, &cy, &cw, &ch);
            int bw = cw < u->fb_w ? cw : u->fb_w;
            int bh = ch < u->fb_h ? ch : u->fb_h;
            if (bw > 0 && bh > 0) gfx_blit32(cx, cy, bw, bh, u->fb, u->fb_w);
            if (cw > bw) gfx_fill(cx + bw, cy, cw - bw, ch, u->bg);
            if (ch > bh) gfx_fill(cx, cy + bh, bw, ch - bh, u->bg);
            return 0;
        }
        case WM_EVT_CLOSE: {
            uint64_t now = pit_ticks();
            if (u->close_req_tick && now - u->close_req_tick > 200) {
                // Second click on X after 2 s without a response: the
                // program is not responding; end it.
                kprintf("[proc] '%s' (pid %d) not responding to close — killing\n",
                        p->name, p->pid);
                proc_kill(p->pid);
                return 1;                          // the reaper closes it
            }
            if (!u->close_req_tick) u->close_req_tick = now;
            smol_event_t ev; memset(&ev, 0, sizeof(ev));
            ev.type = SMOL_EV_CLOSE; ev_fill_window(&ev, u);
            evq_push(p, &ev);
            return 1;                              // keep open until the process closes it
        }
        default: {
            smol_event_t ev; memset(&ev, 0, sizeof(ev));
            switch (m->type) {
                case WM_EVT_MOUSE_DOWN: ev.type = SMOL_EV_MOUSE_DOWN; break;
                case WM_EVT_MOUSE_UP:   ev.type = SMOL_EV_MOUSE_UP;   break;
                case WM_EVT_MOUSE_MOVE: ev.type = SMOL_EV_MOUSE_MOVE; break;
                case WM_EVT_KEY:        ev.type = SMOL_EV_KEY;        break;
                case WM_EVT_TIMER:      ev.type = SMOL_EV_TIMER;      break;
                case WM_EVT_FOCUS:      ev.type = SMOL_EV_FOCUS;      break;
                case WM_EVT_BLUR:       ev.type = SMOL_EV_BLUR;       break;
                default: return 0;
            }
            ev.x = m->x; ev.y = m->y; ev.button = m->button; ev.ch = (int32_t)(uint8_t)m->ch;
            ev_fill_window(&ev, u);
            evq_push(p, &ev);
            return 0;
        }
    }
}

// v5.6: the pages the process may still reach through another core's
// cached translations (it may be running there while the WM task changes
// its mapping) are freed only after those cores dropped them; if one did
// not answer, the pages are kept (a leak, logged) rather than reused.
static void uwin_release(proc_t *p, uint64_t pa, uint64_t frames) {
#ifdef SERVER_BUILD
    if (smp_tlb_shootdown(p->pml4) != 0) {
        kprintf("[proc] '%s' pid=%d: a core did not drop its old window mapping: %lu pages kept\n",
                p->name, p->pid, (unsigned long)frames);
        return;
    }
#endif
    pmm_free_contig(pa, frames);
}

// Grow the back-buffer to `rows` rows: a new run, the old rows copied,
// the process's mapping switched over, the old run freed. v5.6: the
// process may be running on another core meanwhile (the WM task is on
// core 0): it keeps drawing into the old run until its core drops the old
// mapping (uwin_release), which only loses what it drew in between (the
// PAINT event that follows redraws it). v5.6 Phase 6: all of it under
// the process's mm_lock; a window the program closed meanwhile is left
// alone. On failure the buffer stays as it is and the proxy paints the
// missing rows with the background.
static void uwin_grow(proc_t *p, uwin_t *u, int rows) {
    int H = (int)gfx_h();
    if (rows > H) rows = H;
    mm_lock(p);
    if (!u->used || !u->fb || rows <= u->fb_h) { mm_unlock(p); return; }   // (or closed meanwhile: uwin_free)
    uint64_t bytes = (uint64_t)u->fb_w * rows * 4;
    uint64_t frames = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t pa = pmm_alloc_contig_user(frames);
    if (!pa) { mm_unlock(p); return; }
    uint64_t old_pa = u->fb_pa, old_frames = u->fb_frames;
    uint32_t *nfb = (uint32_t *)pmm_p2v(pa);
    memcpy(nfb, u->fb, (size_t)u->fb_w * u->fb_h * 4);
    for (uint64_t i = (uint64_t)u->fb_w * u->fb_h; i < (uint64_t)u->fb_w * rows; i++) nfb[i] = u->bg;
    for (uint64_t off = 0; off < frames * PAGE_SIZE; off += PAGE_SIZE) {
        if (vmm_map(p->pml4, u->user_va + off, pa + off, VMM_PTE_RW | VMM_PTE_US | VMM_PTE_SHARED) < 0) {
            // Put the old pages back and give up.
            for (uint64_t o2 = 0; o2 < u->fb_bytes; o2 += PAGE_SIZE)
                vmm_map(p->pml4, u->user_va + o2, u->fb_pa + o2, VMM_PTE_RW | VMM_PTE_US | VMM_PTE_SHARED);
            for (uint64_t o2 = u->fb_bytes; o2 < off; o2 += PAGE_SIZE) vmm_unmap(p->pml4, u->user_va + o2);
            uwin_release(p, pa, frames);
            mm_unlock(p);
            return;
        }
    }
    u->fb = nfb; u->fb_pa = pa; u->fb_bytes = frames * PAGE_SIZE; u->fb_frames = frames; u->fb_h = rows;
    uwin_release(p, old_pa, old_frames);
    mm_unlock(p);
}

// The WM calls this when it resized a window (maximize / drag-resize)
// so the process repaints for the new content size.
void proc_window_resized(window_t *w) {
    proc_t *p = proc_window_owner(w);
    if (!p) return;
    uwin_t *u = (uwin_t *)w->user;
    {
        int cx, cy, cw, ch;
        wm_get_content_rect(w, &cx, &cy, &cw, &ch);
        if (ch > u->fb_h) uwin_grow(p, u, ch);
    }
    smol_event_t ev; memset(&ev, 0, sizeof(ev));
    ev.type = SMOL_EV_PAINT; ev_fill_window(&ev, u);
    evq_push(p, &ev);
}

// In the process's own call (on core 0: its core has dropped its
// translations), or once its task has stopped.
static void uwin_free(proc_t *p, uwin_t *u) {
    if (!u->used) return;
    uint64_t pa = 0, frames = 0;
    mm_lock(p);
    if (u->fb) {
        // Unmap from the process (frames are PTE_SHARED so the address
        // space teardown will not free them) and release the frames.
        for (uint64_t off = 0; off < u->fb_bytes; off += PAGE_SIZE)
            vmm_unmap(p->pml4, u->user_va + off);
        pa = u->fb_pa;
        frames = u->fb_frames;
    }
    memset(u, 0, sizeof(*u));
    mm_unlock(p);
    if (pa) pmm_free_contig(pa, frames);
}

// SYS_WIN_CREATE. Runs on the process task.
int proc_win_create(proc_t *p, smol_win_desc_t *d) {
#ifdef SERVER_BUILD
    // v5.6: the screen shows the status page, not a desktop: no windows
    // (the C library then writes a text program's output to the log)
    extern int srv_desktop_running(void);
    if (!srv_desktop_running()) return -1;
#endif
    int slot = -1;
    for (int i = 0; i < PROC_WINS; i++) if (!p->win[i].used) { slot = i; break; }
    if (slot < 0) return -1;
    uwin_t *u = &p->win[slot];
    int W = (int)gfx_w(), H = (int)gfx_h();
    if (W <= 0 || H <= 0) return -1;

    // v4.2: the back-buffer has the screen's stride but only as many
    // rows as the window is tall (it grows on resize/maximize), and comes
    // from the high zone first. Page-aligned frames straight from the
    // PMM: the block is mapped into the process, so it must start on a
    // page boundary (a kmalloc large block has its header in the first
    // page).
    int rows = d->h;
    if (rows < 1) rows = 1;
    if (rows > H) rows = H;
    uint64_t bytes = (uint64_t)W * rows * 4;
    uint64_t frames = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if ((uint64_t)W * H * 4 > SMOL_USER_SHM_SLOT) return -1;
    uint64_t pa = pmm_alloc_contig_user(frames);
    if (!pa) return -1;
    uint32_t *fb = (uint32_t *)pmm_p2v(pa);
    uint64_t va = SMOL_USER_SHM_BASE + (uint64_t)slot * SMOL_USER_SHM_SLOT;
    mm_lock(p);
    for (uint64_t off = 0; off < frames * PAGE_SIZE; off += PAGE_SIZE) {
        if (vmm_map(p->pml4, va + off, pa + off, VMM_PTE_RW | VMM_PTE_US | VMM_PTE_SHARED) < 0) {
            for (uint64_t o2 = 0; o2 < off; o2 += PAGE_SIZE) vmm_unmap(p->pml4, va + o2);
            mm_unlock(p);
            pmm_free_contig(pa, frames);
            return -1;
        }
    }
    mm_unlock(p);
    // Pre-fill with the background so an app that paints lazily still
    // shows something sane.
    for (uint64_t i = 0; i < (uint64_t)W * rows; i++) fb[i] = d->bg;

    d->title[sizeof(d->title) - 1] = 0;
    int x = d->x, y = d->y;
    if (x < 0) x = (W - d->w) / 2;
    if (y < 0) y = (H - d->h) / 2 - 20;

    u->used = 1; u->id = slot; u->p = p; u->fb = fb; u->fb_pa = pa; u->fb_bytes = frames * PAGE_SIZE; u->fb_frames = frames;
    u->user_va = va; u->fb_w = W; u->fb_h = rows; u->bg = d->bg;

    wm_lock();
    window_t *w = wm_create(d->title, x, y, d->w, d->h, d->bg, uwin_event, u);
    if (w) {
        if (d->min_w > 0) w->min_w = d->min_w;
        if (d->min_h > 0) w->min_h = d->min_h;
        u->w = w;
        int cx, cy, cw, ch;
        wm_get_content_rect(w, &cx, &cy, &cw, &ch);
        d->cx = cx; d->cy = cy; d->cw = cw; d->chh = ch;
    }
    wm_unlock();
    if (!w) { uwin_free(p, u); return -1; }

    d->fb_va = va; d->fb_w = W; d->fb_h = rows;
    d->screen_w = W; d->screen_h = H; d->id = slot;
    return slot;
}

int proc_win_close(proc_t *p, int id) {
    if (id < 0 || id >= PROC_WINS || !p->win[id].used) return -1;
    uwin_t *u = &p->win[id];
    wm_lock();
    if (u->w && u->w->used && u->w->user == u) {
        u->p = 0;                                  // proxy lets the close through
        wm_close(u->w);
    }
    wm_unlock();
    uwin_free(p, u);
    return 0;
}

int proc_win_flush(proc_t *p, int id) {
    if (id < 0 || id >= PROC_WINS || !p->win[id].used) return -1;
    uwin_t *u = &p->win[id];
    // Sets the window's dirty flag and the WM's global one from this
    // (process) task; wm_redraw() clears both before it draws, so a
    // flush that lands mid-repaint is picked up by the next one.
    if (u->w && u->w->used) wm_invalidate(u->w);
    return 0;
}

int proc_win_title(proc_t *p, int id, const char *title) {
    if (id < 0 || id >= PROC_WINS || !p->win[id].used) return -1;
    uwin_t *u = &p->win[id];
    if (!u->w || !u->w->used) return -1;
    wm_lock();
    strncpy(u->w->title, title, WM_TITLE_LEN - 1);
    u->w->title[WM_TITLE_LEN - 1] = 0;
    wm_invalidate(u->w);
    wm_unlock();
    return 0;
}

// Prompt dialogs: the kernel dialog calls back on the WM task; we turn
// that into an event for the process.
typedef struct { int pid; int token; } prompt_ctx_t;

static void prompt_done_cb(const char *text, void *user) {
    prompt_ctx_t *c = (prompt_ctx_t *)user;
    proc_t *p = proc_by_pid(c->pid);
    if (p && p->state == P_RUNNING) {
        smol_event_t ev; memset(&ev, 0, sizeof(ev));
        ev.type = SMOL_EV_PROMPT_DONE; ev.win = -1; ev.token = c->token;
        strncpy(ev.text, text ? text : "", sizeof(ev.text) - 1);
        evq_push(p, &ev);
    }
    kfree(c);
}

int proc_prompt(proc_t *p, const char *title, const char *label, const char *initial, int token) {
#ifdef SERVER_BUILD
    extern int srv_desktop_running(void);
    if (!srv_desktop_running()) return -1;             // v5.6: nobody could answer it
#endif
    prompt_ctx_t *c = (prompt_ctx_t *)kmalloc(sizeof(*c));
    if (!c) return -1;
    c->pid = p->pid; c->token = token;
    wm_lock();
    wm_prompt(title, label, initial, prompt_done_cb, c);
    wm_unlock();
    return 0;
}

int proc_msgbox(const char *title, const char *body) {
#ifdef SERVER_BUILD
    extern int srv_desktop_running(void);
    if (!srv_desktop_running()) {
        // v5.6: no desktop to show it on: the log gets it
        proc_t *p = proc_current();
        kprintf("[proc] '%s' shows a message: %s: %s\n", p ? p->name : "?", title, body);
        return 0;
    }
#endif
    wm_lock();
    wm_msgbox(title, body);
    wm_unlock();
    return 0;
}

// ----------------------------------------------------------------------
// Memory
// ----------------------------------------------------------------------
static int map_zeroed_pages(proc_t *p, uint64_t va, uint64_t bytes) {
    for (uint64_t off = 0; off < bytes; off += PAGE_SIZE) {
        if (vmm_lookup(p->pml4, va + off)) continue;   // already mapped (overlapping segments)
        uint64_t pa = pmm_alloc_frame_user();          // zeroed; high zone first
        if (!pa) return -1;
        if (vmm_map(p->pml4, va + off, pa, VMM_PTE_RW | VMM_PTE_US) < 0) { pmm_free_frame(pa); return -1; }
        p->frames++;
    }
    return 0;
}

// SYS_BRK: grow (never shrink below the image) the heap. Returns the
// current break; on failure the old one.
uint64_t proc_brk(proc_t *p, uint64_t new_brk) {
    if (new_brk == 0) return p->brk;
    if (new_brk < p->brk_start) return p->brk;
    if (new_brk > SMOL_USER_HEAP_MAX) return p->brk;
    uint64_t old_end = (p->brk + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t new_end = (new_brk + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    mm_lock(p);
    if (new_end > old_end) {
        if (map_zeroed_pages(p, old_end, new_end - old_end) < 0) { mm_unlock(p); return p->brk; }
    } else if (new_end < old_end) {
        for (uint64_t va = new_end; va < old_end; va += PAGE_SIZE) {
            uint64_t pte = vmm_unmap(p->pml4, va);
            if (pte & 1) { pmm_free_frame(pte & 0x000FFFFFFFFFF000ULL); p->frames--; }
        }
    }
    p->brk = new_brk;
    mm_unlock(p);
    return p->brk;
}

// ----------------------------------------------------------------------
// ELF64 loader
// ----------------------------------------------------------------------
typedef struct {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} elf64_ehdr_t;

typedef struct {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} elf64_phdr_t;

#define PT_LOAD 1

static const char *elf_load(proc_t *p, const uint8_t *img, uint32_t size, uint64_t *entry_out) {
    if (size < sizeof(elf64_ehdr_t)) return "file too small";
    elf64_ehdr_t eh; memcpy(&eh, img, sizeof(eh));
    if (eh.ident[0] != 0x7F || eh.ident[1] != 'E' || eh.ident[2] != 'L' || eh.ident[3] != 'F')
        return "not an ELF file";
    if (eh.ident[4] != 2 || eh.ident[5] != 1) return "not ELF64 little-endian";
    if (eh.machine != 0x3E) return "not x86-64";
    if (eh.type != 2) return "not an executable (ET_EXEC)";
    if (eh.phentsize != sizeof(elf64_phdr_t) || eh.phnum == 0 || eh.phnum > 16) return "bad program headers";
    if (eh.phoff > size || eh.phoff + (uint64_t)eh.phnum * sizeof(elf64_phdr_t) > size) return "program headers out of file";
    if (!vmm_user_va_ok(eh.entry)) return "entry point outside user space";

    uint64_t max_end = SMOL_USER_BASE;
    for (int i = 0; i < eh.phnum; i++) {
        elf64_phdr_t ph; memcpy(&ph, img + eh.phoff + (uint64_t)i * sizeof(ph), sizeof(ph));
        if (ph.type != PT_LOAD) continue;
        if (ph.memsz == 0) continue;
        if (ph.filesz > ph.memsz) return "segment filesz > memsz";
        if (ph.offset > size || ph.offset + ph.filesz > size) return "segment outside file";
        if (ph.vaddr < SMOL_USER_BASE || ph.vaddr + ph.memsz > SMOL_USER_HEAP_MAX ||
            ph.vaddr + ph.memsz < ph.vaddr) return "segment outside the program window";
        uint64_t start = ph.vaddr & ~(uint64_t)(PAGE_SIZE - 1);
        uint64_t end   = (ph.vaddr + ph.memsz + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
        if (map_zeroed_pages(p, start, end - start) < 0) return "out of memory";
        // Copy through the physmap, page by page.
        for (uint64_t off = 0; off < ph.filesz; ) {
            uint64_t va = ph.vaddr + off;
            uint64_t pa = vmm_lookup(p->pml4, va);
            if (!pa) return "internal: page vanished";
            uint64_t chunk = PAGE_SIZE - (va & (PAGE_SIZE - 1));
            if (chunk > ph.filesz - off) chunk = ph.filesz - off;
            memcpy(pmm_p2v(pa), img + ph.offset + off, chunk);
            off += chunk;
        }
        if (end > max_end) max_end = end;
    }
    p->brk_start = p->brk = max_end;
    *entry_out = eh.entry;
    return 0;
}

// ----------------------------------------------------------------------
// Spawn
// ----------------------------------------------------------------------
#ifdef SERVER_BUILD
static inline uint64_t spawn_tsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
#endif

static void proc_free_slot(proc_t *p) {
    if (p->evq) kfree(p->evq);
    for (int i = 0; i < SMOL_FD_MAX; i++) if (p->fds[i] >= 0) {
        if (p->fds[i] >= SOCK_FD_BASE) sock_close(p->fds[i] - SOCK_FD_BASE); else vfs_close(p->fds[i]);
        p->fds[i] = -1;
    }
    if (p->pml4) {
        mm_lock(p);                                 // (`cpu selftest` may be moving one of its pages)
        vmm_destroy_address_space(p->pml4);
        p->pml4 = 0;
        mm_unlock(p);
    }
    memset(p, 0, sizeof(*p));
}

// v5.4: a program always runs as some user. proc_spawn() (SYS_SPAWN: a
// program starting another) gives the child the caller's user and
// working folder; the desktop, the Terminal and the network services say
// explicitly who and where with proc_spawn_as().
int proc_spawn(const char *exe, const char *arg, int ppid) {
    proc_t *par = proc_by_pid(ppid);
    return proc_spawn_as(exe, arg, ppid, cred_current(), par && par->cwd[0] ? par->cwd : "/");
}

int proc_spawn_as(const char *exe, const char *arg, int ppid, uint32_t uid, const char *cwd) {
#ifdef SERVER_BUILD
    uint64_t t0 = spawn_tsc();                          // v5.6 Phase 6: how long a start takes
#endif
    const uint8_t *img; uint32_t size;
    if (pak_find(exe, &img, &size) < 0) {
        kprintf("[proc] spawn '%s': not in the app pack\n", exe);
        return -1;
    }
    proc_t *p = 0;
    uint64_t fl = irq_save_cli();
    for (int i = 0; i < PROC_MAX; i++) if (g_procs[i].state == P_FREE) { p = &g_procs[i]; break; }
    if (p) { memset(p, 0, sizeof(*p)); p->state = P_RUNNING; p->pid = g_next_pid++; }
    irq_restore(fl);
    if (!p) { kprintf("[proc] spawn '%s': process table full\n", exe); return -1; }

    p->ppid = ppid;
    p->uid = uid;
    strncpy(p->name, exe, PROC_NAME - 1);
    p->start_tick = pit_ticks();
    for (int i = 0; i < SMOL_FD_MAX; i++) p->fds[i] = -1;
    strncpy(p->cwd, cwd && cwd[0] == '/' ? cwd : "/", SMOL_PATH_MAX - 1);
    p->cwd[SMOL_PATH_MAX - 1] = 0;
    p->evq = (smol_event_t *)kzalloc(sizeof(smol_event_t) * SMOL_EVQ_CAP);
    p->pml4 = vmm_new_address_space();
    if (!p->evq || !p->pml4) { proc_free_slot(p); return -1; }

    uint64_t entry;
    const char *err = elf_load(p, img, size, &entry);
    if (err) {
        kprintf("[proc] spawn '%s': %s\n", exe, err);
        proc_free_slot(p);
        return -1;
    }
    // Stack: SMOL_USER_STACK_SIZE below the top, guard page left unmapped.
    uint64_t stack_lo = SMOL_USER_STACK_TOP - SMOL_USER_STACK_SIZE;
    if (map_zeroed_pages(p, stack_lo, SMOL_USER_STACK_SIZE) < 0) { proc_free_slot(p); return -1; }
    // The argument string lives at the top of the stack; RDI points at it.
    uint64_t argva = SMOL_USER_STACK_TOP - 512;
    uint64_t argpa = vmm_lookup(p->pml4, argva);
    // v5.6: through pmm_p2v: the stack frame may lie above 1 GiB (the
    // high zone, on a machine with more RAM), and the caller may be a
    // process (`run` over SSH or the web admin's Terminal), whose own
    // memory is what its low addresses map to
    char *argp = (char *)pmm_p2v(argpa);
    strncpy(argp, arg ? arg : "", 255);
    argp[255] = 0;
    strncpy(argp + 256, exe, 255);
    argp[511] = 0;
    uint64_t rsp = (argva - 64) & ~0xFULL;

    char tname[TASK_NAME_MAX];
    ksnprintf(tname, sizeof(tname), "p:%s", exe);
    // v5.4: the task's user is set before it can run (task_spawn_user);
    // v5.6: so is its process, and it runs only once all of this is done
    p->task = task_spawn_user(tname, entry, p->pml4, rsp, argva, argva + 256, uid, p);
    if (!p->task) { proc_free_slot(p); return -1; }
    p->task_tid = task_id(p->task);
    char took[32] = "";
#ifdef SERVER_BUILD
    // v5.6 Phase 6: the time it took on core 0 (tools/bench_srv.py: spawn_ms)
    if (smp_tsc_khz()) ksnprintf(took, sizeof(took), " in %lu us", (unsigned long)smp_tsc_us(spawn_tsc() - t0));
#endif
    kprintf("[proc] spawned '%s' pid=%d ppid=%d uid=%u entry=%p brk=%p frames=%lu%s\n",
            p->name, p->pid, p->ppid, (unsigned)uid, (void *)entry, (void *)p->brk, (unsigned long)p->frames, took);
    int pid = p->pid;
    // v5.6 Phase 3: programs run on the cores other than core 0 (the
    // kernel's); their system calls come to core 0 and go back (isr.c)
    int home = sched_place_program(p->name);        // v5.6 Phase 5: by its role or pin (srv_cpu.c)
    task_set_home(p->task, home);
#ifdef SERVER_BUILD
    extern int cpu_is_pinned(const char *name);
    if (home && cpu_is_pinned(p->name)) task_set_pinned(p->task, 1);
#endif
    if (home) kprintf("[proc] '%s' pid=%d: home core %d\n", p->name, pid, home);
    task_wake(p->task);
    return pid;
}

// ----------------------------------------------------------------------
// Exit / kill / wait / reap
// ----------------------------------------------------------------------
static void proc_notify_parent(proc_t *p) {
    proc_t *par = proc_by_pid(p->ppid);
    if (!par || par->state != P_RUNNING) return;
    smol_event_t ev; memset(&ev, 0, sizeof(ev));
    ev.type = SMOL_EV_CHILD_EXIT; ev.win = -1; ev.x = p->pid; ev.y = p->exit_code;
    evq_push(par, &ev);
    if (par->task) task_wake(par->task);           // a SYS_WAIT sleeper
}

// Current process ends (SYS_EXIT or a fault on its task). Never returns.
void proc_exit(int code) {
    proc_t *p = proc_current();
    if (!p) task_exit();
    uint64_t fl = irq_save_cli();
    p->exit_code = code;
    p->state = P_ZOMBIE;
    irq_restore(fl);
    kprintf("[proc] '%s' pid=%d exited (%d)\n", p->name, p->pid, code);
    proc_notify_parent(p);
    task_exit();
}

// Asynchronous kill from another task (Task Manager, SYS_KILL, the
// not-responding close, a network service being switched off). The
// victim's task is made a zombie; the reaper finishes the job.
//
// v5.1: a task can only be dropped at a point where it holds no kernel
// lock. Before, a process killed while its system call was in the
// middle of a file-system or window-manager operation left that lock
// taken for good (every later file access hung). Now a process that is
// inside such a call is only marked: the call finishes and the process
// ends on its way back to user mode (proc_call_end), or the reaper ends
// it once it blocks. A process in user mode, parked in a blocking call
// (every task_block_current() site holds no lock), or in one of the
// calls syscall.c marks interruptible is ended at once.
static void kill_now(proc_t *p) {
    p->killed = 1;
    p->exit_code = -9;
    p->state = P_ZOMBIE;
    if (p->task) task_kill_other(p->task);
}
static int kill_safe(proc_t *p) { return !p->in_call || task_is_blocked(p->task); }

// v5.6: said (and the parent told) before interrupts are on again: the
// victim may already have ended on its own core, and the reaper (a core-0
// task) could otherwise free its slot in between (the log then said
// "'' pid=0 killed").
int proc_kill(int pid) {
    proc_t *p = proc_by_pid(pid);
    if (!p || p->state != P_RUNNING) return -1;
    uint64_t fl = irq_save_cli();
    if (p == proc_current() || !kill_safe(p)) {
        p->kill_pending = 1;
        kprintf("[proc] '%s' pid=%d will end when its system call returns\n", p->name, p->pid);
        irq_restore(fl);
        return 0;
    }
    kill_now(p);
    kprintf("[proc] '%s' pid=%d killed\n", p->name, p->pid);
    proc_notify_parent(p);
    irq_restore(fl);
    return 0;
}

// v5.4: the checked kill for SYS_KILL, the Terminal and Task Manager:
// your own programs, or any as an Administrator. 0 ok, -1 no such
// program, -2 not allowed.
int proc_kill_by(uint32_t who, int pid) {
    proc_t *p = proc_by_pid(pid);
    if (!p || p->state != P_RUNNING) return -1;
    if (who != 0 && p->uid != who && !users_is_admin(who)) return -2;
    return proc_kill(pid);
}
// v5.4: Log Off ends every program the user started. Returns how many
// are still running (the caller waits for the reaper).
int proc_kill_user(uint32_t uid) {
    int left = 0;
    for (int i = 0; i < PROC_MAX; i++) {
        proc_t *p = &g_procs[i];
        if (p->state == P_FREE || p->uid != uid) continue;
        left++;
        if (p->state == P_RUNNING && !p->kill_pending) proc_kill(p->pid);
    }
    return left;
}
uint32_t proc_uid(const proc_t *p) { return p ? p->uid : 0; }

void proc_call_begin(proc_t *p, int interruptible) { if (p) p->in_call = !interruptible; }
void proc_call_end(proc_t *p) {
    if (!p) return;
    p->in_call = 0;
    if (p->kill_pending) {
#ifdef SERVER_BUILD
        if (cpu_id() != 0) task_hop(0);     // v5.6 Phase 4: a socket call ends on the network's core; the end is core 0's
#endif
        proc_exit(-9);
    }
}

// v5.6 Phase 5: the programs of that name go to core `core` (a pin, at
// once: srv_cpu.c); how many
int proc_rehome_by_name(const char *name, int core, int pinned) {
    int n = 0;
    for (int i = 0; i < PROC_MAX; i++)
        if (g_procs[i].state == P_RUNNING && g_procs[i].task && !strcmp(g_procs[i].name, name)) {
            task_set_pinned(g_procs[i].task, pinned);
            task_rehome(g_procs[i].task, core);
            kprintf("[proc] '%s' pid=%d: home core %d\n", g_procs[i].name, g_procs[i].pid, core);
            n++;
        }
    return n;
}
// v5.6 Phase 5: the running programs and their home cores, for `cpu programs`
int proc_homes(int *pids, const char **names, int *homes, int max) {
    int n = 0;
    for (int i = 0; i < PROC_MAX && n < max; i++)
        if (g_procs[i].state == P_RUNNING && g_procs[i].task) {
            pids[n] = g_procs[i].pid; names[n] = g_procs[i].name; homes[n] = task_home(g_procs[i].task); n++;
        }
    return n;
}

// v5.1: helpers for services.c (daemons are found by program name)
int proc_find(const char *name) {
    for (int i = 0; i < PROC_MAX; i++)
        if (g_procs[i].state == P_RUNNING && !g_procs[i].kill_pending && !strcmp(g_procs[i].name, name)) return g_procs[i].pid;
    return 0;
}
void proc_set_status(proc_t *p, const char *text) {
    if (!p) return;
    uint64_t fl = irq_save_cli();
    strncpy(p->status, text, sizeof(p->status) - 1); p->status[sizeof(p->status) - 1] = 0;
    irq_restore(fl);
}
int proc_status(int pid, char *out, int cap) {
    proc_t *p = proc_by_pid(pid);
    if (!p || p->state != P_RUNNING || cap <= 0) return -1;
    uint64_t fl = irq_save_cli();
    strncpy(out, p->status, (size_t)cap - 1); out[cap - 1] = 0;
    irq_restore(fl);
    return 0;
}
int proc_alive(int pid) { proc_t *p = proc_by_pid(pid); return p && p->state == P_RUNNING && !p->kill_pending; }

// Tear down a zombie whose task has stopped. Runs on the WM task (the
// reaper) or on the parent's task (SYS_WAIT); both hold no WM lock.
static void proc_reap_one(proc_t *p) {
    wm_lock();
    for (int i = 0; i < PROC_WINS; i++) {
        uwin_t *u = &p->win[i];
        if (!u->used) continue;
        if (u->w && u->w->used && u->w->user == u) { u->p = 0; wm_close(u->w); }
    }
    wm_unlock();
    for (int i = 0; i < PROC_WINS; i++) uwin_free(p, &p->win[i]);
    // Orphan the children.
    for (int i = 0; i < PROC_MAX; i++)
        if (g_procs[i].state != P_FREE && g_procs[i].ppid == p->pid) g_procs[i].ppid = 0;
    kprintf("[proc] reaped '%s' pid=%d\n", p->name, p->pid);
    proc_free_slot(p);
}

// v5.5: a dead task's slot goes back to the scheduler at its next pass and
// the next spawn may take it: a restart (kill, then spawn) could give the
// new program the old one's slot, and then the old process never looked
// stopped, was never reaped, and kept its sockets (its port) for good.
// The task is gone when its slot holds another task.
static int proc_task_stopped(proc_t *p) {
    return !p->task || task_is_dead(p->task) || task_id(p->task) != p->task_tid;
}

// SYS_WAIT: block until a child exits, reap it, return its pid.
int proc_wait(proc_t *parent, int pid, int *status) {
    for (;;) {
        proc_t *z = 0;
        int have_child = 0, stopping = 0;
        uint64_t fl = irq_save_cli();
        for (int i = 0; i < PROC_MAX; i++) {
            proc_t *c = &g_procs[i];
            if (c->state == P_FREE || c->ppid != parent->pid) continue;
            if (pid > 0 && c->pid != pid) continue;
            have_child = 1;
            if (c->state == P_ZOMBIE && proc_task_stopped(c)) { z = c; break; }
            if (c->state == P_ZOMBIE) stopping = 1;   // ended, its task not yet off its core
        }
        if (!have_child) { irq_restore(fl); return -1; }
        if (z) {
            irq_restore(fl);
            int code = z->exit_code, cpid = z->pid;
            proc_reap_one(z);
            if (status) *status = code;
            return cpid;
        }
        if (parent->killed) { irq_restore(fl); return -1; }
        if (stopping) {
            // v5.6: a child killed while it ran on another core stops there
            // at that core's next interrupt, after the notify that woke us:
            // nothing will wake us again, so look again in a tick
            irq_restore(fl);
            task_nap_ms(10);
            continue;
        }
        task_block_current();
        irq_restore(fl);
        sched_yield();
    }
}

// v5.5: the process slot is in use (running, or a zombie not reaped yet)
int proc_exists(int pid) { return proc_by_pid(pid) != 0; }
int proc_current_pid(void) { proc_t *p = proc_current(); return p ? p->pid : 0; }

// Called from the WM loop (and, v5.5, the Server edition's screen task and
// services_restart): reap zombies nobody will wait for, and finish
// pending kills whose process has since reached a safe point. A zombie
// keeps its files and sockets until it is reaped: before v5.5 the
// headless Server edition never reaped, so a restarted service found its
// port still taken for good. One reaper at a time.
void proc_reap(void) {
    static volatile int busy;
    uint64_t fl0 = irq_save_cli();
    if (busy) { irq_restore(fl0); return; }
    busy = 1;
    irq_restore(fl0);
    for (int i = 0; i < PROC_MAX; i++) {
        proc_t *p = &g_procs[i];
        if (p->state == P_RUNNING && p->kill_pending) {
            uint64_t fl = irq_save_cli();
            int now = p->state == P_RUNNING && p != proc_current() && kill_safe(p);
            if (now) {                  // (as proc_kill: before a wait could reap it)
                kill_now(p);
                kprintf("[proc] '%s' pid=%d killed (deferred)\n", p->name, p->pid);
                proc_notify_parent(p);
            }
            irq_restore(fl);
            continue;
        }
        if (p->state != P_ZOMBIE || !proc_task_stopped(p)) continue;
        proc_t *par = proc_by_pid(p->ppid);
        if (par && par->state == P_RUNNING) continue;   // the parent will wait
        proc_reap_one(p);
    }
    busy = 0;
}

// The exception path: a user task faulted, or a kernel fault happened
// while running a syscall for it. Marks the process dead and exits the
// task; never returns.
void proc_fault_current(const char *what) {
    proc_t *p = proc_current();
    if (!p) task_kill_current(what);
    kprintf("[proc] '%s' pid=%d terminated: %s\n", p->name, p->pid, what);
    uint64_t fl = irq_save_cli();
    p->exit_code = -11;
    p->state = P_ZOMBIE;
    irq_restore(fl);
    proc_notify_parent(p);
    task_kill_current(what);
}

// Pointer validation for syscalls: inside the user window and mapped.
int proc_user_range_ok(proc_t *p, uint64_t va, uint64_t len) {
    if (!p) return 0;
    return vmm_range_present(p->pml4, va, len);
}

#ifdef SERVER_BUILD
// ----------------------------------------------------------------------
// v5.6 Phase 6: `cpu selftest` (srv_smp.c) and a program's page while the
// program runs on another core. The page must be in its image or heap
// (not a window buffer) and present; returns the process with its
// mm_lock taken, or 0.
// ----------------------------------------------------------------------
static proc_t *test_page(int pid, uint64_t va) {
    proc_t *p = proc_by_pid(pid);
    if (!p) return 0;
    mm_lock(p);
    if (p->pid != pid || p->state != P_RUNNING || !p->pml4 || va < SMOL_USER_BASE || va + 8 > p->brk
        || !vmm_lookup(p->pml4, va)) {
        mm_unlock(p);
        return 0;
    }
    return p;
}

// A word of the program's memory: read (write = 0) or written. 0, or -1.
int proc_test_word(int pid, uint64_t va, uint64_t *val, int write) {
    if (va & 7) return -1;
    proc_t *p = test_page(pid, va);
    if (!p) return -1;
    volatile uint64_t *k = (volatile uint64_t *)pmm_p2v(vmm_lookup(p->pml4, va));
    if (write) *k = *val;
    else *val = *k;
    mm_unlock(p);
    return 0;
}

// The page at va moved to a new frame, as the window manager moves a
// window buffer (and swap will): its bytes copied, the mapping changed,
// the cores that have the address space loaded drop their cached
// translations (smp_tlb_shootdown), and only then is the old frame filled
// with `poison` and given back. 0 moved; -1 no such program or page; -2
// no memory; -3 a core did not answer (the old frame is kept, not reused).
int proc_test_move_page(int pid, uint64_t va, uint64_t poison, unsigned *cores) {
    va &= ~(uint64_t)(PAGE_SIZE - 1);
    *cores = 0;
    proc_t *p = test_page(pid, va);
    if (!p) return -1;
    uint64_t old = vmm_lookup(p->pml4, va) & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t nw = pmm_alloc_frame_user();
    if (!nw) { mm_unlock(p); return -2; }
    memcpy(pmm_p2v(nw), pmm_p2v(old), PAGE_SIZE);
    *cores = sched_cores_with_pml4(p->pml4);
    if (vmm_map(p->pml4, va, nw, VMM_PTE_RW | VMM_PTE_US) < 0) { mm_unlock(p); pmm_free_frame(nw); return -2; }
    int sd = smp_tlb_shootdown(p->pml4);
    mm_unlock(p);
    if (sd != 0) return -3;
    volatile uint64_t *o = (volatile uint64_t *)pmm_p2v(old);
    for (int i = 0; i < PAGE_SIZE / 8; i++) o[i] = poison;
    pmm_free_frame(old);
    return 0;
}
#endif

// ----------------------------------------------------------------------
// v5.0: file descriptors and the working directory (used by syscall.c)
// ----------------------------------------------------------------------
int proc_fd_alloc(proc_t *p, int handle) {
    for (int i = 3; i < SMOL_FD_MAX; i++) if (p->fds[i] < 0) { p->fds[i] = handle; return i; }
    return -1;
}
int proc_fd_handle(proc_t *p, int fd) {
    return (fd >= 3 && fd < SMOL_FD_MAX) ? p->fds[fd] : -1;
}
void proc_fd_free(proc_t *p, int fd) {
    if (fd >= 3 && fd < SMOL_FD_MAX) p->fds[fd] = -1;
}
const char *proc_cwd(proc_t *p) { return p->cwd; }
void proc_set_cwd(proc_t *p, const char *canon) { strncpy(p->cwd, canon, SMOL_PATH_MAX - 1); p->cwd[SMOL_PATH_MAX - 1] = 0; }
