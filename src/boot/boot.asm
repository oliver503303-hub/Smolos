; SmolOS Stage 1 Bootloader (MBR, 512 bytes)
; Loaded by BIOS at 0x7C00 in 16-bit real mode.
; Job: load Stage 2 from disk into 0x8000 and jump to it.
;
; Sector-size handling:
;   We query INT 13h AH=48h for the boot device's native sector size and
;   request the right number of sectors so STAGE2_BYTES gets read no matter
;   whether we're on a 512-byte HDD/IDE/floppy or a 2048-byte CD-ROM.
;
; Known limitation: with -no-emul-boot El Torito CDs, the BIOS may refuse
; the LBA read or hand back zeroed buffers because the boot file isn't
; aligned to 2048-byte CD sectors. The IDE/HDD path (make run-img,
; make run-disk) is the supported boot path. See README.

[BITS 16]
[ORG 0x7C00]

%define STAGE2_SEG     0x0000
%define STAGE2_OFF     0x8000
%define STAGE2_LBA     1
%define STAGE2_BYTES   (32 * 1024)  ; stage2 is 32 KiB
%define DISK_RETRIES   3

start:
    cli
    xor     ax, ax
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     sp, 0x7C00
    sti

    mov     [boot_drive], dl

    mov     si, msg_boot
    call    print_str

    ; --- Detect sector size of the boot device. --------------------------
    ; INT 13h AH=48h returns drive parameters into a result buffer pointed
    ; at by DS:SI. We tell the BIOS our buffer is 0x1E bytes (matches the
    ; declared size below); it will fill at least up to offset +0x18 which
    ; is the sector size. Hard disks report 512, El-Torito no-emul CD-ROMs
    ; report 2048. Fall back to 512 if the call fails.
    push    dx
    mov     ah, 0x48
    mov     dl, [boot_drive]
    mov     si, drive_params
    mov     word [drive_params], 0x1E
    int     0x13
    pop     dx
    jc      .sector_default
    mov     ax, [drive_params + 0x18]
    test    ax, ax
    jz      .sector_default
    mov     [sector_size], ax
    jmp     .have_size
.sector_default:
    mov     word [sector_size], 512
.have_size:

    ; sectors = STAGE2_BYTES / sector_size
    mov     ax, STAGE2_BYTES & 0xFFFF
    xor     dx, dx
    div     word [sector_size]
    mov     [dap + 2], ax

    ; --- Read stage 2 with INT 13h AH=42h (LBA), with retries -----------
    mov     cx, DISK_RETRIES
.read_retry:
    mov     si, dap
    mov     ah, 0x42
    mov     dl, [boot_drive]
    int     0x13
    jnc     .read_ok
    mov     [last_err], ah
    xor     ah, ah                      ; reset disk
    mov     dl, [boot_drive]
    int     0x13
    loop    .read_retry
    jmp     disk_error

.read_ok:
    mov     si, msg_s1ok
    call    print_str

    mov     dl, [boot_drive]
    jmp     0x0000:STAGE2_OFF

disk_error:
    mov     si, msg_err
    call    print_str
    mov     al, [last_err]
    call    print_hex8
    mov     si, msg_crlf
    call    print_str
hang:
    cli
    hlt
    jmp     hang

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

; Print AL as two hex digits via BIOS teletype.
print_hex8:
    pusha
    mov     bl, al
    shr     al, 4
    call    .nyb
    mov     al, bl
    and     al, 0x0F
    call    .nyb
    popa
    ret
.nyb:
    and     al, 0x0F
    cmp     al, 10
    jb      .dig
    add     al, 'A' - 10 - '0'
.dig:
    add     al, '0'
    mov     ah, 0x0E
    mov     bx, 0x0007
    int     0x10
    ret

; --- data ---
boot_drive     db 0
last_err       db 0
sector_size    dw 512

msg_boot    db "SmolOS stage1...", 13, 10, 0
msg_s1ok    db "stage1 ok", 13, 10, 0
msg_err     db "stage1 disk err AH=", 0
msg_crlf    db 13, 10, 0

; Drive parameter result buffer for INT 13h AH=48h. Only the first word
; (buffer size) needs to be initialised by the caller.
align 4
drive_params:
    times 0x1E db 0

; Disk Address Packet for INT 13h ext. Sector count at +2 is filled in
; once we know the device's native sector size.
align 4
dap:
    db 0x10              ; +0  size
    db 0                 ; +1  reserved
    dw 0                 ; +2  sectors (runtime)
    dw STAGE2_OFF        ; +4  offset
    dw STAGE2_SEG        ; +6  segment
    dq STAGE2_LBA        ; +8  LBA

; pad to 510, then magic. NASM will refuse to assemble with a
; "TIMES value is negative" error if the code+data above exceeds 510
; bytes, which gives us a build-time size check on stage1.
times 510-($-$$) db 0
dw 0xAA55
