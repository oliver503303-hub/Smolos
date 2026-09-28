; SmolOS — Interrupt service routine stubs.
;
; For each of the 256 vectors we emit an `isrN` label. CPU exceptions that
; push an error code skip the dummy push; everything else pushes 0. Each
; stub then pushes its vector number and jumps to `isr_common`, which
; saves the GP register state and calls isr_dispatch(struct *).

[BITS 64]

extern isr_dispatch
extern irq_dispatch

global isr_stub_table

%macro ISR_NOERR 1
isr%1:
    push    qword 0          ; fake error code
    push    qword %1         ; vector
    jmp     isr_common
%endmacro

%macro ISR_ERR 1
isr%1:
    push    qword %1         ; vector (error code already pushed by CPU)
    jmp     isr_common
%endmacro

; CPU exception vectors that push an error code:
;   8, 10, 11, 12, 13, 14, 17, 21, 29, 30
; Everything else is a no-error vector.

%assign i 0
%rep 256
%if (i == 8) || (i == 10) || (i == 11) || (i == 12) || (i == 13) || (i == 14) || (i == 17) || (i == 21) || (i == 29) || (i == 30)
    ISR_ERR i
%else
    ISR_NOERR i
%endif
%assign i i+1
%endrep

; Common path. Stack on entry:
;   ss, rsp, rflags, cs, rip   (CPU)
;   error code                 (CPU or fake)
;   vector                     (stub)
isr_common:
    ; Save all GP registers (System V order matters for the C struct).
    push    r15
    push    r14
    push    r13
    push    r12
    push    r11
    push    r10
    push    r9
    push    r8
    push    rbp
    push    rdi
    push    rsi
    push    rdx
    push    rcx
    push    rbx
    push    rax

    ; v5.6 Phase 6: the direction flag as C code expects it (clear). The
    ; code interrupted may have set it (a program's `std`, then int 0x80,
    ; a fault or a tick): the string instructions in memcpy/memset and in
    ; the copies GCC makes of structs would then run backwards. Every way
    ; into the kernel comes through here (system calls, faults, device and
    ; inter-core interrupts, NMI); iretq gives the interrupted code its own
    ; flags back.
    cld

    ; If we came from user mode (CS DPL != 0), swap to kernel data segs.
    ; (We always have valid kernel selectors in the GDT slot 0x10.)
    mov     ax, 0x10
    mov     ds, ax
    mov     es, ax

    mov     rdi, rsp                ; pointer to saved frame

    ; route IRQs (vectors 32..47) to irq_dispatch, else isr_dispatch
    mov     rax, [rsp + 15*8]       ; vector
    cmp     rax, 32
    jb      .call_isr
    cmp     rax, 47
    ja      .call_isr
    call    irq_dispatch
    jmp     .restore
.call_isr:
    call    isr_dispatch

.restore:
    pop     rax
    pop     rbx
    pop     rcx
    pop     rdx
    pop     rsi
    pop     rdi
    pop     rbp
    pop     r8
    pop     r9
    pop     r10
    pop     r11
    pop     r12
    pop     r13
    pop     r14
    pop     r15

    add     rsp, 16                 ; pop vector + error code
    iretq

; ----------------------------------------------------------------------
; Stub address table. C code reads isr_stub_table[i].
; ----------------------------------------------------------------------
section .data
align 8
isr_stub_table:
%assign i 0
%rep 256
    dq isr%+i
%assign i i+1
%endrep

section .note.GNU-stack noalloc noexec nowrite progbits
