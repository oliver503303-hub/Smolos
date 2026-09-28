; tools/bochs_cpuinfo.asm: a boot sector that prints what the emulated CPU
; offers, for tools/bochs_drive.py --cpuinfo (it decodes the lines).
;
; Real mode, loaded at 0x7C00 by the BIOS from a floppy. On COM1:
;   BOCHS-CPUINFO
;   C<leaf> <subleaf> <eax> <ebx> <ecx> <edx>    (CPUID, all hex)
;   M<msr> <value>                               (RDMSR: 16 hex digits, or - on #GP)
;   END
; then it asks Bochs to quit (port 0x8900). An MSR the model does not have
; faults: vector 13 skips the RDMSR (real mode pushes no error code), so
; one boot reads every VMX capability MSR the model offers.
;
; nasm -f bin -o cpuinfo.bin tools/bochs_cpuinfo.asm

bits 16
org 0x7C00

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    mov word [13 * 4], gp_skip          ; #GP: skip the RDMSR
    mov word [13 * 4 + 2], 0
    ; COM1: 115200 8N1, FIFO on
    mov dx, 0x3FB
    mov al, 0x80
    out dx, al
    mov dx, 0x3F8
    mov al, 1
    out dx, al
    inc dx
    xor al, al
    out dx, al
    mov dx, 0x3FB
    mov al, 3
    out dx, al
    dec dx
    mov al, 0xC7
    out dx, al

    mov si, s_begin
    call puts

    mov si, leaves
.leaf:
    lodsd
    cmp eax, 0xFFFFFFFF
    je .msrs
    mov ebx, eax
    lodsd
    mov ecx, eax
    mov al, 'C'
    call putc
    mov eax, ebx
    call hex32s
    mov eax, ecx
    call hex32s
    mov eax, ebx
    push si
    cpuid
    call hex32s
    mov eax, ebx
    call hex32s
    mov eax, ecx
    call hex32s
    mov eax, edx
    call hex32s
    pop si
    call crlf
    jmp .leaf

.msrs:
    lodsd
    cmp eax, 0xFFFFFFFF
    je .done
    mov ecx, eax
    mov al, 'M'
    call putc
    mov eax, ecx
    call hex32s
    mov byte [gp_seen], 0
    rdmsr
    cmp byte [gp_seen], 0
    jne .gp
    push eax
    mov eax, edx
    call hex32
    pop eax
    call hex32
    jmp .next
.gp:
    mov al, '-'
    call putc
.next:
    call crlf
    jmp .msrs

.done:
    mov si, s_end
    call puts
    mov dx, 0x8900                      ; Bochs: "Shutdown" on this port quits
    mov si, s_shutdown
.q:
    lodsb
    test al, al
    jz .halt
    out dx, al
    jmp .q
.halt:
    hlt
    jmp .halt

gp_skip:
    push bp
    mov bp, sp
    add word [bp + 2], 2                ; RDMSR is 2 bytes
    pop bp
    mov byte [gp_seen], 1
    iret

; EAX as 8 hex digits, then a space (hex32s) or not (hex32)
hex32s:
    call hex32
    mov al, ' '
    jmp putc
hex32:
    push cx
    mov cx, 8
.d:
    rol eax, 4
    push eax
    and al, 0x0F
    add al, '0'
    cmp al, '9'
    jbe .p
    add al, 'A' - '0' - 10
.p:
    call putc
    pop eax
    loop .d
    pop cx
    ret

crlf:
    mov al, 13
    call putc
    mov al, 10
putc:
    push dx
    push ax
    mov dx, 0x3FD
.w:
    in al, dx
    test al, 0x20
    jz .w
    pop ax
    mov dx, 0x3F8
    out dx, al
    pop dx
    ret

puts:
    lodsb
    test al, al
    jz .r
    call putc
    jmp puts
.r:
    ret

gp_seen    db 0
s_begin    db "BOCHS-CPUINFO", 13, 10, 0
s_end      db "END", 13, 10, 0
s_shutdown db "Shutdown", 0

leaves:
    dd 0, 0, 1, 0, 7, 0, 0x80000000, 0, 0x80000001, 0
    dd 0x80000002, 0, 0x80000003, 0, 0x80000004, 0, 0x80000008, 0, 0x8000000A, 0
    dd 0xFFFFFFFF
msrs:
    dd 0x1B, 0x3A
    dd 0x480, 0x481, 0x482, 0x483, 0x484, 0x485, 0x486, 0x487, 0x488, 0x489
    dd 0x48A, 0x48B, 0x48C, 0x48D, 0x48E, 0x48F, 0x490, 0x491, 0x492
    dd 0xC0000080, 0xC0010114, 0xC0010117
    dd 0xFFFFFFFF

    times 510 - ($ - $$) db 0
    dw 0xAA55
