; SmolOS Stage 1 Bootloader (MBR, 512 bytes)
; Loaded by BIOS at 0x7C00 in 16-bit real mode.
; Job: load Stage 2 from disk into 0x8000 and jump to it.

[BITS 16]
[ORG 0x7C00]

%define STAGE2_SEG   0x0000
%define STAGE2_OFF   0x8000
%define STAGE2_LBA   1
%define STAGE2_SECTORS 64        ; 32 KiB of stage2 (plenty)

start:
    cli
    xor     ax, ax
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     sp, 0x7C00
    sti

    mov     [boot_drive], dl

    ; Print "SmolOS"
    mov     si, msg_boot
    call    print_str

    ; Read stage 2 with INT 13h AH=42h (LBA extension)
    mov     si, dap
    mov     ah, 0x42
    mov     dl, [boot_drive]
    int     0x13
    jc      disk_error

    mov     si, msg_ok
    call    print_str

    ; Jump to stage 2
    jmp     0x0000:STAGE2_OFF

disk_error:
    mov     si, msg_err
    call    print_str
.hang:
    hlt
    jmp     .hang

; --- helpers ---
print_str:
    pusha
.next:
    lodsb
    test    al, al
    jz      .done
    mov     ah, 0x0E
    mov     bx, 0x0007
    int     0x10
    jmp     .next
.done:
    popa
    ret

; --- data ---
boot_drive  db 0
msg_boot    db "SmolOS booting...", 13, 10, 0
msg_ok      db "Stage1 OK", 13, 10, 0
msg_err     db "Stage1 disk err!", 13, 10, 0

; Disk Address Packet for INT 13h ext
align 4
dap:
    db 0x10              ; size of DAP
    db 0                 ; reserved
    dw STAGE2_SECTORS    ; sectors to read
    dw STAGE2_OFF        ; offset
    dw STAGE2_SEG        ; segment
    dq STAGE2_LBA        ; starting LBA

; pad to 510, then magic
times 510-($-$$) db 0
dw 0xAA55
