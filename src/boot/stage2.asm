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
; Page tables live below stage2 (0x8000) and below stage1's stack
; (0x7BF0), well clear of the kernel image (loaded at 0x10000). PMM
; manages physical memory from 0x200000 up, so it never hands these
; frames out either.
;
; The old layout had PML4 at 0x70000, which sat squarely inside the
; kernel's BSS — a 128 KiB paint-app queue spans ~0x63000..0x83000 —
; so the moment the kernel touched that BSS the page tables got
; clobbered and the next page-walk triple-faulted.
;
; We identity-map a full 4 GiB (1 PML4 + 1 PDPT + 4 PDs) so the VBE
; linear framebuffer (typically up around 0xFD000000) is reachable.
; The page tables themselves are written from 32-bit protected mode,
; not real mode, so there are no 16-bit segment-limit gotchas.
%define PML4_ADDR       0x1000
%define PDPT_ADDR       0x2000
%define PD0_ADDR        0x3000
%define PD1_ADDR        0x4000
%define PD2_ADDR        0x5000
%define PD3_ADDR        0x6000
%define PT_REGION_BYTES 0x6000     ; 6 pages = 24 KiB
%define DISK_RETRIES    3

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

    ; Stage1 leaves DL = boot drive. Stash it; fall back to 0x80 if zero.
    mov     [boot_drive], dl
    cmp     dl, 0
    jne     .have_drive
    mov     byte [boot_drive], 0x80
.have_drive:

    ; --- Probe INT 13h Extensions (informational, non-fatal) ---
    push    dx
    mov     ah, 0x41
    mov     bx, 0x55AA
    mov     dl, [boot_drive]
    int     0x13
    pop     dx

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
    push    cx                               ; preserve outer chunk counter

    ; Per-chunk retry loop
    mov     cx, DISK_RETRIES
.retry:
    mov     si, kernel_dap
    mov     ah, 0x42
    mov     dl, [boot_drive]
    int     0x13
    jnc     .chunk_ok
    mov     [last_err], ah
    ; Reset disk before retry
    xor     ah, ah
    mov     dl, [boot_drive]
    int     0x13
    loop    .retry
    pop     cx                               ; restore stack before bailing
    jmp     load_err

.chunk_ok:
    pop     cx
    ; advance LBA by 128 and segment by 128*512/16 = 4096
    add     dword [kernel_dap+8], 128
    add     word  [kernel_dap+6], 0x1000
    loop    .kload_loop

    mov     si, msg_kok
    call    print16

    ; --- Set VESA mode ---
    call    setup_vesa

    ; --- CPU feature checks before long mode ---
    call    check_cpu

    ; --- Enter long mode ---
    mov     si, msg_lm
    call    print16
    call    enter_long_mode
    ; never returns

load_err:
    mov     si, msg_err
    call    print16
    mov     al, [last_err]
    call    print_hex8
    mov     si, msg_crlf
    call    print16
hang16:
    cli
    hlt
    jmp     hang16

; Write AL to QEMU's debug exit port (0xE9). Harmless on real BIOS (port
; reads back 0xFF on bare metal); on QEMU with -debugcon stdio it shows up
; on the host. Lets us trace boot progress without VGA capture.
dbg_putc:
    push    dx
    mov     dx, 0xE9
    out     dx, al
    pop     dx
    ret

print16:
    pusha
.np:
    lodsb
    test    al, al
    jz      .pd
    push    ax
    mov     ah, 0x0E
    mov     bx, 0x0007
    int     0x10
    pop     ax
    call    dbg_putc
    jmp     .np
.pd:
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

; ----------------------------------------------------------------------
;   CPU feature checks (CPUID present, extended leaves, long mode)
; ----------------------------------------------------------------------
check_cpu:
    pusha

    ; 1) Is CPUID supported? Toggle EFLAGS.ID (bit 21).
    pushfd
    pop     eax
    mov     ecx, eax
    xor     eax, 1 << 21
    push    eax
    popfd
    pushfd
    pop     eax
    push    ecx
    popfd
    cmp     eax, ecx
    je      .no_cpuid

    ; 2) Are CPUID extended leaves available?
    mov     eax, 0x80000000
    cpuid
    cmp     eax, 0x80000001
    jb      .no_lm

    ; 3) Long mode bit (CPUID.80000001h:EDX[29])
    mov     eax, 0x80000001
    cpuid
    test    edx, 1 << 29
    jz      .no_lm

    popa
    ret

.no_cpuid:
    mov     si, msg_nocpuid
    call    print16
    jmp     hang16
.no_lm:
    mov     si, msg_nolm
    call    print16
    jmp     hang16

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
    jmp     hang16

; ----------------------------------------------------------------------
;   Enter long mode
;
; We can't safely do the page-table setup in real mode: depending on
; whether the BIOS left segment caches in big-real ("unreal") mode, the
; CPU may enforce 16-bit (64 KiB) segment limits and refuse 32-bit
; addressing into >64 KiB memory. SeaBIOS's CD-boot path leaves us with
; stricter limits than its HDD path, which is why no-emul CD boot used
; to triple-fault while IDE/HDD boot worked.
;
; Standard fix: enter 32-bit protected mode first, do all page-table
; writes there (flat 4 GiB segments, no limit issues), then transition
; to long mode and far-jump to the 64-bit code segment.
; ----------------------------------------------------------------------
enter_long_mode:
    cli

    ; Enable A20 via fast gate (port 0x92).
    in      al, 0x92
    or      al, 2
    out     0x92, al

    ; Load GDT now so we can use its 32-bit segments.
    lgdt    [gdt_ptr]

    ; CR0.PE = 1 -> enter 32-bit protected mode
    mov     eax, cr0
    or      eax, 1
    mov     cr0, eax

    ; Far jump into PM32 code segment to flush the prefetch queue.
    jmp     CODE32_SEL:.pm32

[BITS 32]
.pm32:
    ; Load 32-bit flat data selector into all data segs.
    mov     ax, DATA32_SEL
    mov     ds, ax
    mov     es, ax
    mov     fs, ax
    mov     gs, ax
    mov     ss, ax

    ; --- Build identity-mapped page tables for first 4 GiB ---
    ; zero PML4 + PDPT + 4 PDs in one go.
    mov     edi, PML4_ADDR
    mov     ecx, PT_REGION_BYTES / 4
    xor     eax, eax
    rep stosd

    ; PML4[0] = PDPT | present | rw
    mov     eax, PDPT_ADDR
    or      eax, 0x03
    mov     edi, PML4_ADDR
    mov     [edi], eax

    ; PDPT[0..3] -> PD0..PD3, each present|rw
    mov     edi, PDPT_ADDR
    mov     eax, PD0_ADDR
    or      eax, 0x03
    mov     [edi], eax
    mov     eax, PD1_ADDR
    or      eax, 0x03
    mov     [edi+8], eax
    mov     eax, PD2_ADDR
    or      eax, 0x03
    mov     [edi+16], eax
    mov     eax, PD3_ADDR
    or      eax, 0x03
    mov     [edi+24], eax

    ; Fill 4 * 512 = 2048 PD entries with 2 MiB huge pages mapping
    ; physical 0..4 GiB. PD0_ADDR..PD3_ADDR+0xFFF is contiguous.
    mov     edi, PD0_ADDR
    mov     eax, 0x83          ; present | rw | PS (2 MiB), starting phys 0
    mov     ecx, 4 * 512
.fill_pd:
    mov     [edi], eax
    add     edi, 8
    add     eax, 0x200000      ; +2 MiB
    loop    .fill_pd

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

    ; CR0.PG = 1 (PE already set). With LME+PAE+PG -> long mode.
    mov     eax, cr0
    or      eax, 0x80000000
    mov     cr0, eax

    ; Far jump into the 64-bit code segment.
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
last_err    db 0

msg_s2          db "stage2 entered", 13, 10, 0
msg_kload       db "loading kernel...", 13, 10, 0
msg_kok         db "kernel loaded", 13, 10, 0
msg_lm          db "entering long mode", 13, 10, 0
msg_err         db "stage2 disk err AH=", 0
msg_vesa_err    db "VESA mode set failed!", 13, 10, 0
msg_nocpuid     db "no CPUID!", 13, 10, 0
msg_nolm        db "no long mode!", 13, 10, 0
msg_crlf        db 13, 10, 0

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
;   GDT — both 32-bit (used briefly for page-table setup) and 64-bit
;   (used by the kernel) flat segments.
; ----------------------------------------------------------------------
align 8
gdt_start:
    dq 0x0000000000000000  ; 0x00 null
gdt_code64:
    dq 0x00AF9A000000FFFF  ; 0x08 code64, L=1, P=1, S=1, exec/read
gdt_data64:
    dq 0x00AF92000000FFFF  ; 0x10 data64, P=1, S=1, read/write
gdt_code32:
    dq 0x00CF9A000000FFFF  ; 0x18 code32, G=1 D=1, flat 4 GiB
gdt_data32:
    dq 0x00CF92000000FFFF  ; 0x20 data32, G=1 D=1, flat 4 GiB
gdt_end:

CODE64_SEL equ gdt_code64 - gdt_start
DATA64_SEL equ gdt_data64 - gdt_start
CODE32_SEL equ gdt_code32 - gdt_start
DATA32_SEL equ gdt_data32 - gdt_start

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
