; SmolOS Stage 1 Bootloader (MBR, 512 bytes)
; Loaded by BIOS at 0x7C00 in 16-bit real mode.
; Job: load Stage 2 from the boot device into 0x8000 and jump to it.
;
; v3.3: boots from a hard disk *and* from an El Torito no-emulation CD.
;
; Two things differ on a CD and both are handled here:
;
;   1. The device's native sector is 2048 bytes, not 512. We ask INT 13h
;      AH=48h for the size and express every read in device sectors.
;      The on-image layout is therefore 2048-byte aligned:
;          byte 0      stage1 (this sector; bytes 512..2047 unused)
;          byte 2048   stage2 (32 KiB)
;          byte 34816  kernel (up to 574 KiB)
;      so "stage2" is device sector 4 on a disk and device sector 1 on
;      a CD — the same bytes either way.
;
;   2. With -no-emul-boot, INT 13h LBAs address the *whole CD*, not the
;      boot image. mkisofs/xorriso's -boot-info-table writes the boot
;      image's absolute CD LBA into this sector at offset 12 (bi_file).
;      We add that base to every LBA when the sector size is 2048.
;      The table also patches offsets 8 and 16..63, so the code starts
;      at offset 64 and nothing important lives in that window.
;
; Nothing in this sector is written at run time: every variable, the
; DAP and the AH=48h result buffer live in scratch memory at 0x0700, so
; the copy of this sector still sitting at 0x7C00 when the kernel runs
; is byte-identical to build/boot.bin. Setup writes that copy to the
; hard disk.
;
; Stage2 needs the same two numbers. We leave them in a tiny parameter
; block at 0x0600 (free conventional memory, untouched by stage2's
; stack at 0x7BF0 or its page tables at 0x1000..0x6FFF):
;          0x0600  dd  base_lba     (device sectors)
;          0x0604  dw  sector_size  (512 or 2048)
;          0x0606  db  boot_drive

[BITS 16]
[ORG 0x7C00]

%define STAGE2_OFF     0x8000
%define STAGE2_BYTE    2048          ; byte offset of stage2 in the image
%define STAGE2_BYTES   (32 * 1024)   ; stage2 is 32 KiB
%define DISK_RETRIES   3
%define PARAM_BLOCK    0x0600
%define SCRATCH        0x0700        ; runtime variables (see the absolute block at the end)

    jmp     short start
    nop
    times 8-($-$$) db 0
; --- El Torito boot info table (filled in by -boot-info-table) ---------
bi_pvd:     dd 0                     ; +8   LBA of the primary volume descriptor
bi_file:    dd 0                     ; +12  LBA of this boot image on the CD
bi_length:  dd 0                     ; +16  boot image length in bytes
bi_csum:    dd 0                     ; +20  checksum of the image from byte 64
            times 64-($-$$) db 0     ; +24..63 reserved

start:
    cli
    xor     ax, ax
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     sp, 0x7C00
    sti

    mov     [boot_drive], dl
    mov     byte [last_err], 0
    mov     byte [dap], 0x10
    mov     byte [dap + 1], 0
    mov     word [dap + 4], STAGE2_OFF
    mov     word [dap + 6], 0

    mov     si, msg_boot
    call    print_str

    ; --- Native sector size of the boot device (INT 13h AH=48h) --------
    ; Hard disks report 512, El Torito no-emulation CDs report 2048.
    ; Fall back to 512 if the call fails or returns nonsense.
    mov     ah, 0x48
    mov     dl, [boot_drive]
    mov     si, drive_params
    mov     word [drive_params], 0x1E
    int     0x13
    jc      .sector_default
    mov     ax, [drive_params + 0x18]
    cmp     ax, 2048
    je      .have_size
.sector_default:
    mov     ax, 512
.have_size:
    mov     [sector_size], ax

    ; --- Base LBA: 0 on a disk, bi_file on a CD ------------------------
    xor     eax, eax
    cmp     word [sector_size], 2048
    jne     .have_base
    mov     eax, [bi_file]
.have_base:
    mov     [base_lba], eax

    ; --- DAP: LBA = base + STAGE2_BYTE/ss, count = STAGE2_BYTES/ss -----
    mov     ax, STAGE2_BYTE
    xor     dx, dx
    div     word [sector_size]
    movzx   eax, ax
    add     eax, [base_lba]
    mov     [dap + 8], eax
    mov     ax, STAGE2_BYTES
    xor     dx, dx
    div     word [sector_size]
    mov     [dap + 2], ax

    ; --- Parameter block for stage2 ------------------------------------
    mov     eax, [base_lba]
    mov     [PARAM_BLOCK], eax
    mov     ax, [sector_size]
    mov     [PARAM_BLOCK + 4], ax
    mov     al, [boot_drive]
    mov     [PARAM_BLOCK + 6], al

    ; --- Read stage 2 with INT 13h AH=42h (LBA), with retries ----------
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

; --- data (read-only) ---
msg_boot    db "SmolOS stage1", 13, 10, 0
msg_s1ok    db "stage1 ok", 13, 10, 0
msg_err     db "stage1 disk err AH=", 0
msg_crlf    db 13, 10, 0

; Everything above must stay below the MBR partition table at offset
; 446: NASM fails the build with "TIMES value is negative" otherwise.
times 446-($-$$) db 0
; Partition table (4 x 16 bytes) is written by scripts/write_mbr_part.py
; into the disk image; zero in the raw sector.
times 510-($-$$) db 0
dw 0xAA55

; --- runtime state in scratch memory (nothing here is in the sector) ---
absolute SCRATCH
boot_drive     resb 1
last_err       resb 1
sector_size    resw 1
base_lba       resd 1
; Disk Address Packet for INT 13h ext. Sector count (+2) and LBA (+8)
; are filled in once we know the device's sector size and base.
alignb 4
dap            resb 16
; Drive parameter result buffer for INT 13h AH=48h. Only the first word
; (buffer size) needs to be initialised by the caller.
alignb 4
drive_params   resb 0x1E
