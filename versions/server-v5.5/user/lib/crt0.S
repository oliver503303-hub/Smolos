# SmolOS user runtime — process entry.
#
# The kernel enters at _start with RDI = argument string, RSI = program
# name (both on the user stack, see proc.c) and a 16-byte aligned RSP.
# runtime_main (uwm.c) calls the application's launcher and runs the
# event loop; it never returns, but exit anyway if it does.

    .text
    .globl _start
_start:
    xor     %rbp, %rbp
    and     $-16, %rsp
    call    runtime_main
    mov     %eax, %edi
    mov     $0, %eax                # SYS_EXIT
    int     $0x80
1:  jmp     1b

    .section .note.GNU-stack,"",@progbits
