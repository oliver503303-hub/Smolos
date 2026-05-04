; SmolOS Kernel Entry
;
; The kernel image starts with a 40-byte boot header (struct
; smolos_kernel_header). Stage2 verifies the magic and CRC32 of the
; whole image before jumping to entry_addr. The header fields are
; placeholders here; scripts/patch_kheader.py rewrites them with real
; values (load_addr, entry_addr, image_size, bss_start, bss_end,
; checksum) as a post-link step.
;
; .entry follows .kheader in the linker script, so _start is at
; load_addr + sizeof(header) (rounded up to the section alignment).
; Stage2 doesn't assume that — it jumps to entry_addr from the header.

[BITS 64]

extern kmain
extern __bss_start
extern __bss_end
global _start
global smolos_kernel_header

%define SMOLOS_KERNEL_VERSION 1

; ----------------------------------------------------------------------
;   Boot header — first 36 bytes of the kernel image
;
;   struct smolos_kernel_header {
;       char     magic[8];      // "SMOLKERN"
;       uint32_t version;
;       uint32_t load_addr;
;       uint32_t entry_addr;
;       uint32_t image_size;
;       uint32_t bss_start;
;       uint32_t bss_end;
;       uint32_t checksum;      // CRC32 over image with checksum=0
;   };
; ----------------------------------------------------------------------
section .kheader
smolos_kernel_header:
    db 'S','M','O','L','K','E','R','N'    ; +0  magic
    dd SMOLOS_KERNEL_VERSION              ; +8  version
    dd 0                                  ; +12 load_addr  (patched)
    dd 0                                  ; +16 entry_addr (patched)
    dd 0                                  ; +20 image_size (patched)
    dd 0                                  ; +24 bss_start  (patched)
    dd 0                                  ; +28 bss_end    (patched)
    dd 0                                  ; +32 checksum   (patched, CRC32)

section .entry
_start:
    cli
    ; ALIVE-MARKER A: First instruction in long mode. Paints 'A' (white
    ; on red) at VGA text row 1, col 0 (linear 0xB80A0). If you see this
    ; on screen, long-mode entry from stage2 succeeded.
    mov     rax, 0xB80A0
    mov     word [rax], 0x4F41

    ; Zero BSS BEFORE establishing the stack — see v1.0 commit message.
    mov     r12, rdi
    mov     rdi, __bss_start
    mov     rcx, __bss_end
    sub     rcx, rdi
    xor     eax, eax
    rep stosb

    ; ALIVE-MARKER B: BSS clear finished. 'B' at row 1, col 2.
    mov     rax, 0xB80A4
    mov     word [rax], 0x4F42

    mov     rsp, stack_top
    mov     rbp, rsp
    mov     rdi, r12                ; bootinfo pointer for kmain
    call    kmain
.halt:
    hlt
    jmp     .halt

section .bss
align 16
stack_bottom:
    resb 64*1024
stack_top:

; Mark stack as non-executable to silence ld warning.
section .note.GNU-stack noalloc noexec nowrite progbits
