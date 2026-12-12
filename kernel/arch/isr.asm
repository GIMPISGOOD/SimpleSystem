; =============================================================================
; isr.asm — 中断/异常入口桩
; =============================================================================
; 每个向量对应一个桩，统一压出一个与 registers_t 完全一致的栈帧，然后进入
; isr_common 调用 C 侧的 _isr_dispatch()。
;
; 注意: 本项目用 nasm -f win32 汇编，与 GCC 生成的 i386pe 目标文件链接。
;       GCC 会给 C 符号加前导下划线，所以跨语言符号在汇编里必须写成 _name。
; =============================================================================

[BITS 32]

extern _isr_dispatch
global _isr_stub_table
global _isr_spurious
global _isr_syscall

section .text

; ---- 不压错误码的向量：自己补一个 0，保持栈帧统一 ----
%macro ISR_NOERR 1
isr%1:
    push dword 0            ; 伪错误码
    push dword %1           ; 中断号
    jmp isr_common
%endmacro

; ---- CPU 已经压了错误码的向量：只补中断号 ----
%macro ISR_ERR 1
isr%1:
    push dword %1
    jmp isr_common
%endmacro

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8        ; #DF double fault
ISR_NOERR 9
ISR_ERR   10       ; #TS
ISR_ERR   11       ; #NP
ISR_ERR   12       ; #SS
ISR_ERR   13       ; #GP
ISR_ERR   14       ; #PF
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17       ; #AC
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21       ; #CP
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29       ; #VC
ISR_ERR   30       ; #SX
ISR_NOERR 31

; ---- 硬件 IRQ0~15 (重映射后对应向量 0x20~0x2F) ----
ISR_NOERR 32
ISR_NOERR 33
ISR_NOERR 34
ISR_NOERR 35
ISR_NOERR 36
ISR_NOERR 37
ISR_NOERR 38
ISR_NOERR 39
ISR_NOERR 40
ISR_NOERR 41
ISR_NOERR 42
ISR_NOERR 43
ISR_NOERR 44
ISR_NOERR 45
ISR_NOERR 46
ISR_NOERR 47

; ---- 系统调用 int 0x80 ----
; 和普通中断的唯一区别是 IDT 里这一项的 DPL=3（见 idt_set_user_gate），
; 这样 ring 3 才被允许执行 int 0x80。栈帧格式完全一样，所以复用 isr_common。
_isr_syscall:
    push dword 0
    push dword 0x80
    jmp isr_common

; 向量 48~255 本不该被触发（PIC 已全部屏蔽），指向这里便于定位问题
_isr_spurious:
    push dword 0
    push dword 0xFF
    jmp isr_common

isr_common:
    pushad                              ; edi esi ebp esp ebx edx ecx eax
    push esp                            ; 传 registers_t * 给 C
    call _isr_dispatch
    add esp, 4
    popad
    add esp, 8                          ; 丢掉中断号和错误码
    iretd

section .data
_isr_stub_table:
%assign vector 0
%rep 48
    dd isr%+vector
%assign vector vector+1
%endrep
