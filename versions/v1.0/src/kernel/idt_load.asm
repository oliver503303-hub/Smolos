[BITS 64]
global idt_load
idt_load:
    lidt    [rdi]
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
