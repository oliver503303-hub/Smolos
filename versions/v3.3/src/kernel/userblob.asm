; SmolOS — embedded ring-3 user program.
;
; This is a freestanding flat blob the kernel maps into a user PML4 and
; jumps to. It uses INT 0x80 for syscalls. Build artifact: a .text
; section we copy verbatim into a user page.
;
; Registers used:
;   RAX = syscall nr
;   RDI/RSI/RDX/R10/R8 = args  (System V-ish, but R10 instead of RCX)
;   return value in RAX

[BITS 64]

%define SYS_EXIT      0
%define SYS_WRITE     1
%define SYS_GETPID    3
%define SYS_YIELD     4
%define SYS_SLEEP     5
%define SYS_FSWRITE   8
%define SYS_TIME     10
%define SYS_PUTS_GFX 11

section .userblob exec
global usertest_blob_start
global usertest_blob_end

usertest_blob_start:
_user_entry:
    ; getpid -> RAX
    mov     rax, SYS_GETPID
    int     0x80
    ; not really using the pid; it's just to prove syscalls work.

    ; print "hello from ring 3 (pid=N)" via SYS_PUTS_GFX
    lea     rdi, [rel msg_hello]
    mov     rax, SYS_PUTS_GFX
    int     0x80

    ; serial write too
    lea     rsi, [rel msg_serial]
    mov     rdi, 1                  ; fd
    mov     rdx, 28
    mov     rax, SYS_WRITE
    int     0x80

    ; persist a marker file
    lea     rdi, [rel fname]
    lea     rsi, [rel fdata]
    mov     rdx, 21
    mov     rax, SYS_FSWRITE
    int     0x80

    ; yield + final greeting
    mov     rax, SYS_YIELD
    int     0x80

    lea     rdi, [rel msg_done]
    mov     rax, SYS_PUTS_GFX
    int     0x80

    ; exit cleanly
    xor     rdi, rdi
    mov     rax, SYS_EXIT
    int     0x80

.dead:
    jmp     .dead

msg_hello:  db "[user] hello from ring 3!", 0
msg_done:   db "[user] all syscalls returned, exiting", 0
msg_serial: db "[user] writing to COM1...", 10, 0
fname:      db "user.log", 0
fdata:      db "ring-3 was here\n", 0

usertest_blob_end:

section .note.GNU-stack noalloc noexec nowrite progbits
