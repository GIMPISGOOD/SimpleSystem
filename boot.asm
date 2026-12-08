; =============================================================================
; boot.asm — 系统引导扇区
; 目标: 从 16 位实模式 → 32 位保护模式 → 直接写 VGA 显存打印横幅
; 工作流: nasm -f bin → oscdimg (El Torito) → VMware
; =============================================================================

[BITS 16]
[ORG 0x7C00]

; -----------------------------------------------------------------------------
; 阶段 0：实模式初始化
; -----------------------------------------------------------------------------
start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

; -----------------------------------------------------------------------------
; 阶段 1：打开 A20 地址线
;   实模式下 A20 被禁用，访问 >1MB 会回绕。通过 fast A20 (端口 0x92) 打开。
; -----------------------------------------------------------------------------
    in  al, 0x92
    or  al, 00000010b       ; bit1 = A20 enable
    and al, 11111110b       ; bit0 = 0，不触发快速复位
    out 0x92, al

; -----------------------------------------------------------------------------
; 阶段 2：加载 GDT
; -----------------------------------------------------------------------------
    lgdt [gdt_descriptor]

; -----------------------------------------------------------------------------
; 阶段 3：设置 CR0.PE，进入保护模式
; -----------------------------------------------------------------------------
    mov eax, cr0
    or  eax, 1              ; PE = protection enable
    mov cr0, eax

; 远跳转：同时刷新 CS 与 EIP，进入 32 位代码段
    jmp CODE_SEG:protected_mode

; =============================================================================
; 32 位保护模式
; =============================================================================
[BITS 32]
protected_mode:
    ; 用数据段选择子重设所有数据段寄存器
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x90000        ; 建立 32 位栈

    ; ---- 直接写 VGA 文本显存 ----
    ; 0xB8000: [字符][属性] 重复；属性 0x0F = 黑底白字
    mov esi, msg_banner
    mov edi, 0xB8000
.print_banner:
    lodsb
    test al, al
    jz  .next_line
    mov ah, 0x0F
    mov [edi], ax
    add edi, 2
    jmp .print_banner

.next_line:
    ; 换行：跳到下一行的起始 (80 字符 × 2 字节 = 160)
    add edi, 160 - ( msg_banner_end - msg_banner ) * 2

    ; 第二行：状态信息，浅绿色 (0x0A)
    mov esi, msg_status
.print_status:
    lodsb
    test al, al
    jz  .halt
    mov ah, 0x0A
    mov [edi], ax
    add edi, 2
    jmp .print_status

.halt:
    hlt
    jmp .halt

; =============================================================================
; 数据
; =============================================================================
msg_banner: db "Hello from 32-bit Protected Mode!", 0
msg_banner_end:
msg_status: db "Boot OK. CPU halted. Welcome to your own OS.", 0

; =============================================================================
; GDT
;   index 0x00: null descriptor（CPU 规定）
;   index 0x08: 代码段
;   index 0x10: 数据段
; =============================================================================
gdt_start:
    dq 0x0000000000000000
gdt_code:
    dw 0xFFFF               ; limit[0:15]
    dw 0x0000               ; base[0:15]
    db 0x00                 ; base[16:23]
    db 10011010b            ; P=1, DPL=0, S=1, Type=1010 (code, exec/read)
    db 11001111b            ; G=1, D/B=1, L=0, AVL=0; limit[16:19]=F
    db 0x00                 ; base[24:31]
gdt_data:
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10010010b            ; P=1, DPL=0, S=1, Type=0010 (data, read/write)
    db 11001111b
    db 0x00
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

CODE_SEG equ gdt_code - gdt_start   ; 0x08
DATA_SEG equ gdt_data - gdt_start   ; 0x10

; =============================================================================
; 引导扇区签名
; =============================================================================
times 510 - ($ - $$) db 0
dw 0xAA55