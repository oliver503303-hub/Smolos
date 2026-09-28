// SmolOS Server v5.6 Phase 6: a program's memory (srv_mm.c) and the swap
// file (srv_swap.c).
#ifndef SMOLOS_MM_H
#define SMOLOS_MM_H
#include <stdint.h>

typedef struct proc proc_t;

// srv_mm.c
int      proc_user_prepare(proc_t *p, uint64_t va, uint64_t len, int write);   // syscall.c's pointer checks
void     mm_call_end(proc_t *p);                     // the end of a call: its pins go
int      mm_user_fault(proc_t *p, uint64_t va, uint64_t err);   // isr.c: 1 resolved, 0 not its page, -1 no memory, -2 damaged
const char *mm_load_elf(proc_t *p, const uint8_t *img, uint32_t size, uint64_t img_pa, uint64_t *entry_out);
int      mm_map_stack_top(proc_t *p);
uint64_t mm_brk(proc_t *p, uint64_t new_brk);
int64_t  mm_discard(proc_t *p, uint64_t va, uint64_t len);
uint64_t mm_release_range(proc_t *p, uint64_t lo, uint64_t hi);
void     mm_exit(proc_t *p);
void     mm_frames_add(proc_t *p, int64_t n);
int      mm_commit(proc_t *p, uint64_t pages);
void     mm_uncommit(proc_t *p, uint64_t pages);
uint64_t mm_program_frames(void);
uint64_t mm_commit_limit(void);
typedef struct {
    uint64_t committed, commit_limit, program_frames, faults_zero, faults_swap, commit_refused;
} mm_counts_t;
void     mm_counts(mm_counts_t *c);

// srv_swap.c
int      swap_on(void);
uint64_t swap_total_slots(void);
uint64_t swap_used_slots(void);
int      swap_in_locked(proc_t *p, uint64_t va, uint64_t *pte, int pin);   // 1, -1 no memory, -2 damaged
void     swap_free_entry(uint64_t pte);
void     swap_wake_pager(void);
#endif
