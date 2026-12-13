; =============================================================================
; switch.asm — 内核栈之间的上下文切换（M4）
; =============================================================================
; 这个项目里"线程"的全部含义就是：一个内核栈 + 一个保存下来的 esp。
;
; 为什么只换 esp 就够：用户程序在 ring 3 被中断时，CPU 已经把它的 eip/cs/eflags/
; esp/ss 压在那**自己的**内核栈上（TSS.esp0 指过去），isr_common 又压了 pushad。
; 所以那一段栈就是完整的现场。切走时把 esp 存进 PCB；切回来时把 esp 换回去，
; 代码接着从 switch_to 里出来，一路 ret 到 isr_common 的 popad / iretd——现场自己
; 就恢复了，不需要手工搬运任何寄存器。
;
; 每个进程只有一份这样的栈（4 KiB），pid 0 用的是引导栈 0x90000。
;
; switch_to 保存的东西：eflags + ebx/esi/edi/ebp + 返回地址（在栈上）。
; eax/ecx/edx 是调用者保存的，由 C 编译器负责，汇编这边不用管。
;
; 中断：pushfd 之后立刻 cli，整个切换过程不会再被打断；恢复时 popfd 把**原来**
; 的 IF 还回去。所以从 IRQ 处理函数里切走（IF=0）和被 pid 0 主动让出（IF=1）
; 都能正确工作，各自的恢复路径自己负责收尾（用户进程靠 iretd，pid 0 靠 sti）。
; =============================================================================

[BITS 32]

global _switch_to
global _proc_bootstrap

; GDT 选择子（见 kernel/include/gdt.h），末两位 RPL=3
USER_CS equ 0x1B
USER_DS equ 0x23

section .text

; -----------------------------------------------------------------------------
; void switch_to(uint32_t *save_esp, uint32_t load_esp)
;
;   save_esp —— 把当前 esp 写到这里（PCB 的 esp 字段）
;   load_esp —— 从这里的栈继续执行
;
; 返回：当**这个**线程将来被再次切回来时，函数才返回（返回地址、eflags、
;      被调用者保存寄存器都是那时才恢复的）。
; -----------------------------------------------------------------------------
_switch_to:
    pushfd                          ; 保存 eflags
    cli                             ; 切换过程原子
    push ebp
    push ebx
    push esi
    push edi

    mov eax, [esp + 24]             ; save_esp（5 个 dword + 返回地址之后）
    mov [eax], esp
    mov esp, [esp + 28]             ; load_esp：读到之后 esp 才被覆盖

    pop edi
    pop esi
    pop ebx
    pop ebp
    popfd
    ret

; -----------------------------------------------------------------------------
; 新进程的第一次执行：从一个手工搭出来的栈开始。
;
; proc_spawn() 在进程的内核栈顶部摆好这样的布局（从低地址往高）：
;
;   edi esi ebx ebp  eflags  ret=proc_bootstrap  eip cs eflags esp ss
;   |____________ switch_to 弹掉的 ____|  |_____ iretd 弹掉的 _____|
;
; 所以 switch_to 的 ret 正好落到这里，剩下的就是把数据段换成用户段、iretd
; 掉进 ring 3。栈上的 eflags 已经预先置了 IF=1，进去就是可中断的。
; -----------------------------------------------------------------------------
_proc_bootstrap:
    mov ax, USER_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    iretd                           ; 这一条之后就在 ring 3 了
