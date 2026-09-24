// SmolOS — round-robin preemptive scheduler with kernel-mode tasks.
//
// Each task gets a private stack and a saved register set. The scheduler
// picks the next runnable task on every PIT tick (or on explicit yield)
// and calls task_switch_to() in asm to swap stacks + jump.

#include "kernel.h"
#include "io.h"

#define TASK_MAX        16
// 32 KiB: the WM task runs every app event handler; the Terminal /
// DOS-prompt shells and SmolFS writes stack ~8 KiB of frames on top of
// the WM loop, and a 16 KiB stack left too little headroom.
#define TASK_STACK_SZ   (32 * 1024)
#define TASK_NAME_LEN   24

typedef enum {
    TASK_FREE = 0,
    TASK_READY,
    TASK_RUNNING,
    TASK_SLEEPING,
    TASK_BLOCKED,       // v4.0: waiting for an event/child; task_wake() makes it READY
    TASK_ZOMBIE,
} task_state_t;

// Saved callee-save registers + RFLAGS + RIP. Layout MUST match
// task_switch.asm (pushfq before the GP pushes, popfq before ret).
typedef struct __attribute__((packed)) {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t rbx;
    uint64_t rbp;
    uint64_t rflags;
    uint64_t rip;
} task_regs_t;

struct task {
    int          id;
    char         name[TASK_NAME_LEN];
    task_state_t state;
    uint64_t     rsp;               // current kernel stack pointer
    uint8_t     *stack_base;        // bottom of allocated stack
    uint64_t     wake_tick;         // for sleep
    uint64_t     pml4_pa;           // address space, 0 = kernel
    void        *proc;              // v4.0: owning process (user tasks), else 0
    int          has_fpu;           // v4.0: save/restore the SSE/x87 state on switch
    uint32_t     uid;               // v5.4: the user its file calls act as (0 = SYSTEM)
    int          nap;               // v5.4: sleeping in task_nap_ms(): task_wake() ends it early
    uint8_t      fx[512] __attribute__((aligned(16)));
};

static task_t  g_tasks[TASK_MAX];
static int     g_current = -1;
static int     g_next_id = 1;
static volatile int g_started = 0;
static uint64_t g_kernel_pml4 = 0;
static uint64_t g_current_cr3 = 0;
// v4.0: a clean FPU/SSE state (fninit + default MXCSR) copied into every
// new user task. Kernel code is built -mno-sse and never touches the
// FPU, so only user tasks carry state and only they are saved/restored.
static uint8_t  g_fx_init[512] __attribute__((aligned(16)));

static void fpu_enable(void) {
    uint64_t cr0, cr4;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2);            // EM=0: x87/SSE instructions are real
    cr0 |=  (1ULL << 1);            // MP=1
    cr0 &= ~(1ULL << 3);            // TS=0: no lazy #NM games
    __asm__ __volatile__("mov %0, %%cr0" :: "r"(cr0));
    __asm__ __volatile__("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);   // OSFXSR, OSXMMEXCPT
    __asm__ __volatile__("mov %0, %%cr4" :: "r"(cr4));
    __asm__ __volatile__("fninit");
    __asm__ __volatile__("fxsave %0" : "=m"(g_fx_init));
}

// Stack pool — TASK_MAX preallocated 16 KiB stacks reused across spawn/exit.
// The bump kheap can't free, so we reuse instead. Without this every
// app launch leaks 16 KiB and the heap dies after ~64 spawns.
//
// v1.2: each stack carries a 16-byte canary at its lowest address. The
// scheduler validates the canary on every context switch — a kernel
// stack overflow that walks past the bottom of the stack now reports
// the offending task's name on the serial console instead of silently
// corrupting the previous slot in g_stack_pool. With static stack
// storage there's no MMU page we can mark not-present, but the canary
// is the next-best lazy detector.
#define STACK_CANARY_BYTES 16
static const uint8_t g_canary_pattern[STACK_CANARY_BYTES] = {
    0xC4,0x3D,0xA1,0x6E, 0x12,0x34,0x56,0x78,
    0xDE,0xAD,0xBE,0xEF, 0xFA,0xCE,0xF0,0x0D
};
static uint8_t  g_stack_pool[TASK_MAX][TASK_STACK_SZ] __attribute__((aligned(16)));
static uint8_t  g_stack_used[TASK_MAX];

static void canary_install(uint8_t *base) {
    for (int i = 0; i < STACK_CANARY_BYTES; i++) base[i] = g_canary_pattern[i];
}

static int canary_intact(const uint8_t *base) {
    for (int i = 0; i < STACK_CANARY_BYTES; i++)
        if (base[i] != g_canary_pattern[i]) return 0;
    return 1;
}

static uint8_t *stack_pool_get(void) {
    for (int i = 0; i < TASK_MAX; i++) {
        if (!g_stack_used[i]) {
            g_stack_used[i] = 1;
            canary_install(g_stack_pool[i]);
            return g_stack_pool[i];
        }
    }
    return 0;
}

static void stack_pool_put(uint8_t *s) {
    if (!s) return;
    for (int i = 0; i < TASK_MAX; i++) {
        if (g_stack_pool[i] == s) {
            g_stack_used[i] = 0;
            return;
        }
    }
}

// Public for the page-fault handler: tells the exception path whether a
// faulting CR2 falls inside (or just below) the running task's stack,
// which is the signature of a stack overflow.
int task_addr_is_stack_overflow(uint64_t addr) {
    if (g_current < 0) return 0;
    task_t *t = &g_tasks[g_current];
    if (!t->stack_base) return 0;
    uint64_t lo = (uint64_t)t->stack_base;
    // 4 KiB below the static stack is "guard zone" for diagnostic
    // purposes — without an unmapped page we still read it as the hint
    // that the offender ran past the bottom.
    if (addr < lo && addr + 0x1000 >= lo) return 1;
    if (addr >= lo && addr < lo + STACK_CANARY_BYTES) return 1;
    return 0;
}

extern void task_switch(uint64_t *save_rsp_to, uint64_t load_rsp_from, uint64_t pml4_pa);

// Trampoline (task_switch.asm) calls this when a task's entry returns.
extern void task_trampoline(void);
void task_exit_c(void) { task_exit(); }

static int find_free(void) {
    for (int i = 0; i < TASK_MAX; i++)
        if (g_tasks[i].state == TASK_FREE) return i;
    return -1;
}

void sched_init(void) {
    for (int i = 0; i < TASK_MAX; i++) g_tasks[i].state = TASK_FREE;
    g_current = -1;
    g_started = 0;
    g_kernel_pml4 = vmm_kernel_pml4();
    g_current_cr3 = g_kernel_pml4;
    fpu_enable();
    kprintf("[sched] initialised; kernel pml4=%p; FPU/SSE enabled for user tasks\n", (void *)g_kernel_pml4);
}

task_t *task_spawn_kernel(const char *name, void (*entry)(void *), void *arg) {
    int slot = find_free();
    if (slot < 0) return 0;
    task_t *t = &g_tasks[slot];

    t->id = g_next_id++;
    int n = 0;
    while (name[n] && n < TASK_NAME_LEN - 1) { t->name[n] = name[n]; n++; }
    t->name[n] = 0;

    t->stack_base = stack_pool_get();
    if (!t->stack_base) { t->state = TASK_FREE; return 0; }

    // Build initial stack frame so the first task_switch into us pops a
    // valid task_regs_t and returns into task_trampoline.
    uint64_t *sp = (uint64_t *)(t->stack_base + TASK_STACK_SZ);
    *--sp = 0;                              // sentinel return address
    *--sp = (uint64_t)task_trampoline;      // rip
    *--sp = 0x202;                          // rflags (IF=1)
    *--sp = 0;                              // rbp
    *--sp = 0;                              // rbx
    *--sp = (uint64_t)entry;                // r12 (used by trampoline)
    *--sp = (uint64_t)arg;                  // r13
    *--sp = 0;                              // r14
    *--sp = 0;                              // r15

    t->rsp     = (uint64_t)sp;
    t->pml4_pa = g_kernel_pml4 ? g_kernel_pml4 : vmm_kernel_pml4();
    t->proc    = 0;
    t->has_fpu = 0;
    t->uid     = 0;                         // v5.4: kernel tasks act as SYSTEM (set before the task can run)
    t->state   = TASK_READY;

    kprintf("[sched] spawn '%s' id=%d\n", t->name, t->id);
    return t;
}

extern void user_iretq_trampoline(void);

task_t *task_spawn_user(const char *name, uint64_t entry,
                        uint64_t pml4_pa, uint64_t user_rsp,
                        uint64_t arg0, uint64_t arg1, uint32_t uid, void *proc) {
    int slot = find_free();
    if (slot < 0) return 0;
    task_t *t = &g_tasks[slot];

    t->id = g_next_id++;
    int n = 0;
    while (name[n] && n < TASK_NAME_LEN - 1) { t->name[n] = name[n]; n++; }
    t->name[n] = 0;

    t->stack_base = stack_pool_get();
    if (!t->stack_base) { t->state = TASK_FREE; return 0; }

    uint64_t *sp = (uint64_t *)(t->stack_base + TASK_STACK_SZ);
    // iretq frame (consumed by user_iretq_trampoline):
    *--sp = 0x23;                           // SS  = USER_DS | 3
    *--sp = user_rsp;                       // RSP
    *--sp = 0x202;                          // RFLAGS (IF=1)
    *--sp = 0x1B;                           // CS  = USER_CS | 3
    *--sp = entry;                          // RIP
    // task_switch ret target:
    *--sp = (uint64_t)user_iretq_trampoline;
    *--sp = 0x202;                          // rflags (IF=1)
    *--sp = 0; *--sp = 0;                   // rbp, rbx
    *--sp = 0;                              // r12
    *--sp = arg0;                           // r13 -> RDI at user entry
    *--sp = arg1;                           // r14 -> RSI at user entry
    *--sp = 0;                              // r15

    t->rsp     = (uint64_t)sp;
    t->pml4_pa = pml4_pa;
    t->proc    = proc;                      // v5.6: before it can run: a program
    t->has_fpu = 1;                         // that ran without its process had
    t->uid     = uid;                       // every system call refused and its
    memcpy(t->fx, g_fx_init, sizeof(t->fx));   // exit never recorded (a timer
    t->state   = TASK_BLOCKED;              // tick in proc_spawn_as did it)

    kprintf("[sched] spawn user '%s' id=%d entry=%p pml4=%p\n",
            t->name, t->id, (void *)entry, (void *)pml4_pa);
    return t;
}

task_t *task_current(void) {
    if (g_current < 0) return 0;
    return &g_tasks[g_current];
}

const char *task_name(task_t *t) { return t ? t->name : "?"; }
int task_id(task_t *t) { return t ? t->id : 0; }
void  task_set_proc(task_t *t, void *p) { if (t) t->proc = p; }
// v5.4: credentials. A task's uid is the user its file-system calls act
// as: SYSTEM for kernel tasks (and before the scheduler runs), the
// process's user for a program (which a network service may switch per
// request, SYS_SETUSER), the logged-on user for the window manager.
uint32_t task_uid(task_t *t)               { return t ? t->uid : 0; }
void     task_set_uid(task_t *t, uint32_t u) { if (t) t->uid = u; }
uint32_t cred_current(void)                { task_t *t = task_current(); return t ? t->uid : 0; }
uint32_t cred_enter_system(void) {
    task_t *t = task_current();
    if (!t) return 0;
    uint32_t old = t->uid;
    t->uid = 0;
    return old;
}
void     cred_leave(uint32_t old)          { task_t *t = task_current(); if (t) t->uid = old; }
void *task_get_proc(task_t *t)          { return t ? t->proc : 0; }
int   task_is_dead(task_t *t)           { return !t || t->state == TASK_ZOMBIE || t->state == TASK_FREE; }
int   task_is_blocked(task_t *t)        { return t && t->state == TASK_BLOCKED; }

// v4.0: blocking. Mark the current task BLOCKED; the caller then yields
// (with IRQs restored). task_wake() from any context makes it READY
// again. A wake that lands between the mark and the yield is not lost:
// the yield sees a READY task and just reschedules it.
void task_block_current(void) {
    task_t *t = task_current();
    if (t && t->state == TASK_RUNNING) t->state = TASK_BLOCKED;
}

void task_wake(task_t *t) {
    if (!t) return;
    uint64_t fl = irq_save_cli();
    if (t->state == TASK_BLOCKED || (t->state == TASK_SLEEPING && t->nap)) t->state = TASK_READY;
    irq_restore(fl);
}

// v4.0: end another task (never the current one). It is not running,
// so its kernel stack can be reclaimed by pick_next like any zombie's.
// A task blocked inside a syscall is abandoned mid-call: the only
// places a user task blocks (event wait, wait, sleep) hold no lock.
void task_kill_other(task_t *t) {
    if (!t || t == task_current()) return;
    uint64_t fl = irq_save_cli();
    if (t->state != TASK_FREE && t->state != TASK_ZOMBIE) {
        kprintf("[sched] task '%s' (id=%d) killed\n", t->name, t->id);
        t->state = TASK_ZOMBIE;
    }
    irq_restore(fl);
}

int task_count(void) {
    int n = 0;
    for (int i = 0; i < TASK_MAX; i++)
        if (g_tasks[i].state != TASK_FREE) n++;
    return n;
}

void task_list_snapshot(int *ids, const char **names, int max) {
    int n = 0;
    for (int i = 0; i < TASK_MAX && n < max; i++) {
        if (g_tasks[i].state == TASK_FREE) continue;
        ids[n] = g_tasks[i].id;
        names[n] = g_tasks[i].name;
        n++;
    }
    for (; n < max; n++) { ids[n] = 0; names[n] = 0; }
}

// ----------------------------------------------------------------------
// Picker. Returns next runnable index, or -1 if none.
// ----------------------------------------------------------------------
static int pick_next(void) {
    int start = (g_current + 1) % TASK_MAX;
    uint64_t now = pit_ticks();
    for (int k = 0; k < TASK_MAX; k++) {
        int i = (start + k) % TASK_MAX;
        task_t *t = &g_tasks[i];
        if (t->state == TASK_SLEEPING && now >= t->wake_tick) {
            t->state = TASK_READY;
        }
        // Deferred reclaim: a task that exited is a ZOMBIE until some
        // *other* task's scheduling pass sees it. Only then is its stack
        // returned to the pool — the exiting task is still running on
        // that stack when it marks itself, so freeing eagerly let a
        // concurrent spawn reuse a live stack.
        if (t->state == TASK_ZOMBIE && i != g_current) {
            stack_pool_put(t->stack_base);
            t->stack_base = 0;
            t->state = TASK_FREE;
        }
        if (t->state == TASK_READY || (t->state == TASK_RUNNING && i != g_current)) {
            return i;
        }
    }
    // fall back to current task if it's still running
    if (g_current >= 0 && g_tasks[g_current].state == TASK_RUNNING) return g_current;
    return -1;
}

static void switch_to(int next) {
    if (next == g_current) return;
    // Verify the previous task didn't overflow its stack. If the canary
    // is broken, the prior task wrote past the bottom of its stack at
    // some point in the last quantum. Logging here gives us the offender's
    // name; the panic is still loud, but at least directed.
    if (g_current >= 0 && g_tasks[g_current].stack_base &&
        !canary_intact(g_tasks[g_current].stack_base)) {
        kprintf("[sched] STACK OVERFLOW in task '%s' (id=%d) — canary smashed\n",
                g_tasks[g_current].name, g_tasks[g_current].id);
        panic("kernel task stack overflow");
    }
    int prev = g_current;
    g_current = next;
    g_tasks[next].state = TASK_RUNNING;

    uint64_t *save_to = (prev >= 0) ? &g_tasks[prev].rsp : 0;
    uint64_t  load    = g_tasks[next].rsp;
    uint64_t  target  = g_tasks[next].pml4_pa;
    // only write CR3 if it actually changed (TLB hit avoidance)
    uint64_t  cr3     = (target != g_current_cr3) ? target : 0;
    g_current_cr3 = target;

    if (prev >= 0 && g_tasks[prev].state == TASK_RUNNING)
        g_tasks[prev].state = TASK_READY;

    // Update kernel stack for ring0 entry (used by syscall/irq from user).
    tss_set_kernel_stack((uint64_t)g_tasks[next].stack_base + TASK_STACK_SZ);

    // v4.0: FPU/SSE state belongs to user tasks only.
    if (prev >= 0 && g_tasks[prev].has_fpu)
        __asm__ __volatile__("fxsave %0" : "=m"(g_tasks[prev].fx));
    if (g_tasks[next].has_fpu)
        __asm__ __volatile__("fxrstor %0" : : "m"(g_tasks[next].fx));

    // throwaway storage if there's no previous task
    static uint64_t scratch_rsp;
    if (!save_to) save_to = &scratch_rsp;

    task_switch(save_to, load, cr3);
}

void sched_yield(void) {
    if (!g_started) return;
    // The pick + switch must be atomic against the PIT tick: a tick
    // between `g_current = next` and task_switch would save this task's
    // RSP into the *next* task's slot. task_switch saves/restores RFLAGS
    // per task, so the incoming task gets its own IF state back.
    uint64_t flags = irq_save_cli();
    int next = pick_next();
    if (next >= 0) switch_to(next);
    irq_restore(flags);
}

void sched_tick(void) {
    if (!g_started) return;
#ifndef PIHOLE_BUILD
    // v5.5: CPU use for the resource graphs = ticks that found the idle task running
    extern void sysstat_idle_tick(void);
    if (g_current >= 0 && !strcmp(g_tasks[g_current].name, "idle")) sysstat_idle_tick();
#endif
    sched_yield();
}

void task_sleep_ms(uint32_t ms) {
    // PIT runs at 100 Hz so one tick is 10 ms. Round up so sub-tick
    // sleeps actually wait a tick instead of returning immediately.
    uint64_t ticks = ((uint64_t)ms * 100 + 999) / 1000;
    if (ms > 0 && ticks == 0) ticks = 1;

    if (!g_started) {
        // Pre-scheduler: PIT IRQs may not be unmasked yet, so
        // pit_ticks() can stand still and a pure busy-loop here would
        // deadlock the boot. Cap the spin at a sensible upper bound
        // (~10M pause iterations ≈ tens of ms on QEMU) so we always
        // make progress.
        uint64_t end = pit_ticks() + ticks;
        uint64_t guard = 0;
        while (pit_ticks() < end && guard < (uint64_t)10 * 1000 * 1000) {
            __asm__ __volatile__("pause");
            guard++;
        }
        return;
    }
    task_t *t = task_current();
    if (!t) return;
    t->wake_tick = pit_ticks() + ticks;
    t->state = TASK_SLEEPING;
    sched_yield();
}

// v5.4: sleep for up to `ms`, or until task_wake() is called for this
// task (a server waiting for any of its connections: tcp_watch()).
void task_nap_ms(uint32_t ms) {
    task_t *t = task_current();
    if (!t || !g_started) { task_sleep_ms(ms); return; }
    uint64_t ticks = ((uint64_t)ms * 100 + 999) / 1000;
    if (ticks == 0) ticks = 1;
    uint64_t fl = irq_save_cli();
    t->wake_tick = pit_ticks() + ticks;
    t->nap = 1;
    t->state = TASK_SLEEPING;
    irq_restore(fl);
    sched_yield();
    t->nap = 0;
}

void task_exit(void) {
    cli();
    task_t *t = task_current();
    if (t) {
        kprintf("[sched] task '%s' exited\n", t->name);
        // Stack is released later by pick_next (see ZOMBIE handling):
        // we are still executing on it right now.
        t->state = TASK_ZOMBIE;
        // Drop the cached cr3 so the next switch_to is forced to write
        // CR3 even if it picks a task whose pml4 happens to equal the
        // exited task's. Without this, switch_to's TLB-skip can leave us
        // running on a freed address space briefly.
        g_current_cr3 = 0;
    }
    sti();
    // Park: yield to the scheduler, then halt until an IRQ wakes us. We
    // shouldn't ever come back (state==FREE so pick_next will not pick
    // us), but if we do, hlt prevents a 100% CPU spin.
    for (;;) {
        sched_yield();
        __asm__ __volatile__("hlt");
    }
}

// Tear down the current task in the same way as task_exit, but tolerate
// being called from an exception/IRQ context where the canary check on
// our own stack would itself recurse into panic. Used by the page-fault
// handler to recover from a buggy kernel task.
void task_kill_current(const char *reason) {
    cli();
    task_t *t = task_current();
    if (t) {
        kprintf("[sched] killing task '%s' (id=%d): %s\n",
                t->name, t->id, reason ? reason : "unspecified");
        // We are very likely standing on this task's stack right now via
        // the exception frame. Mark it ZOMBIE; pick_next releases the
        // stack once another task is running.
        t->state = TASK_ZOMBIE;
        g_current_cr3 = 0;
    }
    sti();
    // Park: yield to the scheduler, then halt until an IRQ wakes us. We
    // shouldn't ever come back (state==FREE so pick_next will not pick
    // us), but if we do, hlt prevents a 100% CPU spin.
    for (;;) {
        sched_yield();
        __asm__ __volatile__("hlt");
    }
}

void sched_start(void) {
    g_started = 1;
    int next = pick_next();
    if (next < 0) panic("sched_start: no runnable tasks");
    g_current = -1;
    switch_to(next);
    panic("sched_start: returned");
}
