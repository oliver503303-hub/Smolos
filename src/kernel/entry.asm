; SmolOS Kernel Entry
; Linked first so the kernel binary's first byte is _start.
; Called from stage 2 in 64-bit mode with RDI = bootinfo pointer.

[BITS 64]

extern kmain
global _start

section .entry
_start:
    cli
    mov     rsp, stack_top
    mov     rbp, rsp
    ; rdi already holds bootinfo from stage 2
    call    kmain
.halt:
    hlt
    jmp     .halt

section .bss
align 16
stack_bottom:
    resb 64*1024
stack_top:

; Mark stack as non-executable to silence ld warning.
section .note.GNU-stack noalloc noexec nowrite progbits
