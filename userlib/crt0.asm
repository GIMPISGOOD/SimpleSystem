; =============================================================================
; crt0.asm — 用户程序的入口桩（M5a-2）
; =============================================================================
; 内核把程序装好之后，从 PE 的 AddressOfEntryPoint 开始执行，也就是这里的
; _program_entry。它做三件事：
;
;   1. 从栈上取 argc / argv（内核在建进程时摆好的布局）：
;
;        esp -> [argc][argv[0]][argv[1]]...[NULL][  字符串  ]
;
;   2. 调用 C 的 main(argc, argv)；
;   3. 把 main 的返回值通过 SYS_EXIT 交给内核。
;
; 于是应用程序可以写普通的 int main(int argc, char **argv)，用 return 结束，
; 不需要知道自己跑在 ring 3、也不需要知道 program_entry 这个名字。
;
; 为什么入口符号还叫 _program_entry 而不是 _start：链接脚本用 -e _program_entry，
; 这个名字从 M1 起就是约定；换成 crt0 之后它只是"启动桩"，语义没变。
; =============================================================================

[BITS 32]

global _program_entry
extern _main

SYS_EXIT equ 1

section .text

_program_entry:
    mov eax, [esp]              ; argc
    lea ebx, [esp + 4]          ; argv（指向指针数组的第一个元素）

    push ebx                    ; main(argc, argv)（cdecl，从右往左压）
    push eax
    call _main
    add esp, 8

    ; sys_exit(main 的返回值)
    mov ebx, eax
    mov eax, SYS_EXIT
    int 0x80

    ; 正常不会到这里：SYS_EXIT 不会返回。真到了就原地停住，别让 CPU 跑飞。
.halt:
    jmp .halt
