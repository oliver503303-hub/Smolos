; SmolOS — kernel task context switch + initial trampoline.
;
; void task_switch(uint64_t *save_rsp_to, uint64_t load_rsp_from, uint64_t pml4_pa);
;     RDI = where to write the current RSP
;     RSI = the RSP we want to switch to
;     RDX = pml4 phys addr (0 = don't touch CR3)
;
; void task_trampoline(void);
;     First entry point for a newly-spawned kernel task. The initial
;     stack was built so that r12 = entry, r13 = arg.

[BITS 64]

extern task_exit_c
extern sched_new_task

global task_switch
global task_trampoline

task_switch:
    ; Save RFLAGS + callee-save GP regs in the order task.c expects.
    ; RFLAGS must be part of the saved context: the PIT ISR calls
    ; sched_tick -> task_switch with IF=0 (interrupt gate), and without
    ; a per-task IF the disabled state leaks into the resumed task. A
    ; task that then executes hlt (idle) sleeps forever and the whole
    ; machine freezes.
    pushfq
    push    rbp
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15

    ; Save current RSP into *save_rsp_to (if non-null).
    test    rdi, rdi
    jz      .skip_save
    mov     [rdi], rsp
.skip_save:

    ; Switch stacks.
    mov     rsp, rsi

    ; Optionally swap CR3 (address space).
    test    rdx, rdx
    jz      .skip_cr3
    mov     cr3, rdx
.skip_cr3:

    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    pop     rbp
    popfq                       ; restore the new task's RFLAGS (IF)
    ret                         ; pops the saved RIP

; First dispatch into a freshly-spawned task. The task.c builder pushed
; entry into r12 and arg into r13; we move arg to rdi and call entry.
; v5.6: the switch that started it still holds the scheduler's lock
; (interrupts off): sched_new_task lets go of it, then interrupts go on.
task_trampoline:
    call    sched_new_task
    sti
    mov     rdi, r13
    call    r12
    call    task_exit_c
.dead:
    cli
    hlt
    jmp     .dead

section .note.GNU-stack noalloc noexec nowrite progbits
