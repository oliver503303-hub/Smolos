// SmolOS — a process's insides (proc.c; v5.6 Phase 6: also srv_mm.c and
// srv_swap.c, the Server Edition's memory manager). Nothing else looks in.
#ifndef SMOLOS_PROC_INT_H
#define SMOLOS_PROC_INT_H
#include "kernel.h"
#include "wm.h"
#include "smolos/abi.h"

#define PROC_MAX     16
#define PROC_NAME    24
#define PROC_WINS    SMOL_MAX_WINDOWS_PER_PROC
#define PROC_SEGS    8
#define PROC_PINS    8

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
#ifdef SERVER_BUILD
    // v5.6 Phase 6 (srv_mm.c): its pages on first use
    struct { uint64_t start, end, zero_from; int write; } seg[PROC_SEGS];   // its image's parts (pages); in a
    int          nseg;               // writable one, the pages from zero_from on start as zeros
    uint64_t     commit;             // pages promised to it: its image's own pages, the stack, the heap
    uint64_t     shared;             // pages of the app pack it has mapped (its code: not in frames)
    uint64_t     swapped;            // its pages in the swap file
    struct { uint64_t lo, hi; } pins[PROC_PINS];   // what this call's pointer checks pinned
    int          npins, pins_lost;   // (pins_lost: more than PROC_PINS ranges: all of them are cleared)
    uint64_t     fa_next;            // fault-around: where the last run of pages on first use ended ...
    int          fa_run;             // ... and how long it was
    uint64_t     faults_zero, faults_swap;   // pages it got on first use; back from the swap file
#endif
};


#ifdef SERVER_BUILD
void mm_lock(proc_t *p);
void mm_unlock(proc_t *p);
int  mm_trylock(proc_t *p);
proc_t *proc_slot(int i);                    // g_procs[i] (0..PROC_MAX-1)
#endif
#endif
