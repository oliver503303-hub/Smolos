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
    mov     rsp, stack_top
    mov     rbp, rsp
    ; The kernel image (boot.bin/stage2.bin/kernel.bin) only contains
    ; PROGBITS sections; .bss is left as raw memory.  QEMU zeroes RAM
    ; on power-on so the existing kernel got away with reading BSS as
    ; zero, but real hardware does not guarantee that. Zero it here
    ; before any C code runs.
    push    rdi                     ; preserve boot_info pointer
    mov     rdi, __bss_start
    mov     rcx, __bss_end
    sub     rcx, rdi
    xor     eax, eax
    rep stosb
    pop     rdi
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
