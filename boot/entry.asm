; =============================================================================
; entry.asm — C 内核入口桩
; =============================================================================
; 为什么需要它:
;   boot.asm 用 `call KERNEL_BASE` 进入 C 内核。如果直接 call 链接器算出的
;   _kernel_main 地址，那么 kernel/ 下增删任何函数都可能让该地址变化，
;   引导器就会跳到错误位置（且通常是静默失败）。
;   把 _start 放在镜像首字节，入口地址就恒等于 KERNEL_BASE (0x9000)。
;
; 构建约束（build.ps1 会断言）:
;   1. nasm -f win32 汇编；
;   2. 链接时必须排在所有其他目标文件之前：ld ... entry.o ...
;   3. -e _start；
;   4. --image-base=0x8000（PE 首个节区落在 base+0x1000，即 0x9000）。
; =============================================================================

[BITS 32]

global _start
extern _kernel_main

section .text

_start:
    ; 由 boot.asm 的 stage2 交接而来：
    ;   CS=0x08, DS/ES/SS=0x10（4GB 平坦段），ESP=0x90000，中断已关闭
    cli

    call _kernel_main

    ; kernel_main 内部是死循环，正常不会返回。
    ; 万一返回了，就安静停机，而不是让 CPU 跑飞。
.halt:
    cli
    hlt
    jmp .halt
