; SmolOS Kernel Entry
; Linked first so the kernel binary's first byte is _start.
; Called from stage 2 in 64-bit mode with RDI = bootinfo pointer.

[BITS 64]

extern kmain
extern __bss_start
extern __bss_end
global _start

section .entry
_start:
    cli
    ; v1.0: zero BSS BEFORE establishing the stack. The previous code
    ; pushed RDI onto the (BSS-resident) stack and then `rep stosb` over
    ; the entire BSS — which silently overwrote the pushed bootinfo
    ; pointer with 0. The subsequent pop fed kmain a NULL `bi`, so
    ; bi->fb_addr was actually *(IVT[0]) = 0xF000FF53F000FF53. We just
    ; got lucky on QEMU previously (BSS was smaller and the framebuffer
    ; happened to live where the IVT pointed).
    ;
    ; We preserve RDI in R12 (callee-saved, no memory traffic) across
    ; the BSS clear, then restore it into RDI for the kmain ABI call.
    mov     r12, rdi
    mov     rdi, __bss_start
    mov     rcx, __bss_end
    sub     rcx, rdi
    xor     eax, eax
    rep stosb
    mov     rsp, stack_top
    mov     rbp, rsp
    mov     rdi, r12                ; bootinfo pointer for kmain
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
