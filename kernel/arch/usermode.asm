; =============================================================================
; usermode.asm — ring 0 <-> ring 3 切换
; =============================================================================
; 调用链（没有调度器，所以用户程序就是一次嵌套的函数调用）：
;
;   program_run()
;       call user_enter(entry, stack_top)
;           |  记下当前 esp（指向 program_run 的返回地址）
;           |  在*当前*内核栈上构造 iret 帧：ss, esp, eflags, cs, eip
;           v
;       ring 3: program_entry
;           |
;           |  int 0x80 / SYS_EXIT
;           v
;       syscall_dispatch -> user_exit(status)
;           |  把 esp 换回记下的那个位置，然后 ret
;           v
;   program_run()     <-- 拿到退出码，继续跑内核
;
; 为什么 user_exit 不用 iretd 回到内核：iret 只会从栈帧恢复一个完整的返回现场
; （cs/eip/eflags，跨特权级时再加 ss/esp），而这里要回到的是 user_enter 的 C
; 调用者——它的栈帧还躺在内核栈下面。直接把 esp 拔回调用点再 ret，比伪造一层
; iret 帧简单，也不会在栈上留下垃圾。
;
; 另一个必须做的事：ebx/esi/edi/ebp 是 C 调用约定里的被调用者保存寄存器，
; 用户程序可以随便踩，所以进去前备份、出来时恢复，否则 program_run 的局部
; 变量会莫名其妙变成垃圾。
;
; 还有 eflags。int 0x80 用的是中断门，CPU 进来时把 IF 清掉了，平时靠 iret 恢复；
; 但 user_exit 是直接 ret 回去的，不会经过 iret，所以必须自己把进用户态之前的
; eflags 恢复回来——否则内核从此在关中断状态下跑，键盘再也不响应。
; =============================================================================

[BITS 32]

global _user_enter
global _user_exit

; GDT 选择子（见 kernel/include/gdt.h），末两位 RPL=3 表示"以 ring 3 身份请求"
USER_CS   equ 0x1B
USER_DS   equ 0x23
KERNEL_DS equ 0x10

; eflags：bit1 恒为 1；bit9 = IF，用户态要能被键盘中断打断
EFLAGS_IF  equ 0x202

section .data

; user_enter 调用点的 esp。它指向 program_run 留在栈上的返回地址。
_user_kernel_esp: dd 0

; 被调用者保存寄存器的备份：edi, esi, ebx, ebp
_user_saved_regs: dd 0, 0, 0, 0

; user_enter 之前的内核 eflags（主要是 IF），user_exit 负责恢复
_user_saved_eflags: dd 0

section .text

; -----------------------------------------------------------------------------
; int user_enter(uint32_t entry, uint32_t stack_top)
; -----------------------------------------------------------------------------
_user_enter:
    mov [_user_saved_regs + 0], edi
    mov [_user_saved_regs + 4], esi
    mov [_user_saved_regs + 8], ebx
    mov [_user_saved_regs + 12], ebp

    pushfd
    pop edx
    mov [_user_saved_eflags], edx

    ; 从这里到 iretd 之间不该被中断：下面会把 ds/es 换成用户段，
    ; 而这段窗口里的中断处理程序是内核代码。iretd 帧里的 IF=1 会在
    ; 进入 ring 3 的同时把中断打开。
    cli

    mov eax, [esp + 4]              ; entry
    mov ecx, [esp + 8]              ; stack_top
    mov [_user_kernel_esp], esp     ; 退出时回到这里

    ; ---- iret 帧，压栈顺序与 CPU 出栈顺序相反 ----
    push dword USER_DS              ; ss
    push dword ecx                  ; esp（用户栈顶）
    push dword EFLAGS_IF            ; eflags
    push dword USER_CS              ; cs
    push dword eax                  ; eip（入口地址）

    ; 数据段也切到用户段。ss 不动：iret 之前的压栈还在内核栈上。
    mov dx, USER_DS
    mov ds, dx
    mov es, dx
    mov fs, dx
    mov gs, dx

    iretd                           ; 这一条之后就在 ring 3 了

; -----------------------------------------------------------------------------
; void user_exit(int status)  —— 不返回
; -----------------------------------------------------------------------------
_user_exit:
    mov eax, [esp + 4]              ; status，稍后作为 user_enter 的返回值

    ; 先把段寄存器换回内核段：下面要访问的全局变量属于内核
    mov dx, KERNEL_DS
    mov ds, dx
    mov es, dx
    mov fs, dx
    mov gs, dx

    mov esp, [_user_kernel_esp]     ; 丢弃 int 0x80 的整个栈帧

    mov edi, [_user_saved_regs + 0]
    mov esi, [_user_saved_regs + 4]
    mov ebx, [_user_saved_regs + 8]
    mov ebp, [_user_saved_regs + 12]

    push dword [_user_saved_eflags]  ; 恢复 IF 等标志位（中断门把它清掉了）
    popfd

    ret                             ; 回到 program_run，eax = 退出码
