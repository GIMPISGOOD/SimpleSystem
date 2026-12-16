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
;
; -----------------------------------------------------------------------------
; x87 FPU 上下文（阶段 25）
;
; 内核自己不做浮点，但用户程序可以做，所以每个进程的 PCB 里都有一份 108 字节的
; x87 镜像（process_t.fpu_state，112 字节、16 字节对齐）。调度器
; （kernel/proc/proc.c 的 sched_switch_to）在每次 switch_to 之前调用：
;
;     fpu_save(&prev->fpu_state);      ; fnsave：把当前 x87 存走并复位
;     fpu_restore(&next->fpu_state);   ; frstor：把下一个进程的镜像装进 CPU
;     switch_to(&prev->esp, next->esp)
;
; 为什么必须放在 switch_to 之前：新进程第一次被切进来时，switch_to 的 ret 直接
; 落到 proc_bootstrap，不会返回 C 调用点；被恢复的进程也是从 switch_to 的 ret
; 接着往下跑。内核从 switch_to 前后到 iretd 之间都没有浮点指令，所以 restore
; 好的状态会原样留到用户态。
;
; fnsave 在 32 位保护模式下保存 108 字节（16 位模式下是 94 字节）；这些指令必须
; 跑在 CR0.EM=0、CR0.TS=0 下——main.c 在 proc_init 之前就把这三位设好了。
; 这三个函数只在调度切换点被调用，中断/异常路径不重复保存。
; =============================================================================

[BITS 32]

global _switch_to
global _proc_bootstrap
global _fpu_save
global _fpu_restore
global _fpu_init_state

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
;
; x87 状态不在这里保存/恢复：由调用者（proc.c 的 sched_switch_to）在调用前做
; fpu_save/fpu_restore。这里只碰整数寄存器、eflags 和 esp。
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
; x87 上下文原语（cdecl：参数在 [esp+4]；win32 目标文件符号带前导下划线）
;
;   void fpu_save(void *state)          —— fnsave [state]
;   void fpu_restore(const void *state) —— frstor [state]
;   void fpu_init_state(void *state)    —— fninit 后 fnsave [state]
;
; 只由 kernel/proc/proc.c 的调度切换点调用；内核自身不执行任何 x87 运算指令。
; state 指向 process_t.fpu_state（112 字节、16 字节对齐），fnsave 只写前 108 字节。
; -----------------------------------------------------------------------------
_fpu_save:
    mov eax, [esp + 4]
    fnsave [eax]                    ; 存 108 字节并复位 x87（fnsave 的语义）
    ret

_fpu_restore:
    mov eax, [esp + 4]
    frstor [eax]                    ; 从 108 字节镜像恢复 x87
    ret

_fpu_init_state:
    mov eax, [esp + 4]
    fninit                          ; 复位为默认状态（控制字 0x037F，异常全屏蔽）
    fnsave [eax]                    ; 把默认状态存成一份合法镜像（同时再次复位）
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
