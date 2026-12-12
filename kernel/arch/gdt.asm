; =============================================================================
; gdt.asm — 装载 GDT 与 TSS
; =============================================================================
; C 侧（kernel/arch/gdt.c）负责拼描述符，这里只做 CPU 相关的两件事：
;   1. lgdt 之后必须用远跳转重新装载 cs——段选择子不能直接 mov 进 cs；
;   2. tr 只能用 ltr 装载。
;
; 命名约定：跨语言符号在汇编里写成 _name（GCC 会给 C 符号加前导下划线）。
; =============================================================================

[BITS 32]

global _gdt_flush
global _tss_flush

KERNEL_CODE_SEL equ 0x08
KERNEL_DATA_SEL equ 0x10

section .text

; -----------------------------------------------------------------------------
; void gdt_flush(const gdt_ptr_t *descriptor)
; -----------------------------------------------------------------------------
_gdt_flush:
    mov eax, [esp + 4]
    lgdt [eax]

    ; 远跳转：把新的代码段描述符装进 cs（同时清空流水线）
    jmp KERNEL_CODE_SEL:.reload

.reload:
    mov ax, KERNEL_DATA_SEL
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    ret

; -----------------------------------------------------------------------------
; void tss_flush(uint16_t selector)
; -----------------------------------------------------------------------------
_tss_flush:
    mov ax, [esp + 4]
    ltr ax
    ret
