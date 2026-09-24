; SmolOS — kernel-to-user mode trampoline.
;
; user_iretq_trampoline(): the kernel side of a user task. The scheduler
; switches in via `ret` from task_switch which pops a saved RIP that
; lands here; the stack below us already has a 5-qword iretq frame:
;     RSP+0  : RIP   (user entry)
;     RSP+8  : CS    (USER_CS | 3 = 0x1B)
;     RSP+16 : RFLAGS
;     RSP+24 : RSP   (user stack top)
;     RSP+32 : SS    (USER_DS | 3 = 0x23)
;
; usermode_jump(entry, user_rsp): unconditional drop to ring 3 (used
; only if we want to bypass the scheduler entirely; not used by the
; spawn path).

[BITS 64]

global user_iretq_trampoline
global usermode_jump
extern sched_new_task

user_iretq_trampoline:
    ; v5.6: the switch that started it still holds the scheduler's lock
    ; (interrupts off; iretq turns them on). r13/r14 survive the call.
    call    sched_new_task
    ; clear data segs to user data so user code starts clean
    mov     ax, 0x23                ; USER_DS | 3
    mov     ds, ax
    mov     es, ax
    mov     fs, ax
    mov     gs, ax
    ; v4.0: task_spawn_user parked the entry arguments in r13/r14.
    mov     rdi, r13
    mov     rsi, r14
    xor     rax, rax
    xor     rbx, rbx
    xor     rcx, rcx
    xor     rdx, rdx
    xor     rbp, rbp
    xor     r8, r8
    xor     r9, r9
    xor     r10, r10
    xor     r11, r11
    xor     r12, r12
    xor     r13, r13
    xor     r14, r14
    xor     r15, r15
    iretq

usermode_jump:
    ; rdi = entry, rsi = user_rsp
    cli
    mov     ax, 0x23
    mov     ds, ax
    mov     es, ax
    mov     fs, ax
    mov     gs, ax

    push    qword 0x23              ; SS
    push    rsi                     ; RSP
    push    qword 0x202             ; RFLAGS (IF=1)
    push    qword 0x1B              ; CS
    push    rdi                     ; RIP
    iretq

section .note.GNU-stack noalloc noexec nowrite progbits
