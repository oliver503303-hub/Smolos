; SmolOS — the startup page of the other cores (v5.6, srv_smp.c).
;
; A core that gets a Startup IPI with vector 0x07 begins in 16-bit real
; mode at 0x0700:0000, i.e. physical 0x7000 (a page below stage1's copy at
; 0x7C00, which Setup still reads). srv_smp.c copies this code there and
; fills its parameter block before each core's Startup IPI, one core at a
; time. The code goes 16 -> 32-bit protected mode (a small GDT of its
; own) -> 64-bit long mode on the kernel's page tables (CR3 from the
; block; they map this page 1:1), then jumps to ap_main(core) in the
; kernel on the core's own stack. ap_main loads the kernel's GDT, TSS
; and IDT.
;
; Everything here runs at 0x7000, not where the kernel was linked: the
; addresses are TRAMP_BASE + (label - ap_tramp_start).

[BITS 16]

%define TRAMP_BASE 0x7000
%define A(x) (TRAMP_BASE + ((x) - ap_tramp_start))

global ap_tramp_start
global ap_tramp_end
global ap_tramp_params

section .rodata
align 16
ap_tramp_start:
    cli
    cld
    mov     ax, cs                      ; 0x0700
    mov     ds, ax
    o32 lgdt [tr_gdtr - ap_tramp_start]
    mov     eax, cr0
    and     eax, 0x9FFFFFFF             ; CD, NW: a core starts with its caches off
    or      eax, 0x21                   ; PE, NE
    mov     cr0, eax
    jmp     dword 0x08:A(tr_pm32)

[BITS 32]
tr_pm32:
    mov     ax, 0x10
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     eax, cr4
    or      eax, 1 << 5                 ; PAE
    mov     cr4, eax
    mov     eax, [A(tr_cr3)]
    mov     cr3, eax
    mov     ecx, 0xC0000080             ; EFER
    rdmsr
    or      eax, [A(tr_efer)]           ; LME, and NXE when core 0 has it
    wrmsr
    mov     eax, cr0
    or      eax, 0x80000001             ; PG | PE: long mode (compatibility)
    mov     cr0, eax
    jmp     0x18:A(tr_lm64)

[BITS 64]
tr_lm64:
    mov     ax, 0x10
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     rsp, [abs A(tr_stack)]
    mov     rdi, [abs A(tr_core)]
    mov     rax, [abs A(tr_entry)]
    xor     rbp, rbp
    push    rbp                         ; a zero return address ends a backtrace
    jmp     rax                         ; ap_main(core): never returns

align 8
tr_gdt:
    dq 0
    dq 0x00CF9A000000FFFF               ; 0x08 32-bit code, flat
    dq 0x00CF92000000FFFF               ; 0x10 data, flat
    dq 0x00AF9A000000FFFF               ; 0x18 64-bit code
tr_gdtr:
    dw 4 * 8 - 1
    dd A(tr_gdt)

; the parameter block, filled by srv_smp.c (struct ap_params)
align 8
ap_tramp_params:
tr_cr3:   dq 0                          ; the kernel's page tables (below 4 GiB)
tr_efer:  dq 0                          ; EFER bits to set (LME, NXE)
tr_stack: dq 0                          ; the core's kernel stack (top)
tr_core:  dq 0                          ; its number (1..7)
tr_entry: dq 0                          ; ap_main
ap_tramp_end:

section .note.GNU-stack noalloc noexec nowrite progbits
