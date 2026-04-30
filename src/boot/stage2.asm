; SmolOS Stage 2 Bootloader
; Loaded by stage 1 at physical 0x8000, executed in 16-bit real mode.
; Responsibilities:
;   1. Load kernel from disk to 0x10000.
;   2. Set up a VESA linear framebuffer (1024x768x32 preferred).
;   3. Save boot info (FB addr, pitch, w, h, bpp) at 0x9000.
;   4. Enter long mode (64-bit) with identity paging.
;   5. Jump to kernel at 0x10000.

[BITS 16]
[ORG 0x8000]

%define KERNEL_LBA      65         ; sectors after stage1(1) + stage2(64)
%define KERNEL_SECTORS  1024       ; up to 512 KiB of kernel
%define KERNEL_LOAD     0x10000    ; physical load address
%define BOOTINFO_ADDR   0x9000     ; struct for kernel
%define PML4_ADDR       0x70000
%define PDPT_ADDR       0x71000
%define PD_ADDR         0x72000

stage2_start:
    cli
    xor     ax, ax
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     sp, 0x7BF0
    sti

    mov     si, msg_s2
    call    print16

    ; Re-read boot drive: stage1 stashed it at [0x7C00 + boot_drive offset]
    ; Easier: BIOS leaves DL untouched between bootloader phases on most BIOSes,
    ; but we can't rely on it. Use 0x80 as a fallback if needed.
    ; Actually stage1 saved it, but we lost ds context. Just use 0x80 (first HDD/CD).
    mov     [boot_drive], dl
    cmp     dl, 0
    jne     .have_drive
    mov     byte [boot_drive], 0x80
.have_drive:

    ; --- Load kernel ---
    mov     si, msg_kload
    call    print16

    ; Load in 8 chunks of 128 sectors (64 KiB) each = 512 KiB total.
    ; This stays under the per-call limit some BIOSes enforce on INT 13h ext.
    mov     word [kernel_dap+2], 128         ; sectors per call
    mov     word [kernel_dap+4], 0           ; offset
    mov     word [kernel_dap+6], 0x1000      ; segment -> 0x10000
    mov     dword [kernel_dap+8],  KERNEL_LBA
    mov     dword [kernel_dap+12], 0

    mov     cx, 8                            ; chunks remaining
.kload_loop:
    mov     si, kernel_dap
    mov     ah, 0x42
    mov     dl, [boot_drive]
    int     0x13
    jc      load_err

    ; advance LBA by 128 and segment by 128*512/16 = 4096
    add     dword [kernel_dap+8], 128
    add     word  [kernel_dap+6], 0x1000
    loop    .kload_loop

    mov     si, msg_ok
    call    print16

    ; --- Set VESA mode ---
    call    setup_vesa

    ; --- Enter long mode ---
    call    enter_long_mode
    ; never returns

load_err:
    mov     si, msg_err
    call    print16
.hang:
    hlt
    jmp     .hang

print16:
    pusha
.np:
    lodsb
    test    al, al
    jz      .pd
    mov     ah, 0x0E
    mov     bx, 0x0007
    int     0x10
    jmp     .np
.pd:
    popa
    ret

; ----------------------------------------------------------------------
;   VESA setup
; ----------------------------------------------------------------------
setup_vesa:
    pusha

    ; Try preferred mode list: 1024x768x32, 800x600x32, 1024x768x24, 800x600x24
    mov     si, mode_list
.next_mode:
    lodsw                       ; AX = candidate mode
    test    ax, ax
    jz      .vesa_fail
    mov     [try_mode], ax

    ; Get mode info  AX=4F01h, CX=mode, ES:DI=buffer
    mov     ax, 0x4F01
    mov     cx, [try_mode]
    mov     di, vbe_mode_info
    int     0x10
    cmp     ax, 0x004F
    jne     .next_mode

    ; Verify LFB available (attributes bit 7 = 0x80)
    mov     ax, [vbe_mode_info]      ; ModeAttributes
    test    ax, 0x80
    jz      .next_mode

    ; Verify bpp matches expected (we want 32 or 24)
    mov     al, [vbe_mode_info + 25] ; BitsPerPixel
    cmp     al, 32
    je      .ok_bpp
    cmp     al, 24
    je      .ok_bpp
    jmp     .next_mode
.ok_bpp:

    ; Set the mode with LFB bit (bit 14 = 0x4000)
    mov     ax, 0x4F02
    mov     bx, [try_mode]
    or      bx, 0x4000
    int     0x10
    cmp     ax, 0x004F
    jne     .next_mode

    ; --- Save bootinfo struct at 0x9000 ---
    ; struct layout (matches kernel boot_info_t):
    ;   u64 fb_addr     @0
    ;   u32 pitch       @8
    ;   u32 width       @12
    ;   u32 height      @16
    ;   u32 bpp         @20
    ;   u32 reserved    @24

    mov     di, BOOTINFO_ADDR

    ; fb_addr (PhysBasePtr at vbe_mode_info+40, 32-bit)
    mov     eax, [vbe_mode_info + 40]
    mov     [di], eax
    mov     dword [di+4], 0          ; high 32 bits of fb_addr = 0

    ; pitch (BytesPerScanLine at vbe_mode_info+16, 16-bit)
    movzx   eax, word [vbe_mode_info + 16]
    mov     [di+8], eax

    ; width (XResolution at vbe_mode_info+18, 16-bit)
    movzx   eax, word [vbe_mode_info + 18]
    mov     [di+12], eax

    ; height (YResolution at vbe_mode_info+20, 16-bit)
    movzx   eax, word [vbe_mode_info + 20]
    mov     [di+16], eax

    ; bpp (BitsPerPixel at vbe_mode_info+25, 8-bit)
    movzx   eax, byte [vbe_mode_info + 25]
    mov     [di+20], eax

    mov     dword [di+24], 0

    popa
    ret

.vesa_fail:
    mov     si, msg_vesa_err
    call    print16
.hang:
    hlt
    jmp     .hang

; ----------------------------------------------------------------------
;   Enter long mode
; ----------------------------------------------------------------------
enter_long_mode:
    ; Disable interrupts
    cli

    ; Enable A20 via fast gate (port 0x92)
    in      al, 0x92
    or      al, 2
    out     0x92, al

    ; --- Build identity-mapped page tables for first 1 GiB ---
    ; PML4[0] -> PDPT
    ; PDPT[0] -> PD
    ; PD[0..511] -> 2 MiB pages 0..1GB (PS=1)

    ; zero PML4, PDPT, PD (4 KiB each)
    mov     edi, PML4_ADDR
    mov     ecx, (3 * 4096) / 4
    xor     eax, eax
    rep stosd

    ; PML4[0] = PDPT | present | rw
    mov     eax, PDPT_ADDR
    or      eax, 0x03
    mov     edi, PML4_ADDR
    mov     [edi], eax

    ; PDPT[0] = PD | present | rw
    mov     eax, PD_ADDR
    or      eax, 0x03
    mov     edi, PDPT_ADDR
    mov     [edi], eax

    ; PD entries: 512 entries, each maps a 2 MiB huge page
    mov     edi, PD_ADDR
    mov     eax, 0x83          ; present | rw | PS (2 MiB)
    mov     ecx, 512
.fill_pd:
    mov     [edi], eax
    add     edi, 8
    add     eax, 0x200000      ; +2 MiB
    loop    .fill_pd

    ; Load GDT
    lgdt    [gdt_ptr]

    ; CR4.PAE = 1
    mov     eax, cr4
    or      eax, 1 << 5
    mov     cr4, eax

    ; CR3 = PML4
    mov     eax, PML4_ADDR
    mov     cr3, eax

    ; EFER.LME = 1
    mov     ecx, 0xC0000080
    rdmsr
    or      eax, 1 << 8
    wrmsr

    ; CR0.PG | CR0.PE
    mov     eax, cr0
    or      eax, 0x80000001
    mov     cr0, eax

    ; far jump to 64-bit code segment
    jmp     CODE64_SEL:long_mode_entry

[BITS 64]
long_mode_entry:
    mov     ax, DATA64_SEL
    mov     ds, ax
    mov     es, ax
    mov     fs, ax
    mov     gs, ax
    mov     ss, ax

    mov     rsp, 0x7C00         ; reuse low memory as stack temporarily
    mov     rbp, rsp

    ; Pass bootinfo pointer in RDI (System V AMD64 first arg)
    mov     rdi, BOOTINFO_ADDR

    ; Jump to kernel entry
    mov     rax, KERNEL_LOAD
    jmp     rax

[BITS 16]

; ----------------------------------------------------------------------
;   Data
; ----------------------------------------------------------------------
boot_drive  db 0
try_mode    dw 0

msg_s2          db "Stage2 entered", 13, 10, 0
msg_kload       db "Loading kernel...", 13, 10, 0
msg_ok          db "OK", 13, 10, 0
msg_err         db "Disk error!", 13, 10, 0
msg_vesa_err    db "VESA mode set failed!", 13, 10, 0

; Preferred VBE modes (zero-terminated)
;   0x118 = 1024x768x24
;   0x115 = 800x600x24
;   0x111 = 640x480x16
;   0x112 = 640x480x24
align 2
mode_list:
    dw 0x118
    dw 0x115
    dw 0x112
    dw 0x111
    dw 0

align 4
kernel_dap:
    db 0x10                ; +0  size
    db 0                   ; +1  reserved
    dw KERNEL_SECTORS      ; +2  sectors (overwritten at runtime)
    dw 0x0000              ; +4  offset
    dw 0x1000              ; +6  segment -> 0x10000 linear
    dq KERNEL_LBA          ; +8  LBA

; ----------------------------------------------------------------------
;   GDT for long mode
; ----------------------------------------------------------------------
align 8
gdt_start:
    dq 0x0000000000000000  ; null
gdt_code64:                ; 0x08
    dq 0x00AF9A000000FFFF  ; code, L=1, P=1, S=1, type=exec/read
gdt_data64:                ; 0x10
    dq 0x00AF92000000FFFF  ; data, P=1, S=1, type=read/write
gdt_end:

CODE64_SEL equ gdt_code64 - gdt_start
DATA64_SEL equ gdt_data64 - gdt_start

gdt_ptr:
    dw gdt_end - gdt_start - 1
    dq gdt_start

; ----------------------------------------------------------------------
;   VBE mode info buffer (256 bytes)
; ----------------------------------------------------------------------
align 4
vbe_mode_info:
    times 256 db 0

; pad stage2 to a fixed size so we know where the kernel starts on disk
times (64*512) - ($ - $$) db 0
