; SmolOS Stage 2 Bootloader
; Loaded by stage 1 at physical 0x8000, executed in 16-bit real mode.
; Responsibilities:
;   1. Load kernel from disk to a low buffer at 0x10000 (BIOS INT 13h
;      can only reach <1 MiB).
;   2. Verify the SmolOS kernel boot header (magic + version) in real mode.
;   3. Set up a VESA linear framebuffer (1024x768x32 preferred).
;   4. Save boot info (FB addr, pitch, w, h, bpp) at 0x0C00 (v3.3; was
;      0x9000, inside this image's padding, which Setup now installs).
;   5. Enter 32-bit protected mode and verify the CRC32 over the kernel
;      image (with the checksum field zeroed during the compute).
;   6. Copy the kernel from 0x10000 up to its real load address (read
;      from the header — currently 0x100000) using flat 32-bit segments.
;   7. Build identity page tables, switch to long mode, and jump to the
;      entry_addr field of the boot header.
;
; The header layout MUST match struct smolos_kernel_header in
; src/kernel/entry.asm / scripts/patch_kheader.py:
;
;   off  size  field
;   0    8     magic[8]   "SMOLKERN"
;   8    4     version
;   12   4     load_addr
;   16   4     entry_addr
;   20   4     image_size  (bytes in the file, BSS NOT included)
;   24   4     bss_start
;   28   4     bss_end
;   36   4     checksum    (CRC32 over image with this field = 0)
;
; v5.6: version 2 is a compressed kernel (scripts/lz4k.py): the same
; header, then at +36 the size of the plain image and at +40 the plain
; image (with its own version-1 header) as an LZ4 block. The CRC covers
; the compressed file; the plain image is unpacked to load_addr and its
; own CRC checked before it runs. The kernel may so outgrow the load
; window below.

[BITS 16]
[ORG 0x8000]

%define KERNEL_BYTE     34816      ; byte offset of the kernel in the image (2048 + 32 KiB)
%define PARAM_BLOCK     0x0600     ; stage1 leaves {dd base_lba, dw sector_size, db drive} here
%define SCRATCH_BASE    0x0800     ; stage2's runtime variables (absolute block at the end)
%define SCRATCH_SIZE    0x0800     ; ..0x0FFF; page tables start at 0x1000
%define CHUNK_BYTES     65536      ; one INT 13h read
%define TAIL_BYTES      64512      ; last read: 0x90000..0x9FBFF, just under the EBDA
; Load window: 8 chunks of 64 KiB + 1 tail chunk of 63 KiB (126 disk
; sectors, or 31 CD sectors = 62 KiB) = up to 575 KiB (574 KiB from a
; CD), filling 0x10000..0x9FBFF. The tail chunk stops
; just below the EBDA (0x9FC00 on QEMU/SeaBIOS, see the e820 map) so
; INT 13h never scribbles over BIOS-owned memory. verify_header16
; rejects any kernel whose image_size exceeds this window — without
; that check the CRC pass would run over never-loaded garbage and the
; boot died in the invisible pm32 checksum halt.
%define KERNEL_SECTORS  1150       ; total sectors the loader can pull in
%define KERNEL_MAX_BYTES (KERNEL_SECTORS * 512)
%define KERNEL_BUFFER   0x10000    ; low-memory load buffer (real-mode reachable)
%define BOOTINFO_ADDR   0x0C00     ; struct for kernel (v3.3: moved out of the stage2 image area)

; v1.3 P1: BIOS E820 memory map. We dump the BIOS view of physical RAM
; into a fixed buffer right after the bootinfo struct so the kernel can
; build its PMM bitmap from real holes instead of assuming flat 1 GiB.
;
; Each entry is 24 bytes (ACPI 3.0+ extended size). MMAP_MAX entries fit
; in 768 bytes — well clear of stage2 (0x8000..0x10000) and the kernel
; load buffer at 0x10000.
%define MMAP_ADDR       0x0D00     ; ..0x0FFF: 32 entries x 24 bytes
%define MMAP_MAX        32
%define MMAP_ENTRY_SZ   24
; Page tables live below stage2 (0x8000) and below stage1's stack
; (0x7BF0), well clear of the kernel low buffer (0x10000) and the final
; kernel load address (0x100000). PMM manages physical memory from
; 0x400000 up, so it never hands these frames out either.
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

; Boot header field offsets within the kernel image at KERNEL_BUFFER.
; Total header size is 36 bytes: 8-byte magic + 7 contiguous u32 fields.
%define KH_MAGIC        0
%define KH_VERSION      8
%define KH_LOAD_ADDR    12
%define KH_ENTRY_ADDR   16
%define KH_IMAGE_SIZE   20
%define KH_BSS_START    24
%define KH_BSS_END      28
%define KH_CHECKSUM     32
%define KH_SIZE         36
%define KH_RAW_SIZE     36         ; v5.6, version 2: the plain image's size
%define KH2_SIZE        40         ; version 2: the LZ4 block starts here

stage2_start:
    cli
    xor     ax, ax
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     sp, 0x7BF0
    sti

    ; v3.3: every variable stage2 writes lives in scratch memory at
    ; 0x0800..0x0FFF, not in this image, so the copy of stage2 at 0x8000
    ; stays byte-identical to build/stage2.bin for Setup to install.
    push    dx
    mov     di, SCRATCH_BASE
    mov     cx, SCRATCH_SIZE
    xor     al, al
    rep     stosb
    pop     dx
    mov     byte  [kernel_dap], 0x10
    mov     word  [sector_size], 512
    mov     word  [paras_per_sector], 32
    mov     word  [chunk_sectors], 128
    mov     word  [tail_sectors], 126
    mov     dword [window_bytes], KERNEL_MAX_BYTES

    mov     si, msg_s2
    call    print16

    ; Stage1 leaves DL = boot drive. Stash it; fall back to 0x80 if zero.
    mov     [boot_drive], dl
    cmp     dl, 0
    jne     .have_drive
    mov     byte [boot_drive], 0x80
.have_drive:

    ; v3.3: stage1's parameter block — device sector size (512 on a
    ; disk, 2048 on an El Torito CD) and the base LBA of the boot image
    ; (0 on a disk, the image's CD LBA from the boot info table).
    ; Everything the loader reads is expressed in device sectors.
    mov     eax, [PARAM_BLOCK]
    mov     [base_lba], eax
    mov     ax, [PARAM_BLOCK + 4]
    cmp     ax, 2048
    je      .ss_ok
    mov     ax, 512
.ss_ok:
    mov     [sector_size], ax
    ; sectors per 64 KiB chunk, sectors in the tail, paragraphs per sector
    mov     ax, CHUNK_BYTES >> 4
    xor     dx, dx
    mov     cx, [sector_size]
    shr     cx, 4                   ; sector_size / 16 (paragraphs)
    mov     [paras_per_sector], cx
    div     cx                      ; (65536/16) / (ss/16) = 65536/ss
    mov     [chunk_sectors], ax
    mov     ax, TAIL_BYTES >> 4
    xor     dx, dx
    div     cx
    mov     [tail_sectors], ax
    ; bytes the loader will actually pull in = 8 chunks + tail
    movzx   eax, word [tail_sectors]
    movzx   ecx, word [sector_size]
    mul     ecx
    add     eax, 8 * CHUNK_BYTES
    mov     [window_bytes], eax

    ; --- Probe INT 13h Extensions (informational, non-fatal) ---
    push    dx
    mov     ah, 0x41
    mov     bx, 0x55AA
    mov     dl, [boot_drive]
    int     0x13
    pop     dx

    ; --- Walk INT 15h E820 to capture the BIOS memory map. Done before
    ; --- VESA / long-mode setup so we never lose real-mode access.
    call    do_e820

    ; --- Load kernel into low buffer ---
    mov     si, msg_kload
    call    print16

    ; Load in 8 chunks of 128 sectors (64 KiB) each, then one tail chunk
    ; of 126 sectors — 1150 sectors = 575 KiB total, ending at 0x9FBFF,
    ; just under the EBDA. 128-sector chunks stay under the per-call
    ; limit some BIOSes enforce on INT 13h ext.
    mov     ax, [chunk_sectors]
    mov     [kernel_dap+2], ax               ; sectors per call
    mov     word [kernel_dap+4], 0           ; offset
    mov     word [kernel_dap+6], 0x1000      ; segment -> 0x10000
    mov     ax, KERNEL_BYTE >> 4
    xor     dx, dx
    div     word [paras_per_sector]          ; KERNEL_BYTE / sector_size
    movzx   eax, ax
    add     eax, [base_lba]
    mov     [kernel_dap+8], eax
    mov     dword [kernel_dap+12], 0

    mov     cx, 8                            ; full 64 KiB chunks
.kload_loop:
    push    cx                               ; preserve outer chunk counter
    call    read_chunk16                     ; no return on permanent failure
    pop     cx
    loop    .kload_loop

    ; Tail chunk: 126 sectors into 0x90000..0x9FBFF. read_chunk16 left
    ; the DAP's LBA/segment pointing exactly at the tail.
    mov     ax, [tail_sectors]
    mov     [kernel_dap+2], ax
    call    read_chunk16

    mov     si, msg_kok
    call    print16

    ; --- Verify boot header magic + version (real mode, easy print) ---
    call    verify_header16

    ; --- Set VESA mode ---
    call    setup_vesa

    ; --- CPU feature checks before long mode ---
    call    check_cpu

    ; --- Enter long mode ---
    mov     si, msg_lm
    call    print16
    call    enter_long_mode
    ; never returns

; ----------------------------------------------------------------------
;   load_err — pretty-print the disk failure context before halting.
;
; Format (matches the v1.3 P5 spec — one line per field so the diag is
; legible on a 80x25 BIOS console):
;
;   stage2: disk read failed
;     drive  = 0xNN
;     lba    = NNNNNNNN
;     count  = NN
;     ah     = 0xNN
;     retry  = N/3
;
; Without these fields all you got from a flaky boot was "AH=01" — fine
; for a developer who knows the DAP layout cold, useless to anyone else.
; ----------------------------------------------------------------------
load_err:
    mov     si, msg_diag_hdr
    call    print16

    mov     si, msg_diag_drive
    call    print16
    mov     al, [boot_drive]
    call    print_hex8
    mov     si, msg_crlf
    call    print16

    mov     si, msg_diag_lba
    call    print16
    mov     eax, [kernel_dap + 8]
    call    print_dec32
    mov     si, msg_crlf
    call    print16

    mov     si, msg_diag_count
    call    print16
    movzx   eax, word [kernel_dap + 2]
    call    print_dec32
    mov     si, msg_crlf
    call    print16

    mov     si, msg_diag_ah
    call    print16
    mov     al, [last_err]
    call    print_hex8
    mov     si, msg_crlf
    call    print16

    mov     si, msg_diag_retry
    call    print16
    movzx   eax, byte [retry_no]
    call    print_dec32
    mov     al, '/'
    call    print_char
    movzx   eax, byte [disk_retry_max]
    call    print_dec32
    mov     si, msg_crlf
    call    print16

hang16:
    cli
    hlt
    jmp     hang16

; ----------------------------------------------------------------------
;   read_chunk16 — read the chunk described by kernel_dap, with retries.
;
; Uses [kernel_dap+2] (sector count) as set by the caller. On success,
; advances the DAP's LBA by the count and the segment by count*32
; paragraphs so consecutive calls walk the disk linearly. On permanent
; failure (DISK_RETRIES exhausted) jumps to load_err and never returns.
; [retry_no] is left at the retry that succeeded for the diag dump.
; ----------------------------------------------------------------------
read_chunk16:
    mov     byte [retry_no], 0
.rc_retry:
    inc     byte [retry_no]
    mov     si, kernel_dap
    mov     ah, 0x42
    mov     dl, [boot_drive]
    int     0x13
    jnc     .rc_ok
    mov     [last_err], ah
    ; Reset disk before retry
    xor     ah, ah
    mov     dl, [boot_drive]
    int     0x13
    cmp     byte [retry_no], DISK_RETRIES
    jb      .rc_retry
    jmp     load_err

.rc_ok:
    ; advance LBA by sectors-read and segment by sectors*(ss/16) paragraphs
    movzx   eax, word [kernel_dap+2]
    add     [kernel_dap+8], eax
    mul     word [paras_per_sector]
    add     [kernel_dap+6], ax
    ret

; ----------------------------------------------------------------------
;   Boot header verification (real mode, only checks magic + version).
;   CRC32 verification happens in 32-bit pmode in pm32_verify_and_copy.
;
; KERNEL_BUFFER (0x10000) is past the 16-bit offset limit of 0xFFFF, so
; we point ES at segment 0x1000 (linear 0x10000) and use small offsets.
; ----------------------------------------------------------------------
verify_header16:
    pusha
    push    es

    mov     ax, 0x1000        ; ES:0 -> linear 0x10000 = KERNEL_BUFFER
    mov     es, ax

    ; Compare magic[8] against the expected SMOLKERN bytes.
    mov     di, KH_MAGIC
    mov     si, magic_str
    mov     cx, 8
.cmp_loop:
    mov     al, [si]
    mov     ah, [es:di]
    cmp     al, ah
    jne     .bad_magic
    inc     si
    inc     di
    loop    .cmp_loop

    ; Version sanity: 1 (a plain image) or 2 (v5.6: compressed), top 16 bits zero.
    mov     ax, [es:KH_VERSION]
    cmp     ax, 1
    je      .ver_ok
    cmp     ax, 2
    jne     .bad_version
.ver_ok:
    cmp     word [es:KH_VERSION + 2], 0
    jne     .bad_version

    ; Image must fit the load window, or the CRC pass in pm32 would run
    ; over bytes the loader never read — an invisible halt once the
    ; screen is in a VBE graphics mode. Catch it here where BIOS
    ; teletype still works and the message is actually readable.
    mov     eax, [window_bytes]
    cmp     [es:KH_IMAGE_SIZE], eax
    ja      .too_big

    pop     es
    popa
    mov     si, msg_hdr_ok
    call    print16
    ret

.bad_magic:
    pop     es
    popa
    mov     si, msg_hdr_magic
    call    print16
    jmp     hang16

.bad_version:
    pop     es
    popa
    mov     si, msg_hdr_ver
    call    print16
    jmp     hang16

.too_big:
    pop     es
    popa
    mov     si, msg_hdr_size
    call    print16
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
    call    dbg_putc
    ret

; Print AL as a single character via BIOS teletype + debug port.
print_char:
    pusha
    mov     ah, 0x0E
    mov     bx, 0x0007
    int     0x10
    call    dbg_putc
    popa
    ret

; Print EAX as an unsigned 32-bit decimal. EAX==0 prints "0"; otherwise
; we strip leading zeros. We push each digit (low->high) onto the stack,
; then pop them back in reverse to produce most-significant-first order.
; NASM auto-emits the 0x66 operand-size prefix so `div ecx` works in
; 16-bit code.
print_dec32:
    pushad
    mov     ecx, 10
    xor     edi, edi          ; edi = pushed digit count
    test    eax, eax
    jnz     .loop
    push    word 0            ; EAX==0 -> single '0' digit
    inc     edi
    jmp     .emit_setup
.loop:
    test    eax, eax
    jz      .emit_setup
    xor     edx, edx
    div     ecx               ; edx = eax % 10, eax = eax / 10
    push    dx
    inc     edi
    jmp     .loop
.emit_setup:
    ; Pop and print one digit at a time. Using print_char keeps the
    ; BIOS bx/ax dance contained.
.emit_loop:
    test    edi, edi
    jz      .done
    pop     ax
    add     al, '0'
    call    print_char
    dec     edi
    jmp     .emit_loop
.done:
    popad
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
;   do_e820 — walk INT 15h E820 and store entries at MMAP_ADDR.
;
; Out:  [mmap_count] = number of entries written (0..MMAP_MAX).
;
; Each entry is 24 bytes:
;   +0  u64 base
;   +8  u64 length
;   +16 u32 type   (1 = usable RAM)
;   +20 u32 attrs  (ACPI 3.0+; we pre-zero, BIOS may overwrite)
;
; Some BIOSes return zero-length entries; we skip them. Some return CF=1
; on the *first* call meaning "E820 unsupported" — we just record 0 and
; let the kernel fall back to its legacy flat assumption.
; ----------------------------------------------------------------------
do_e820:
    pusha
    push    es

    xor     ax, ax
    mov     es, ax
    mov     di, MMAP_ADDR

    xor     ebx, ebx                      ; continuation = 0 (start)
    xor     bp, bp                        ; bp = entry count
.loop:
    ; Pre-zero the ACPI 3.0+ extended attrs so a BIOS that doesn't
    ; touch them leaves a sane "valid + non-volatile cleared" word.
    mov     dword [es:di + 20], 1
    mov     edx, 0x534D4150               ; 'SMAP'
    mov     eax, 0xE820
    mov     ecx, 24
    int     0x15
    jc      .done                         ; first-call CF=1 -> unsupported
    cmp     eax, 0x534D4150
    jne     .done
    cmp     ecx, 20
    jb      .skip                         ; bogus entry size

    ; Skip zero-length entries (common BIOS quirk).
    mov     eax, [es:di + 8]
    or      eax, [es:di + 12]
    jz      .skip

    add     di, MMAP_ENTRY_SZ
    inc     bp
    cmp     bp, MMAP_MAX
    jae     .done
.skip:
    test    ebx, ebx
    jnz     .loop
.done:
    mov     [mmap_count], bp
    pop     es
    popa
    ret

; ----------------------------------------------------------------------
;   VESA setup
;
; Walks the candidate VBE mode list and sets the first mode that returns
; a usable LFB at the requested bit depth. Falls back to setup_text_mode
; (VGA text 80x25) if no LFB mode works — this is the v1.3 P6 fallback
; that lets the kernel still come up on BIOSes that flat-out reject VBE.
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

    ; --- Save bootinfo struct at BOOTINFO_ADDR (0x0C00) ---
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

    ; flags: bit 0 = text_only. Not text mode here, so 0.
    mov     dword [di+24], 0

    ; v1.3 P1: pass the e820 map.
    mov     dword [di+28], MMAP_ADDR
    movzx   eax, word [mmap_count]
    mov     [di+32], eax
    call    store_boot_device

    popa
    ret

.vesa_fail:
    ; Don't halt — fall through to VGA text 0x03. The kernel will
    ; notice the text_only flag and skip gfx/wm.
    mov     si, msg_vesa_err
    call    print16
    popa
    jmp     setup_text_mode

; ----------------------------------------------------------------------
;   setup_text_mode — VGA text 80x25, 16 colour, framebuffer @ 0xB8000.
;
; Boot info layout in text mode:
;   fb_addr = 0xB8000   (each cell = char byte + attr byte)
;   pitch   = 160       (80 cols * 2 bytes)
;   width   = 80        (columns, NOT pixels)
;   height  = 25        (rows)
;   bpp     = 0         (signal to gfx_init that this isn't a pixel FB)
;   flags   = 1         (bit 0 = text_only)
; ----------------------------------------------------------------------
setup_text_mode:
    pusha
    ; INT 10h AH=00 AL=03: set 80x25 16-colour text mode.
    mov     ax, 0x0003
    int     0x10

    mov     di, BOOTINFO_ADDR
    mov     dword [di],     0xB8000
    mov     dword [di+4],   0
    mov     dword [di+8],   160
    mov     dword [di+12],  80
    mov     dword [di+16],  25
    mov     dword [di+20],  0
    mov     dword [di+24],  1            ; flags: text_only
    ; v1.3 P1: pass the e820 map (same as the VESA path).
    mov     dword [di+28],  MMAP_ADDR
    movzx   eax, word [mmap_count]
    mov     [di+32], eax
    call    store_boot_device
    popa
    ret

; v3.3: bootinfo +36 boot_drive, +40 boot_sector_size, +44 boot_lba_base.
; The kernel's Setup program uses these to tell a CD boot from a disk
; boot. DI = BOOTINFO_ADDR.
store_boot_device:
    movzx   eax, byte [boot_drive]
    mov     [di+36], eax
    movzx   eax, word [sector_size]
    mov     [di+40], eax
    mov     eax, [base_lba]
    mov     [di+44], eax
    ret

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

    ; --- CRC32-verify the loaded image and copy it to its real load
    ; --- address. Uses the flat 4 GiB segments we just installed.
    call    pm32_verify_and_copy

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

; ----------------------------------------------------------------------
;   pm32_verify_and_copy (32-bit)
;
; Run in 32-bit pmode with flat data segments. Verifies the boot
; header's CRC32 and then copies the image from the low buffer to its
; real load address (read from header.load_addr).
;
; On checksum mismatch: print a panic message via VGA text memory at
; 0xB8000 (we're past the BIOS calls, so INT 10h isn't an option) and
; halt. Stage2 panics are extremely rare so the diagnostic is minimal —
; just enough to tell the user the kernel was corrupted on disk.
; ----------------------------------------------------------------------
pm32_verify_and_copy:
    pushad

    ; Stash original checksum from header into ebx for compare-after.
    mov     ebx, [KERNEL_BUFFER + KH_CHECKSUM]
    ; Zero the checksum field for the compute.
    mov     dword [KERNEL_BUFFER + KH_CHECKSUM], 0

    mov     ecx, [KERNEL_BUFFER + KH_IMAGE_SIZE]
    mov     esi, KERNEL_BUFFER
    ; crc32_compute clobbers ebx (see its header), which holds the
    ; expected checksum we compare against below — preserve it across
    ; the call or the compare tests the CRC against the image's last
    ; byte and every boot dies in .crc_bad.
    push    ebx
    call    crc32_compute        ; eax = CRC
    pop     ebx

    ; Restore the checksum field for cleanliness (the kernel never reads
    ; it, but a freshly-copied image at the destination should match the
    ; on-disk image bit-for-bit).
    mov     [KERNEL_BUFFER + KH_CHECKSUM], ebx

    cmp     eax, ebx
    jne     .crc_bad

    cld
    ; v5.6: a compressed kernel (version 2) is unpacked, a plain one copied
    cmp     dword [KERNEL_BUFFER + KH_VERSION], 2
    je      .unpack

    ; --- Copy from low buffer to real load address ---
    mov     esi, KERNEL_BUFFER
    mov     edi, [KERNEL_BUFFER + KH_LOAD_ADDR]
    mov     ecx, [KERNEL_BUFFER + KH_IMAGE_SIZE]
    ; rep movsb is byte-granular; rep movsd is faster but we'd need to
    ; tail-pad. Image is small (~150 KiB), simplicity wins.
    rep     movsb

    popad
    ret

.unpack:
    ; the plain image goes to load_addr and must end where the header
    ; says, no later than the start of BSS
    mov     edi, [KERNEL_BUFFER + KH_LOAD_ADDR]
    mov     [unpack_lo], edi
    mov     eax, edi
    add     eax, [KERNEL_BUFFER + KH_RAW_SIZE]
    jc      .unpack_bad
    cmp     eax, [KERNEL_BUFFER + KH_BSS_START]
    ja      .unpack_bad
    mov     [unpack_hi], eax
    mov     esi, KERNEL_BUFFER + KH2_SIZE
    mov     edx, KERNEL_BUFFER
    add     edx, [KERNEL_BUFFER + KH_IMAGE_SIZE]
    call    lz4_unpack
    jc      .unpack_bad
    cmp     edi, [unpack_hi]
    jne     .unpack_bad
    ; the plain image's own CRC32 (its checksum field zeroed meanwhile)
    mov     esi, [unpack_lo]
    mov     ebx, [esi + KH_CHECKSUM]
    mov     dword [esi + KH_CHECKSUM], 0
    mov     ecx, [KERNEL_BUFFER + KH_RAW_SIZE]
    push    ebx
    call    crc32_compute        ; eax = CRC (clobbers ebx)
    pop     ebx
    mov     esi, [unpack_lo]
    mov     [esi + KH_CHECKSUM], ebx
    cmp     eax, ebx
    jne     .unpack_bad
    popad
    ret

.unpack_bad:
    mov     esi, msg_unpack_pm32
    jmp     .panic_pm32

.crc_bad:
    mov     esi, msg_crc_pm32
.panic_pm32:
    ; VGA text mode 80x25 lives at 0xB8000. Each cell is char + attribute
    ; byte (0x07 = light grey on black). We blast a fixed message and halt.
    ; v5.6: the screen is in a graphics mode by now, so the message also
    ; goes to COM1 (the serial log) and QEMU's debug port.
    mov     edi, 0xB8000
    mov     ah, 0x4F             ; white-on-red so it's hard to miss
.copy_msg:
    lodsb
    test    al, al
    jz      .crc_halt
    mov     [edi], al
    mov     [edi + 1], ah
    add     edi, 2
    mov     dx, 0x3F8
    out     dx, al
    mov     dx, 0xE9
    out     dx, al
    jmp     .copy_msg
.crc_halt:
    cli
    hlt
    jmp     .crc_halt

; ----------------------------------------------------------------------
;   lz4_unpack (32-bit, v5.6)
;
; In:  esi = an LZ4 block (the format lz4 writes), edx = its end,
;      edi = where the output goes, [unpack_lo] = the output's start,
;      [unpack_hi] = the output's limit
; Out: CF clear and edi = the end of the output, or CF set when the block
;      is not valid (it would read past its end, write past the limit, or
;      copy from before the output's start). Clobbers eax..esi, ebp.
; Each sequence: a token (literal count : 4, match length - 4 : 4, 15 =
; more length bytes follow, each 255 = one more), the literals, a 16-bit
; offset back into the output and the match; the last has no match.
; ----------------------------------------------------------------------
lz4_unpack:
.token:
    cmp     esi, edx
    jae     .ok
    movzx   ebx, byte [esi]         ; the token
    inc     esi
    mov     ecx, ebx
    shr     ecx, 4                  ; literal count
    call    .len
    jc      .bad
    mov     eax, esi                ; the literals are inside the block
    add     eax, ecx
    jc      .bad
    cmp     eax, edx
    ja      .bad
    mov     eax, edi                ; and fit the output
    add     eax, ecx
    jc      .bad
    cmp     eax, [unpack_hi]
    ja      .bad
    rep     movsb
    cmp     esi, edx
    jae     .ok                     ; the last sequence has no match
    lea     eax, [esi + 2]
    cmp     eax, edx
    ja      .bad
    movzx   ebp, word [esi]         ; the match offset
    add     esi, 2
    test    ebp, ebp
    jz      .bad
    mov     ecx, ebx
    and     ecx, 0x0F
    call    .len
    jc      .bad
    add     ecx, 4                  ; the match length
    mov     eax, edi                ; the match lies in what was written
    sub     eax, [unpack_lo]
    cmp     ebp, eax
    ja      .bad
    mov     eax, edi                ; and fits the output
    add     eax, ecx
    jc      .bad
    cmp     eax, [unpack_hi]
    ja      .bad
    push    esi
    mov     esi, edi
    sub     esi, ebp
    rep     movsb                   ; forwards byte by byte: an overlap repeats the pattern
    pop     esi
    jmp     .token
.ok:
    clc
    ret
.bad:
    stc
    ret
; ecx = a 4-bit length; 15: add the bytes that follow (255 = another one)
.len:
    cmp     ecx, 15
    jne     .len_ok
.len_more:
    cmp     esi, edx
    jae     .len_bad
    movzx   eax, byte [esi]
    inc     esi
    add     ecx, eax
    cmp     ecx, 0x01000000         ; 16 MiB: longer is not a kernel
    ja      .len_bad
    cmp     eax, 255
    je      .len_more
.len_ok:
    clc
    ret
.len_bad:
    stc
    ret

; ----------------------------------------------------------------------
;   crc32_compute (32-bit)
;
; In:  esi = pointer to data, ecx = byte count
; Out: eax = CRC32 (poly 0xEDB88320, IEEE 802.3 / zlib-compatible)
; Clobbers: eax, ebx, ecx, edx, esi
;
; Bit-serial implementation — no lookup table to manage in stage2's
; tight space budget. ~1.5 million cycles for a 150 KiB image; well
; under a millisecond on any post-2010 CPU.
; ----------------------------------------------------------------------
crc32_compute:
    mov     eax, 0xFFFFFFFF
.byte_loop:
    test    ecx, ecx
    jz      .done
    movzx   ebx, byte [esi]
    xor     al, bl
    mov     edx, 8
.bit_loop:
    test    eax, 1
    jz      .nocarry
    shr     eax, 1
    xor     eax, 0xEDB88320
    jmp     .next_bit
.nocarry:
    shr     eax, 1
.next_bit:
    dec     edx
    jnz     .bit_loop
    inc     esi
    dec     ecx
    jmp     .byte_loop
.done:
    not     eax
    ret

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

    ; Jump to entry_addr from the boot header. The low buffer at
    ; KERNEL_BUFFER was the *source* of the rep-movsb copy and is
    ; therefore bit-identical to the destination at load_addr — either
    ; copy holds the same header. We read from the low buffer via a
    ; register-indirect load so NASM encodes a plain disp32 ModR/M
    ; access rather than picking between moffs64 and RIP-relative for
    ; an absolute reference.
    mov     ecx, KERNEL_BUFFER + KH_ENTRY_ADDR
    mov     eax, dword [rcx]
    jmp     rax

[BITS 16]

; ----------------------------------------------------------------------
;   Data
; ----------------------------------------------------------------------
disk_retry_max   db DISK_RETRIES

msg_s2          db "stage2 entered", 13, 10, 0
msg_kload       db "loading kernel...", 13, 10, 0
msg_kok         db "kernel loaded", 13, 10, 0
msg_hdr_ok      db "kernel header ok", 13, 10, 0
msg_hdr_magic   db "stage2 panic: kernel header magic mismatch (not SMOLKERN)", 13, 10, 0
msg_hdr_ver     db "stage2 panic: kernel header version unsupported", 13, 10, 0
msg_hdr_size    db "stage2 panic: kernel image exceeds the 574 KiB load window", 13, 10, 0
msg_lm          db "entering long mode", 13, 10, 0
msg_vesa_err    db "VESA mode set failed!", 13, 10, 0
msg_nocpuid     db "no CPUID!", 13, 10, 0
msg_nolm        db "no long mode!", 13, 10, 0
msg_crlf        db 13, 10, 0

; v1.3: rich disk-failure diagnostic. One field per line so it stays
; legible on a stock 80-column BIOS console.
msg_diag_hdr    db "stage2: disk read failed", 13, 10, 0
msg_diag_drive  db "  drive  = 0x", 0
msg_diag_lba    db "  lba    = ", 0
msg_diag_count  db "  count  = ", 0
msg_diag_ah     db "  ah     = 0x", 0
msg_diag_retry  db "  retry  = ", 0

; "SMOLKERN" — compared byte-by-byte against the loaded image's first 8
; bytes. Defined as raw bytes (not a string + null) so a future renamer
; can't accidentally lengthen the magic.
magic_str       db 'S','M','O','L','K','E','R','N'

; CRC-fail message rendered into VGA text memory in 32-bit pmode (after
; we've left INT 10h territory).
msg_crc_pm32    db "stage2 panic: kernel image checksum mismatch -- corrupted disk?", 0
msg_unpack_pm32 db "stage2 panic: the compressed kernel does not unpack -- corrupted disk?", 0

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

; ----------------------------------------------------------------------
;   GDT — both 32-bit (used briefly for page-table setup) and 64-bit
;   (used by the kernel) flat segments.
; ----------------------------------------------------------------------
align 8
gdt_start:
    dq 0x0000000000000000  ; 0x00 null
gdt_code64:
    dq 0x00AF9B000000FFFF  ; 0x08 code64, L=1, P=1, S=1, exec/read, accessed
gdt_data64:
    dq 0x00AF93000000FFFF  ; 0x10 data64, P=1, S=1, read/write, accessed
gdt_code32:
    dq 0x00CF9B000000FFFF  ; 0x18 code32, G=1 D=1, flat 4 GiB, accessed
gdt_data32:
    dq 0x00CF93000000FFFF  ; 0x20 data32, G=1 D=1, flat 4 GiB, accessed
; The accessed bits are pre-set: the CPU sets them on segment load and
; would otherwise write into this image, which Setup installs verbatim.
gdt_end:

CODE64_SEL equ gdt_code64 - gdt_start
DATA64_SEL equ gdt_data64 - gdt_start
CODE32_SEL equ gdt_code32 - gdt_start
DATA32_SEL equ gdt_data32 - gdt_start

gdt_ptr:
    dw gdt_end - gdt_start - 1
    dq gdt_start

; ----------------------------------------------------------------------
;   (the VBE mode info buffer moved to scratch memory, see below)
; ----------------------------------------------------------------------

; pad stage2 to a fixed size so we know where the kernel starts on disk
times (64*512) - ($ - $$) db 0

; ----------------------------------------------------------------------
;   Runtime state — scratch memory at 0x0800..0x0FFF, zeroed at entry.
;   Nothing here occupies bytes in the stage2 image.
; ----------------------------------------------------------------------
absolute SCRATCH_BASE
boot_drive       resb 1
last_err         resb 1
retry_no         resb 1
                 resb 1
sector_size      resw 1
paras_per_sector resw 1
chunk_sectors    resw 1
tail_sectors     resw 1
try_mode         resw 1
mmap_count       resw 1
base_lba         resd 1
window_bytes     resd 1
unpack_lo        resd 1                ; v5.6: lz4_unpack's output start
unpack_hi        resd 1                ; and limit
; Disk Address Packet: +0 size(0x10) +1 reserved +2 sectors +4 offset
; +6 segment +8 LBA. Count/segment/LBA are set before every read.
alignb 4
kernel_dap       resb 16
; VBE mode info buffer (256 bytes)
alignb 4
vbe_mode_info    resb 256
