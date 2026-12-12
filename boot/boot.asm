; =============================================================================
; boot.asm — 两阶段引导器
; =============================================================================
; 职责边界（重要：控制台输出属于内核，不属于引导器）:
;   stage1 (0x7C00, 512 字节)
;       - 建立最小实模式环境
;       - 通过 int 0x15/E820 收集物理内存布局到 E820_ADDR
;       - 写 boot_info 结构（与内核的 ABI，见 kernel/include/boot_info.h）
;       - 打开 A20
;   stage2 (0x7E00)
;       - 装 GDT、进 32 位保护模式
;       - 设栈、跳进 C 内核的 _start
;
; 关于镜像布局: oscdimg 的 El Torito "no emulation" 会把整个 boot.bin
; 连续加载到 0x7C00，因此 stage2 位于 0x7E00，kernel.bin 位于 KERNEL_BASE。
; =============================================================================

[BITS 16]
[ORG 0x7C00]

KERNEL_BASE   equ 0x9000
BOOT_INFO     equ 0x4000
E820_ADDR     equ 0x5000
E820_MAX      equ 64               ; 64*24 = 0x600，不会越过 0x7C00
BOOT_MAGIC    equ 0x544F4F42       ; 'BOOT'

; =============================================================================
; 阶段 1 —— 引导扇区
; =============================================================================
stage1:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

    mov si, msg_stage1
    call bios_print

    ; ---- 收集 E820 内存布局 ----
    mov di, E820_ADDR
    xor ebx, ebx
    mov word [e820_count], 0

.e820_loop:
    cmp word [e820_count], E820_MAX
    jae .e820_done
    mov eax, 0xE820
    mov edx, 0x534D4150            ; 'SMAP'
    mov ecx, 24
    int 0x15
    jc .e820_done
    cmp eax, 0x534D4150
    jne .e820_done

    add di, 24
    inc word [e820_count]

    test ebx, ebx
    jnz .e820_loop
.e820_done:

    ; ---- 写 boot_info（内核读取这块固定地址的数据）----
    mov dword [BOOT_INFO + 0], BOOT_MAGIC
    movzx eax, word [e820_count]
    mov [BOOT_INFO + 4], eax
    mov dword [BOOT_INFO + 8], E820_ADDR
    mov dword [BOOT_INFO + 12], KERNEL_BASE

    ; ---- 打开 A20 地址线 ----
    in  al, 0x92
    or  al, 0x02
    and al, 0xFE
    out 0x92, al

    jmp 0x7E00                     ; 进入 stage2

; 用 BIOS 电传方式打印 DS:SI 处的字符串
bios_print:
    lodsb
    test al, al
    jz .done
    mov ah, 0x0E
    mov bh, 0
    int 0x10
    jmp bios_print
.done:
    ret

msg_stage1: db "Stage 1: memory map collected", 13, 10, 0
e820_count: dw 0

times 510 - ($ - $$) db 0
dw 0xAA55

; =============================================================================
; 阶段 2 —— 保护模式与内核交接（加载地址 0x7E00）
; =============================================================================
stage2:
[BITS 16]
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    cld
    cli                            ; 切 GDT 后实模式 IVT 失效，必须先关中断

    lgdt [gdt_descriptor]
    mov eax, cr0
    or  eax, 1
    mov cr0, eax
    jmp CODE_SEG:protected_mode

[BITS 32]
protected_mode:
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x90000               ; 栈向下生长，远离 0x9000 处的内核镜像

    mov esi, msg_stage2
    mov ah, 0x0F
    call print_vga

    ; KERNEL_BASE 处是 entry.asm 的 _start（由构建流程强制保证）
    cli
    call KERNEL_BASE

.halt:
    cli
    hlt
    jmp .halt

; 直接写 VGA 文本缓冲的极简打印（内核起来之前用）
print_vga:
    push edi
    mov edi, 0xB8000
.loop:
    lodsb
    test al, al
    jz .done
    mov [edi], ax
    add edi, 2
    jmp .loop
.done:
    pop edi
    ret

msg_stage2: db "Stage 2: entering protected mode...", 0

; =============================================================================
; 全局描述符表：平坦模型，代码段与数据段都覆盖整个 4GB
; =============================================================================
gdt_start:
    dq 0x0000000000000000          ; 空描述符
gdt_code:
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10011010b                   ; P=1, DPL=0, 代码段, 可读
    db 11001111b                   ; G=1, D/B=1, 段限长高 4 位 = 0xF
    db 0x00
gdt_data:
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10010010b                   ; P=1, DPL=0, 数据段, 可写
    db 11001111b
    db 0x00
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

CODE_SEG equ gdt_code - gdt_start
DATA_SEG equ gdt_data - gdt_start

; 把引导器补齐到 KERNEL_BASE - 0x7C00 字节，随后内嵌 C 内核
times (KERNEL_BASE - 0x7C00) - ($ - $$) db 0
incbin "kernel.bin"
