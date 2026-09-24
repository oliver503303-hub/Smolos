; SmolOS — load GDT and reload segment registers / TR.
;
; void gdt_flush(uint64_t gdtr_addr, uint16_t code_sel, uint16_t data_sel)
;     RDI = pointer to gdt_ptr_t (10 bytes: limit:2, base:8)
;     SI  = code selector
;     DX  = data selector
; void tss_flush(uint16_t tss_sel)
;     DI = TSS selector

[BITS 64]

global gdt_flush
global tss_flush

gdt_flush:
    lgdt    [rdi]

    ; reload data segment registers
    mov     ax, dx
    mov     ds, ax
    mov     es, ax
    mov     fs, ax
    mov     gs, ax
    mov     ss, ax

    ; reload CS via a far return: push code_sel, push retaddr, retfq
    movzx   rax, si
    push    rax
    lea     rax, [rel .reload_cs]
    push    rax
    retfq
.reload_cs:
    ret

tss_flush:
    mov     ax, di
    ltr     ax
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
