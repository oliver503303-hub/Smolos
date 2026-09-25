// SmolOS — round-robin preemptive scheduler with kernel-mode tasks.
//
// Each task gets a private stack and a saved register set. The scheduler
// picks the next runnable task on every timer tick (or on explicit yield)
// and calls task_switch() in asm to swap stacks + jump.
//
// v5.6: on up to 8 cores (the Server Edition, srv_smp.c). Every core runs
// its own round robin over the tasks meant for it: a task runs on its
// home core (kernel tasks: core 0), or on the core it is moving to (a
// hop, task_hop). Each core has an idle task, run only when nothing else
// can there; an idle core halts until another core wakes it (smp_kick).
// One spinlock, g_sched, guards the task table and the cores' state, and
// it is held across a switch: the task switched to (on the same core)
// releases it, so no other core ever sees a task half switched. A task
// another core is running is not ended in place: it is marked (kill) and
// ends at that core's next interrupt, or when it switches away. A dead
// task's stack goes back to the page allocator on core 0 only (the
// allocator runs on core 0).
//
// With one core this is the v5.5 scheduler with a lock nobody else takes.

#include "kernel.h"
#include "io.h"
#include "spinlock.h"

#define TASK_MAX        40
// 32 KiB: the WM task runs every app event handler; the Terminal /
// DOS-prompt shells and SmolFS writes stack ~8 KiB of frames on top of
// the WM loop, and a 16 KiB stack left too little headroom.
#define TASK_STACK_SZ    (32 * 1024)
#define TASK_STACK_PAGES (TASK_STACK_SZ / PAGE_SIZE)
#define TASK_NAME_LEN   24

typedef enum {
    TASK_FREE = 0,
    TASK_READY,
    TASK_RUNNING,
    TASK_SLEEPING,
    TASK_BLOCKED,       // v4.0: waiting for an event/child; task_wake() makes it READY
    TASK_ZOMBIE,
} task_state_t;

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
    // v5.6: cores
    int          cpu;               // the core running it, -1 if none
    int          home;              // the core it belongs on (kernel tasks: 0)
    int          want;              // -1, or the core it is moving to (task_hop)
    int          on_cpu;            // a core is switching to or away from it
    int          idle;              // a core's idle task
    int          kill;              // ended by another core while it ran (task_kill_other)
    int          pinned;            // v5.6 Phase 5: a pin (cpu.cfg pin.NAME): never borrowed by another core
    uint8_t      fx[512] __attribute__((aligned(16)));
};

// A core's state (under g_sched).
typedef struct {
    int      cur;                   // the task it runs (index), -1 before its first switch
    int      idle;                  // its idle task, -1 until there is one
    int      prev;                  // the task it switched away from (on_cpu until sched_finish)
    uint64_t cr3;                   // the page tables loaded
    uint64_t scratch_rsp;           // where the first switch saves the start-up stack
    // counters (the time from the core's own time-stamp counter: only the
    // differences on one core are used)
    uint64_t switches;              // task switches it made
    uint64_t steals;                // programs it took over from a busy core
    uint64_t busy_tsc, idle_tsc;    // time in other tasks / in its idle task
    uint64_t since_tsc;             // when the task it runs got the core
} core_t;

static task_t     g_tasks[TASK_MAX];
static core_t     g_core[SMP_MAX];
static spinlock_t g_sched = SPINLOCK_INIT("scheduler");
static int        g_next_id = 1;
static volatile int g_started = 0;
static uint64_t   g_kernel_pml4 = 0;
// v4.0: a clean FPU/SSE state (fninit + default MXCSR) copied into every
// new user task. Kernel code is built -mno-sse and never touches the
// FPU, so only user tasks carry state and only they are saved/restored.
static uint8_t    g_fx_init[512] __attribute__((aligned(16)));

#ifdef SERVER_BUILD
extern void smp_kick(int core);     // srv_smp.c: wake that core (it looks again at what to run)
extern void smp_timer(int on);      // srv_smp.c: this core's timer (not core 0's)
extern volatile int g_net_core;     // srv_smp.c: the network's core (Phase 4), 0 = none of its own
#else
static inline void smp_kick(int core) { (void)core; }
static inline void smp_timer(int on) { (void)on; }
static const int g_net_core = 0;
#endif

// v5.6: also on every other core (srv_smp.c), before it can run a program
void fpu_enable(void) {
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
    if (cpu_id() == 0) __asm__ __volatile__("fxsave %0" : "=m"(g_fx_init));
}

// v1.2: each stack carries a 16-byte canary at its lowest address. The
// scheduler validates the canary on every context switch — a kernel
// stack overflow that walks past the bottom of the stack now reports
// the offending task's name on the serial console. There is no guard
// page (the kernel's memory is mapped with 2 MiB pages), so the canary
// is the next-best lazy detector.
//
// v5.6: the stacks come from the page allocator (they were a static pool
// of 16, 512 KiB of the kernel's BSS): a task per core more (idle), and
// room below the 4 MiB the kernel may fill. Taken and given back on
// core 0 only.
#define STACK_CANARY_BYTES 16
static const uint8_t g_canary_pattern[STACK_CANARY_BYTES] = {
    0xC4,0x3D,0xA1,0x6E, 0x12,0x34,0x56,0x78,
    0xDE,0xAD,0xBE,0xEF, 0xFA,0xCE,0xF0,0x0D
};

static void canary_install(uint8_t *base) {
    for (int i = 0; i < STACK_CANARY_BYTES; i++) base[i] = g_canary_pattern[i];
}

static int canary_intact(const uint8_t *base) {
    for (int i = 0; i < STACK_CANARY_BYTES; i++)
        if (base[i] != g_canary_pattern[i]) return 0;
    return 1;
}

static uint8_t *stack_get(void) {
    uint64_t pa = pmm_alloc_contig(TASK_STACK_PAGES);      // low zone: a kernel pointer in every address space
    if (!pa) return 0;
    uint8_t *s = (uint8_t *)(uintptr_t)pa;
    canary_install(s);
    return s;
}

static void stack_put(uint8_t *s) {
    if (s) pmm_free_contig((uint64_t)(uintptr_t)s, TASK_STACK_PAGES);
}

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static int target(const task_t *t) { return t->want >= 0 ? t->want : t->home; }

// the core runs a task other than its idle task
static int core_busy(int c) { int i = g_core[c].cur; return i >= 0 && !g_tasks[i].idle; }
static void ready_kick(task_t *t);
// v5.6 Phase 5 (srv_cpu.c): the cores that run programs. Core 0 never
// does (the kernel's); nor the network's core from 3 cores on, nor a core
// kept free for virtual machines.
#ifdef SERVER_BUILD
int cpu_takes_programs(int core);
int cpu_home_for(const char *name);
int cpu_offload_home(void);
static int no_programs(int c) { return !cpu_takes_programs(c); }
#else
static int no_programs(int c) { return c == 0; }
#endif
// v5.6 Phase 3 (under g_sched): a program's task another core may take
// over: one waiting for a core that runs programs, its home or one that
// borrowed it (Phase 7: before, a borrowed program was never offered
// again, and two borrowed by one core while the first was away on core 0
// for its pages shared that core for good while others sat idle). Never
// one on its way to core 0 or the network's core (a system call there).
static int stealable(const task_t *t) {
    if (!t->proc || t->pinned) return 0;
    int c = target(t);
    return c > 0 && c < SMP_MAX && !no_programs(c);
}
// a core other than 0 and `not`, up and in its idle task, that takes
// programs; -1 if none
static int idle_core(int not) {
    for (int c = 1; c < SMP_MAX; c++)
        if (c != not && g_core[c].idle >= 0 && g_core[c].cur == g_core[c].idle && !no_programs(c)) return c;
    return -1;
}
// this core's task; interrupts off between reading the core's number and
// its slot, so a move to another core cannot fall in between
static int cur_index(void) {
    uint64_t fl = irq_save_cli();
    int c = g_core[cpu_id()].cur;
    irq_restore(fl);
    return c;
}

// Public for the page-fault handler: tells the exception path whether a
// faulting CR2 falls inside (or just below) the running task's stack,
// which is the signature of a stack overflow.
int task_addr_is_stack_overflow(uint64_t addr) {
    int c = cur_index();
    if (c < 0) return 0;
    task_t *t = &g_tasks[c];
    if (!t->stack_base) return 0;
    uint64_t lo = (uint64_t)t->stack_base;
    // 4 KiB below the stack is "guard zone" for diagnostic purposes —
    // without an unmapped page we still read it as the hint that the
    // offender ran past the bottom.
    if (addr < lo && addr + 0x1000 >= lo) return 1;
    if (addr >= lo && addr < lo + STACK_CANARY_BYTES) return 1;
    return 0;
}

extern void task_switch(uint64_t *save_rsp_to, uint64_t load_rsp_from, uint64_t pml4_pa);

// Trampoline (task_switch.asm) calls this when a task's entry returns.
extern void task_trampoline(void);
void task_exit_c(void) { task_exit(); }

// (under g_sched)
static int find_free(void) {
    for (int i = 0; i < TASK_MAX; i++)
        if (g_tasks[i].state == TASK_FREE) return i;
    return -1;
}

void sched_init(void) {
    for (int i = 0; i < TASK_MAX; i++) g_tasks[i].state = TASK_FREE;
    for (int c = 0; c < SMP_MAX; c++) { g_core[c].cur = -1; g_core[c].idle = -1; g_core[c].prev = -1; g_core[c].cr3 = 0; }
    g_started = 0;
    g_kernel_pml4 = vmm_kernel_pml4();
    g_core[0].cr3 = g_kernel_pml4;
    fpu_enable();
    kprintf("[sched] initialised; kernel pml4=%p; FPU/SSE enabled for user tasks\n", (void *)g_kernel_pml4);
}

// A free slot with its new stack, named and numbered, not runnable yet
// (BLOCKED). 0 when the table is full.
static task_t *task_new(const char *name, uint8_t *stack) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int slot = find_free();
    if (slot < 0) { spin_unlock_irqrestore(&g_sched, fl); return 0; }
    task_t *t = &g_tasks[slot];
    t->state = TASK_BLOCKED;
    t->id = g_next_id++;
    t->stack_base = stack;
    t->cpu = -1; t->want = -1; t->on_cpu = 0; t->idle = 0; t->kill = 0; t->nap = 0; t->pinned = 0;
    t->home = 0;
    spin_unlock_irqrestore(&g_sched, fl);
    int n = 0;
    while (name[n] && n < TASK_NAME_LEN - 1) { t->name[n] = name[n]; n++; }
    t->name[n] = 0;
    return t;
}

// the first frame of a kernel task: task_switch pops it and returns into
// task_trampoline, which lets go of g_sched, turns interrupts on and
// calls entry(arg)
static uint64_t kernel_frame(uint8_t *stack, void (*entry)(void *), void *arg) {
    uint64_t *sp = (uint64_t *)(stack + TASK_STACK_SZ);
    *--sp = 0;                              // sentinel return address
    *--sp = (uint64_t)task_trampoline;      // rip
    *--sp = 0x2;                            // rflags (IF=0 until the trampoline's sti)
    *--sp = 0;                              // rbp
    *--sp = 0;                              // rbx
    *--sp = (uint64_t)entry;                // r12 (used by trampoline)
    *--sp = (uint64_t)arg;                  // r13
    *--sp = 0;                              // r14
    *--sp = 0;                              // r15
    return (uint64_t)sp;
}

int sched_started(void) { return g_started; }

// v5.6 Phase 4: a kernel task that lives on core `core` (the network's
// tasks); on core 0 if that core does not run
task_t *task_spawn_kernel_on(const char *name, void (*entry)(void *), void *arg, int core) {
    uint8_t *stack = stack_get();
    if (!stack) return 0;
    task_t *t = task_new(name, stack);
    if (!t) { stack_put(stack); return 0; }
    t->rsp     = kernel_frame(stack, entry, arg);
    t->pml4_pa = g_kernel_pml4 ? g_kernel_pml4 : vmm_kernel_pml4();
    t->proc    = 0;
    t->has_fpu = 0;
    t->uid     = 0;                         // v5.4: kernel tasks act as SYSTEM (set before the task can run)
    uint64_t fl = spin_lock_irqsave(&g_sched);
    if (core > 0 && core < SMP_MAX && g_core[core].idle >= 0) t->home = core;
    t->state = TASK_READY;
    ready_kick(t);
    spin_unlock_irqrestore(&g_sched, fl);
    if (t->home) kprintf("[sched] spawn '%s' id=%d on core %d\n", t->name, t->id, t->home);
    else kprintf("[sched] spawn '%s' id=%d\n", t->name, t->id);
    return t;
}

task_t *task_spawn_kernel(const char *name, void (*entry)(void *), void *arg) {
    return task_spawn_kernel_on(name, entry, arg, 0);   // kernel tasks run on core 0
}

// v5.6: a core's idle task: runs there only when nothing else can.
task_t *task_spawn_idle(int core, void (*entry)(void *)) {
    if (core < 0 || core >= SMP_MAX) return 0;
    uint8_t *stack = stack_get();
    if (!stack) return 0;
    char name[TASK_NAME_LEN] = "idle";
    if (core) { memcpy(name, "idle-core", 10); name[9] = (char)('0' + core); name[10] = 0; }
    task_t *t = task_new(name, stack);
    if (!t) { stack_put(stack); return 0; }
    t->rsp     = kernel_frame(stack, entry, 0);
    t->pml4_pa = g_kernel_pml4 ? g_kernel_pml4 : vmm_kernel_pml4();
    t->proc    = 0;
    t->has_fpu = 0;
    t->uid     = 0;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    t->home = core;
    t->idle = 1;
    t->state = TASK_READY;
    g_core[core].idle = (int)(t - g_tasks);
    spin_unlock_irqrestore(&g_sched, fl);
    kprintf("[sched] spawn '%s' id=%d\n", t->name, t->id);
    return t;
}

// v5.6: the idle task of a core that did not start (srv_smp.c). It never
// ran; core 0 gives its stack back at its next pick.
void task_drop_idle(int core) {
    if (core <= 0 || core >= SMP_MAX) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int i = g_core[core].idle;
    if (i >= 0 && g_tasks[i].cpu < 0 && !g_tasks[i].on_cpu) {
        g_tasks[i].state = TASK_ZOMBIE;
        g_core[core].idle = -1;
    }
    spin_unlock_irqrestore(&g_sched, fl);
}

extern void user_iretq_trampoline(void);

task_t *task_spawn_user(const char *name, uint64_t entry,
                        uint64_t pml4_pa, uint64_t user_rsp,
                        uint64_t arg0, uint64_t arg1, uint32_t uid, void *proc) {
    uint8_t *stack = stack_get();
    if (!stack) return 0;
    task_t *t = task_new(name, stack);
    if (!t) { stack_put(stack); return 0; }

    uint64_t *sp = (uint64_t *)(stack + TASK_STACK_SZ);
    // iretq frame (consumed by user_iretq_trampoline):
    *--sp = 0x23;                           // SS  = USER_DS | 3
    *--sp = user_rsp;                       // RSP
    *--sp = 0x202;                          // RFLAGS (IF=1)
    *--sp = 0x1B;                           // CS  = USER_CS | 3
    *--sp = entry;                          // RIP
    // task_switch ret target:
    *--sp = (uint64_t)user_iretq_trampoline;
    *--sp = 0x2;                            // rflags (IF=0: the trampoline lets go of g_sched; iretq sets IF)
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
                                            // tick in proc_spawn_as did it)
    kprintf("[sched] spawn user '%s' id=%d entry=%p pml4=%p\n",
            t->name, t->id, (void *)entry, (void *)pml4_pa);
    return t;                               // BLOCKED: task_wake() lets it run
}

task_t *task_current(void) {
    int c = cur_index();
    return c < 0 ? 0 : &g_tasks[c];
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

// v5.6: dead = ended, and no core is on it (its stack and address space
// may go)
int task_is_dead(task_t *t) {
    if (!t) return 1;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int d = (t->state == TASK_ZOMBIE || t->state == TASK_FREE) && !t->on_cpu && t->cpu < 0;
    spin_unlock_irqrestore(&g_sched, fl);
    return d;
}
int task_is_blocked(task_t *t) { return t && t->state == TASK_BLOCKED; }
int task_is_idle(task_t *t) { return t && t->idle; }

// v4.0: blocking. Mark the current task BLOCKED; the caller then yields
// (with IRQs restored). task_wake() from any context makes it READY
// again. A wake that lands between the mark and the yield is not lost:
// the yield sees a READY task and just reschedules it.
void task_block_current(void) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    task_t *t = task_current();
    if (t && t->state == TASK_RUNNING) t->state = TASK_BLOCKED;
    spin_unlock_irqrestore(&g_sched, fl);
}

// (under g_sched)
static void wake_locked(task_t *t) {
    if (t->state == TASK_BLOCKED || (t->state == TASK_SLEEPING && t->nap)) {
        t->state = TASK_READY;
        if (t->cpu < 0) ready_kick(t);
    }
}

void task_wake(task_t *t) {
    if (!t) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    wake_locked(t);
    spin_unlock_irqrestore(&g_sched, fl);
}

// v5.6: wake `t` only if its slot still holds the task numbered `id`. A
// waiter kept in a table (a connection's, a socket's) may have been ended
// while it waited, and its slot given to a new task since: that one must
// not be woken by someone else's news.
void task_wake_id(task_t *t, int id) {
    if (!t || !id) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    if (t->id == id) wake_locked(t);
    spin_unlock_irqrestore(&g_sched, fl);
}

// v4.0: end another task (never the current one). v5.6: a task another
// core is running at this moment, whatever its state says (it may have
// just marked itself blocked or asleep, and not switched away yet), is
// only marked: it ends at its core's next interrupt (smp_kick sends
// one), where it holds no lock, or when it switches away (sched_finish),
// whichever comes first; one that runs nowhere becomes a zombie at once.
// A task blocked inside a syscall is abandoned mid-call: the only places
// a user task blocks (event wait, wait, sleep) hold no lock.
void task_kill_other(task_t *t) {
    if (!t || t == task_current()) return;
    int kick = -1, did = 0;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    if (t->state != TASK_FREE && t->state != TASK_ZOMBIE && !t->idle) {
        did = 1;
        if (t->cpu >= 0) { t->kill = 1; kick = t->cpu; }
        else t->state = TASK_ZOMBIE;
    }
    spin_unlock_irqrestore(&g_sched, fl);
    if (did) kprintf("[sched] task '%s' (id=%d) killed%s\n", t->name, t->id, kick >= 0 ? " (it ends on its core)" : "");
    if (kick >= 0) smp_kick(kick);
}

// (the other cores' idle tasks left out, as in `ps`)
int task_count(void) {
    int n = 0;
    for (int i = 0; i < TASK_MAX; i++)
        if (g_tasks[i].state != TASK_FREE && !(g_tasks[i].idle && g_tasks[i].home != 0)) n++;
    return n;
}

// the tasks for `ps` (the other cores' idle tasks left out)
void task_list_snapshot(int *ids, const char **names, int max) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    for (int i = 0; i < TASK_MAX && n < max; i++) {
        if (g_tasks[i].state == TASK_FREE || (g_tasks[i].idle && g_tasks[i].home != 0)) continue;
        ids[n] = g_tasks[i].id;
        names[n] = g_tasks[i].name;
        n++;
    }
    spin_unlock_irqrestore(&g_sched, fl);
    for (; n < max; n++) { ids[n] = 0; names[n] = 0; }
}

// (under g_sched) t has just become READY: wake the core it is meant
// for, unless that is this core; and if that core is busy with another
// task and t is a program, an idle core too, which may take t over
// (pick_next): no core sleeps while a program waits for a busy one
static void ready_kick(task_t *t) {
    int c = target(t), me = cpu_id();
    if (c != me) smp_kick(c);
    if (stealable(t) && core_busy(c)) {
        int i = idle_core(c);
        if (i >= 0 && i != me) smp_kick(i);
    }
}

// ----------------------------------------------------------------------
// Picker (under g_sched). The next task for core `me`: round robin over
// the tasks meant for it, its idle task when none can run, -1 if it has
// none yet (core 0 before its idle task exists).
// ----------------------------------------------------------------------
static int pick_next(int me) {
    // v5.6: until core 0 starts the scheduler (kmain still runs the boot
    // code there), the other cores run only their idle task: a program
    // started at boot (a service) waits READY, and sched_start wakes them
    if (me != 0 && !g_started) return g_core[me].idle;
    int cur = g_core[me].cur;
    int start = cur >= 0 ? (cur + 1) % TASK_MAX : 0;
    uint64_t now = pit_ticks();
    for (int k = 0; k < TASK_MAX; k++) {
        int i = (start + k) % TASK_MAX;
        task_t *t = &g_tasks[i];
        if (t->state == TASK_FREE) continue;
        if (me == 0) {
            // sleepers and the dead are core 0's business (a program
            // sleeps inside a system call, which runs on core 0)
            if (t->state == TASK_SLEEPING && now >= t->wake_tick) {
                t->state = TASK_READY;
                ready_kick(t);
            }
            // Deferred reclaim: a task that exited is a ZOMBIE until some
            // *other* task's scheduling pass sees it. Only then is its stack
            // returned — the exiting task is still running on that stack
            // when it marks itself, so freeing eagerly let a concurrent
            // spawn reuse a live stack. v5.6: nor while any core is on it.
            if (t->state == TASK_ZOMBIE && i != cur && !t->on_cpu && t->cpu < 0) {
                stack_put(t->stack_base);
                t->stack_base = 0;
                t->state = TASK_FREE;
                continue;
            }
        }
        // ended by another core while it ran (sched_finish ends it when
        // it switches away; this is only a backstop)
        if (t->kill && t->state != TASK_ZOMBIE && !t->on_cpu && t->cpu < 0) {
            t->state = TASK_ZOMBIE;
            continue;
        }
        if (t->idle || target(t) != me) continue;
        if (t->state == TASK_READY && !t->on_cpu) return i;
        // the current task comes last in the round (start is cur + 1):
        // it goes on if it still can, also when a wake made it READY
        // before its yield (task_block_current)
        if (i == cur && (t->state == TASK_RUNNING || t->state == TASK_READY) && !t->kill) return i;
    }
    // v5.6 Phase 3: nothing for this core: take over a program that waits
    // while its own core runs another task (work stealing). Core 0 keeps
    // to the kernel.
    if (!no_programs(me)) {
        for (int k = 0; k < TASK_MAX; k++) {
            int i = (start + k) % TASK_MAX;
            task_t *t = &g_tasks[i];
            if (t->state == TASK_READY && !t->on_cpu && t->cpu < 0 && !t->kill && stealable(t)
                && target(t) != me && core_busy(target(t))) {
                // v5.6 Phase 5: borrowed, not taken: it goes home at its
                // next system call (isr.c goes back to task_home), so the
                // homes by role (srv_cpu.c) do not drift
                t->want = me == t->home ? -1 : me;
                g_core[me].steals++;
                return i;
            }
        }
    }
    return g_core[me].idle;
}

// After a switch (under g_sched), on the core that made it: the task it
// switched away from is off this core now; wake the core it moves to.
static void sched_finish(void) {
    int me = cpu_id();
    int p = g_core[me].prev;
    g_core[me].prev = -1;
    if (p < 0) return;
    task_t *t = &g_tasks[p];
    t->on_cpu = 0;
    // ended by another core while it ran here, and it switched away (it
    // blocked, slept or moved) before this core's interrupt came: it ends
    // now, whatever state it left in
    if (t->kill && t->state != TASK_ZOMBIE) { t->state = TASK_ZOMBIE; return; }
    if (t->state == TASK_READY) ready_kick(t);
}

// (under g_sched, interrupts off) Run task `next` on this core. Returns
// when the current task is switched back in, maybe on another core.
static void switch_to(int me, int next) {
    int prev = g_core[me].cur;
    task_t *nt = &g_tasks[next];
    if (next == prev) { nt->state = TASK_RUNNING; return; }
    task_t *pt = prev >= 0 ? &g_tasks[prev] : 0;
    // Verify the previous task didn't overflow its stack. If the canary
    // is broken, the prior task wrote past the bottom of its stack at
    // some point in the last quantum. Logging here gives us the offender's
    // name; the panic is still loud, but at least directed.
    if (pt && pt->stack_base && !canary_intact(pt->stack_base)) {
        kprintf("[sched] STACK OVERFLOW in task '%s' (id=%d) — canary smashed\n", pt->name, pt->id);
        panic("kernel task stack overflow");
    }
    if (pt) {
        if (pt->state == TASK_RUNNING) pt->state = TASK_READY;
        pt->cpu = -1;
    }
    nt->state = TASK_RUNNING;
    nt->cpu = me;
    nt->on_cpu = 1;
    core_t *co = &g_core[me];
    uint64_t now = rdtsc();
    if (pt && co->since_tsc) {
        if (pt->idle) co->idle_tsc += now - co->since_tsc;
        else co->busy_tsc += now - co->since_tsc;
    }
    co->since_tsc = now;
    co->switches++;
    co->cur = next;
    co->prev = prev;
    if (me) smp_timer(!nt->idle);   // another core: its timer shares it while it has work, off while it sleeps

    // only write CR3 if it actually changed (TLB hit avoidance)
    uint64_t cr3 = nt->pml4_pa != g_core[me].cr3 ? nt->pml4_pa : 0;
    g_core[me].cr3 = nt->pml4_pa;

    // Update kernel stack for ring0 entry (used by syscall/irq from user).
    tss_set_kernel_stack((uint64_t)nt->stack_base + TASK_STACK_SZ);

    // v4.0: FPU/SSE state belongs to user tasks only.
    if (pt && pt->has_fpu)
        __asm__ __volatile__("fxsave %0" : "=m"(pt->fx));
    if (nt->has_fpu)
        __asm__ __volatile__("fxrstor %0" : : "m"(nt->fx));

    task_switch(pt ? &pt->rsp : &g_core[me].scratch_rsp, nt->rsp, cr3);
    // this task runs again (on whichever core picked it)
    sched_finish();
}

// (under g_sched, interrupts off) pick and switch on this core
static void schedule_locked(void) {
    int me = cpu_id();
    int next = pick_next(me);
    if (next >= 0) switch_to(me, next);
}

// v5.6: a core's counters so far: task switches, and the time it spent
// in tasks other than its idle task and in its idle task (TSC cycles)
void sched_core_stats(int core, uint64_t *switches, uint64_t *busy, uint64_t *idle) {
    *switches = *busy = *idle = 0;
    if (core < 0 || core >= SMP_MAX) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    core_t *co = &g_core[core];
    *switches = co->switches;
    *busy = co->busy_tsc;
    *idle = co->idle_tsc;
    // the task it runs now, up to now (only this core's own clock is exact:
    // another core's counter may differ a little)
    if (co->cur >= 0 && co->since_tsc) {
        uint64_t now = rdtsc();
        uint64_t d = now > co->since_tsc ? now - co->since_tsc : 0;
        if (g_tasks[co->cur].idle) *idle += d; else *busy += d;
    }
    spin_unlock_irqrestore(&g_sched, fl);
}
// v5.6 Phase 3: how many programs core `core` took over from a busy core
uint64_t sched_core_steals(int core) {
    return core >= 0 && core < SMP_MAX ? __atomic_load_n(&g_core[core].steals, __ATOMIC_RELAXED) : 0;
}

// v5.6: the cores other than this one that have address space `pml4`
// loaded now (a bit mask), for the TLB shootdown (srv_smp.c). A core that
// loads it after this read gets the page tables as they are now.
unsigned sched_cores_with_pml4(uint64_t pml4) {
    unsigned m = 0;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int me = cpu_id();
    for (int c = 0; c < SMP_MAX; c++)
        if (c != me && g_core[c].idle >= 0 && g_core[c].cr3 == pml4) m |= 1u << c;
    spin_unlock_irqrestore(&g_sched, fl);
    return m;
}

// A new task's first moments (task_switch.asm / usermode.asm): the switch
// that started it still holds g_sched.
void sched_new_task(void) {
    sched_finish();
    spin_unlock(&g_sched);
}

// v5.6 Phase 6: the scheduler runs (before, only the boot code does)
int sched_running(void) { return g_started; }

void sched_yield(void) {
    if (!g_started && cpu_id() == 0) return;
    // The pick + switch must be atomic against the timer tick: a tick
    // between choosing and task_switch would save this task's RSP into the
    // *next* task's slot. task_switch saves/restores RFLAGS per task, so
    // the incoming task gets its own IF state back.
    uint64_t fl = spin_lock_irqsave(&g_sched);
    schedule_locked();
    spin_unlock_irqrestore(&g_sched, fl);
}

// v5.6: this core's timer tick, or a wake-up from another core (in an
// interrupt handler, after its EOI): run what should run now. A task
// another core ended while it ran here ends now.
void sched_preempt(void) {
    if (!g_started && cpu_id() == 0) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int me = cpu_id();
    int c = g_core[me].cur;
    if (c >= 0 && g_tasks[c].kill && g_tasks[c].state != TASK_ZOMBIE) {
        g_tasks[c].state = TASK_ZOMBIE;
        g_core[me].cr3 = 0;
    }
    schedule_locked();
    spin_unlock_irqrestore(&g_sched, fl);
}

void sched_tick(void) {
    if (!g_started) return;
#ifndef PIHOLE_BUILD
    // v5.5: CPU use for the resource graphs = ticks that found the idle task running
    extern void sysstat_idle_tick(void);
    int c = cur_index();
    if (c >= 0 && g_tasks[c].idle) sysstat_idle_tick();
#endif
    sched_preempt();
}

// v5.6 Phase 6, measured before anything changes (`cpu`): the moves to
// core 0 (a program's system call or fault arriving) and to the other
// cores (going back): how many, and the time from the call until the task
// runs there (TSC cycles read on two cores: their counters run together in
// QEMU and on current processors). Under g_sched.
static uint64_t g_hops[2], g_hop_tsc[2], g_hop_max[2];

// v5.6: move the running task to `core`; it continues there, where this
// returns. Core 0 runs the kernel: a program's system call hops there
// and back (Phase 3). Nothing happens on the core it is already on, to a
// core that does not run, or on core 0 before the scheduler runs (its
// boot code has no task to move). A task on another core always moves:
// before the start it then waits READY on core 0 until sched_start.
void task_hop(int core) {
    if ((!g_started && cpu_id() == 0) || core < 0 || core >= SMP_MAX) return;
    uint64_t t0 = rdtsc();
    uint64_t fl = spin_lock_irqsave(&g_sched);
    task_t *t = task_current();
    if (!t || cpu_id() == core || g_core[core].idle < 0) { spin_unlock_irqrestore(&g_sched, fl); return; }
    t->want = core == t->home ? -1 : core;
    t->state = TASK_READY;
    schedule_locked();                      // resumes on `core`
    uint64_t now = rdtsc(), d = now > t0 ? now - t0 : 0;
    int k = core != 0;
    g_hops[k]++;
    g_hop_tsc[k] += d;
    if (d > g_hop_max[k]) g_hop_max[k] = d;
    spin_unlock_irqrestore(&g_sched, fl);
}

// v5.6 Phase 6: the moves so far, [0] to core 0, [1] to the other cores
void sched_hop_stats(uint64_t n[2], uint64_t tsc[2], uint64_t max[2]) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    for (int k = 0; k < 2; k++) { n[k] = g_hops[k]; tsc[k] = g_hop_tsc[k]; max[k] = g_hop_max[k]; }
    spin_unlock_irqrestore(&g_sched, fl);
}

// (g_started) Sleep `ticks` ticks; nap: task_wake() ends it early. v5.6:
// sleepers are woken on core 0 (its tick), so a task on another core
// sleeps on core 0 and then goes back to the core it was on.
// v5.6 Phase 3: the core a new program is to run on: of the other cores
// (core 0 is the kernel's), the one with the fewest programs; core 0 when
// it is the only one. Idle cores take over waiting programs later on
// (pick_next), so the choice need not be perfect.
int sched_place_program(const char *name) {
#ifdef SERVER_BUILD
    // v5.6 Phase 5: by its role or pin (srv_cpu.c), if that core takes programs
    int want = cpu_home_for(name ? name : "");
    if (want == 0 || (want > 0 && want < SMP_MAX && cpu_takes_programs(want))) return want;
#else
    (void)name;
#endif
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int best = 0, least = 0x7fffffff;
    for (int c = 1; c < SMP_MAX; c++) {
        if (g_core[c].idle < 0 || no_programs(c)) continue;     // not running, or the network's
        int n = 0;
        for (int i = 0; i < TASK_MAX; i++) {
            const task_t *t = &g_tasks[i];
            if (t->state != TASK_FREE && t->state != TASK_ZOMBIE && t->proc && t->home == c) n++;
        }
        if (n < least) { least = n; best = c; }
    }
    spin_unlock_irqrestore(&g_sched, fl);
    return best;
}

// v5.6 Phase 3: a core for a burst of pure computation (a password hash):
// a core other than 0 that sleeps, else the one with the fewest programs;
// -1 with one core
int sched_offload_core(void) {
#ifdef SERVER_BUILD
    // v5.6 Phase 5: the background-work core if it sleeps, else a sleeping
    // core that takes programs, else the background-work core anyway
    int home = cpu_offload_home();
    if (home <= 0) return -1;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int c = g_core[home].idle >= 0 && g_core[home].cur == g_core[home].idle ? home : idle_core(-1);
    spin_unlock_irqrestore(&g_sched, fl);
    return c > 0 ? c : home;
#else
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int c = idle_core(-1);
    spin_unlock_irqrestore(&g_sched, fl);
    if (c < 0) c = sched_place_program(0);
    return c > 0 ? c : -1;
#endif
}

// v5.6 Phase 3: move the running task to another core for a burst of
// pure computation on its own buffers (a password hash, a checksum), so
// core 0 goes on with everything else meanwhile; returns the core to come
// back to (task_offload_end), -1 if it stays where it is. Only code that
// takes no kernel lock may run in between, and the caller must not be in
// an interrupts-off section.
int task_offload_begin(void) {
    if (!g_started) return -1;
    int from = cpu_id(), c = sched_offload_core();
    if (c <= 0 || c == from) return -1;
    task_hop(c);
    return from;
}
void task_offload_end(int back) { if (back >= 0) task_hop(back); }

// v5.6 Phase 3: where a task belongs (set before it first runs)
void task_set_home(task_t *t, int core) {
    if (!t || core < 0 || core >= SMP_MAX) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    if (core == 0 || g_core[core].idle >= 0) t->home = core;
    spin_unlock_irqrestore(&g_sched, fl);
}
int task_home(task_t *t) { return t ? t->home : 0; }
int task_pinned(task_t *t) { return t ? t->pinned : 0; }
// v5.6 Phase 5: a pinned program runs only on its home core
void task_set_pinned(task_t *t, int on) {
    if (!t) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    t->pinned = on ? 1 : 0;
    spin_unlock_irqrestore(&g_sched, fl);
}
// v5.6 Phase 5: a program's home changes while it runs (a pin, `cpu pin`):
// it moves there at its next switch or system call
void task_rehome(task_t *t, int core) {
    if (!t || core < 0 || core >= SMP_MAX) return;
    int kick = -1;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    if ((core == 0 || g_core[core].idle >= 0) && t->state != TASK_FREE && t->state != TASK_ZOMBIE && !t->idle) {
        t->home = core;
        if (t->want >= 0 && t->want != 0) t->want = -1;             // a borrowed one goes home
        if (t->state == TASK_READY && t->cpu < 0) ready_kick(t);
        else if (t->cpu >= 0 && t->cpu != target(t)) kick = t->cpu; // running elsewhere: let it switch away
    }
    spin_unlock_irqrestore(&g_sched, fl);
    if (kick >= 0) smp_kick(kick);
}

// v5.6 Phase 3: the name of the task core `core` runs now ("" if its
// idle task), for `cpu`
void sched_core_task(int core, char *out, int cap) {
    if (cap <= 0) return;
    out[0] = 0;
    if (core < 0 || core >= SMP_MAX) return;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    int i = g_core[core].cur;
    if (i >= 0 && !g_tasks[i].idle) {
        int n = 0;
        while (g_tasks[i].name[n] && n < cap - 1) { out[n] = g_tasks[i].name[n]; n++; }
        out[n] = 0;
    }
    spin_unlock_irqrestore(&g_sched, fl);
}

// v5.6 Phase 4: a task sleeps where it is; core 0's tick makes it READY
// when its time comes (pick_next) and wakes its core (ready_kick).
static void sleep_ticks(uint64_t ticks, int nap) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    task_t *t = task_current();
    if (t) {
        t->wake_tick = pit_ticks() + ticks;
        t->nap = nap;
        t->state = TASK_SLEEPING;
        schedule_locked();
        t->nap = 0;
    }
    spin_unlock_irqrestore(&g_sched, fl);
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
    sleep_ticks(ticks, 0);
}

// v5.6 Phase 4: nap for up to `ms` unless *flag is set; the flag is
// cleared. The one who sets it then calls task_wake(): set before the
// check, the nap does not start; set after, the wake ends it. Nothing is
// lost either way (the net task and the network card's interrupt).
void task_nap_until(volatile int *flag, uint32_t ms) {
    if (!g_started || !task_current()) { if (!__atomic_exchange_n(flag, 0, __ATOMIC_ACQ_REL)) task_sleep_ms(ms); return; }
    uint64_t ticks = ((uint64_t)ms * 100 + 999) / 1000;
    if (ticks == 0) ticks = 1;
    uint64_t fl = spin_lock_irqsave(&g_sched);
    task_t *t = task_current();
    if (!__atomic_exchange_n(flag, 0, __ATOMIC_ACQ_REL)) {
        t->wake_tick = pit_ticks() + ticks;
        t->nap = 1;
        t->state = TASK_SLEEPING;
        schedule_locked();
        t->nap = 0;
        __atomic_store_n(flag, 0, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&g_sched, fl);
}

// v5.4: sleep for up to `ms`, or until task_wake() is called for this
// task (a server waiting for any of its connections: tcp_watch()).
void task_nap_ms(uint32_t ms) {
    if (!g_started || !task_current()) { task_sleep_ms(ms); return; }
    uint64_t ticks = ((uint64_t)ms * 100 + 999) / 1000;
    if (ticks == 0) ticks = 1;
    sleep_ticks(ticks, 1);
}

static void __attribute__((noreturn)) end_current(void) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    (void)fl;
    task_t *t = task_current();
    if (t) {
        // Stack is released later by pick_next (see ZOMBIE handling):
        // we are still executing on it right now.
        t->state = TASK_ZOMBIE;
        // Drop the cached cr3 so the next switch_to is forced to write
        // CR3 even if it picks a task whose pml4 happens to equal the
        // exited task's. Without this, switch_to's TLB-skip can leave us
        // running on a freed address space briefly.
        g_core[cpu_id()].cr3 = 0;
    }
    schedule_locked();                      // never back here
    spin_unlock(&g_sched);
    for (;;) __asm__ __volatile__("sti; hlt");
}

void task_exit(void) {
    task_t *t = task_current();
    if (t) kprintf("[sched] task '%s' exited\n", t->name);
    end_current();
}

// Tear down the current task in the same way as task_exit, but tolerate
// being called from an exception/IRQ context where the canary check on
// our own stack would itself recurse into panic. Used by the page-fault
// handler to recover from a buggy kernel task.
void task_kill_current(const char *reason) {
    task_t *t = task_current();
    if (t) kprintf("[sched] killing task '%s' (id=%d): %s\n", t->name, t->id, reason ? reason : "unspecified");
    end_current();
}

void __attribute__((noreturn)) sched_start(void) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    (void)fl;
    g_started = 1;
    // the other cores: whatever became READY for them during the boot
    // (programs, services) runs now (they wait for this lock first)
    for (int c = 1; c < SMP_MAX; c++) if (g_core[c].idle >= 0) smp_kick(c);
    int next = pick_next(0);
    if (next < 0) panic("sched_start: no runnable tasks");
    switch_to(0, next);
    panic("sched_start: returned");
}

// v5.6: another core's first switch, from its start-up stack to its idle
// task (srv_smp.c). Never returns.
void __attribute__((noreturn)) sched_start_core(int core) {
    uint64_t fl = spin_lock_irqsave(&g_sched);
    (void)fl;
    int next = g_core[core].idle;
    if (next < 0) panic("sched_start_core: no idle task");
    switch_to(core, next);
    panic("sched_start_core: returned");
}
