; =============================================================================
; boot.asm — 保护模式 + E820 物理内存探测 (真·完美无错版)
; =============================================================================

[BITS 16]
[ORG 0x7C00]

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

    ; ---- 1. 获取物理内存信息 (E820) ----
    mov di, 0x5000          ; ES:DI 指向存放位置
    xor ebx, ebx            ; EBX = 0
    mov word [e820_count], 0

.e820_loop:
    mov eax, 0xE820
    mov edx, 0x534D4150     ; 'SMAP'
    mov ecx, 24             ; 24 字节
    int 0x15
    jc .e820_done
    cmp eax, 0x534D4150
    jne .e820_done

    add di, 24
    inc word [e820_count]

    test ebx, ebx
    jnz .e820_loop

.e820_done:
    ; ---- 2. 打开 A20 地址线 ----
    in  al, 0x92
    or  al, 00000010b
    and al, 11111110b
    out 0x92, al

    ; ---- 3. 加载 GDT ----
    lgdt [gdt_descriptor]

    ; ---- 4. 进入保护模式 ----
    mov eax, cr0
    or  eax, 1
    mov cr0, eax
    jmp CODE_SEG:protected_mode

; =============================================================================
[BITS 32]
protected_mode:
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x90000

    call clear_screen

    ; 打印标题 (白字)
    mov esi, msg_banner
    mov ah, 0x0F
    call print_string
    call newline

    ; 打印表头 (绿字)
    mov esi, msg_header
    mov ah, 0x0A
    call print_string
    call newline

    ; 遍历并打印 E820 表
    mov esi, 0x5000
    movzx ecx, word [e820_count]

.print_e820_loop:
    test ecx, ecx
    jz .done

    mov ebp, esi            ; ebp 安全保存当前条目指针

    ; 1. 打印 Base
    mov eax, [ebp]
    mov dl, 0x0E            ; 黄色
    call print_hex32

    ; 2. 打印 " - "
    mov esi, msg_dash
    mov ah, 0x0E
    call print_string

    ; 3. 打印 Length
    mov eax, [ebp + 8]
    mov dl, 0x0E            ; 黄色
    call print_hex32

    ; 4. 打印 " : "
    mov esi, msg_colon
    mov ah, 0x0E
    call print_string

    ; 5. 打印 Type
    mov eax, [ebp + 16]
    mov dl, 0x0A            ; 绿色
    call print_hex32

    call newline

    add ebp, 24             ; 下一个条目
    mov esi, ebp
    dec ecx
    jmp .print_e820_loop

.done:
    cli
    jmp $

; =============================================================================
; 辅助函数
; =============================================================================

clear_screen:
    push eax
    push edi
    push ecx
    mov edi, 0xB8000
    mov ecx, 80 * 25
    mov ax, 0x0720
    rep stosw
    mov dword [cursor_pos], 0xB8000
    pop ecx
    pop edi
    pop eax
    ret

print_string:
    push edi
    mov edi, [cursor_pos]
.next_char:
    lodsb
    test al, al
    jz .done
    mov [edi], ax
    add edi, 2
    jmp .next_char
.done:
    mov [cursor_pos], edi
    pop edi
    ret

; ⭐️ 这次把 ebx 用作安全平移原数据，eax 只用做临时计算
print_hex32:
    pushad
    mov edi, [cursor_pos]
    mov ecx, 8
    mov ebx, eax            ; 将原数值保存在 ebx 中
.print_digit:
    rol ebx, 4              ; 循环左移 ebx
    mov eax, ebx            ; 拷贝给 eax
    and al, 0x0F            ; 提取低 4 位
    
    cmp al, 9
    jbe .num
    add al, 7
.num:
    add al, '0'             ; 转 ASCII 字符

    mov ah, dl              ; 颜色 (dl 寄存器)
    mov [edi], ax           ; 写入显存
    add edi, 2
    loop .print_digit
    mov [cursor_pos], edi
    popad
    ret

newline:
    push eax
    push edx
    push ecx
    mov eax, [cursor_pos]
    sub eax, 0xB8000
    xor edx, edx
    mov ecx, 160
    div ecx
    inc eax
    mul ecx
    add eax, 0xB8000
    mov [cursor_pos], eax
    pop ecx
    pop edx
    pop eax
    ret

; =============================================================================
; 数据
; =============================================================================
msg_banner: db "=== System Memory Map (E820) ===", 0
msg_header: db "Base             - Length           : Type", 0
msg_dash:   db " - ", 0
msg_colon:  db " : ", 0

e820_count: dw 0
cursor_pos: dd 0xB8000

; GDT
gdt_start:
    dq 0x0000000000000000
gdt_code:
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10011010b
    db 11001111b
    db 0x00
gdt_data:
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10010010b
    db 11001111b
    db 0x00
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

CODE_SEG equ gdt_code - gdt_start
DATA_SEG equ gdt_data - gdt_start