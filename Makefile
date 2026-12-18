# =============================================================================
# Makefile — 引导器 + 内核 + 示例程序 + 两套 FAT 数据盘 + 可引导 ISO
# =============================================================================
# 用法（Windows；make 由 MinGW 提供，可执行文件叫 mingw32-make）:
#   mingw32-make            # 增量构建
#   mingw32-make -j8        # 并行构建
#   mingw32-make clean      # 删掉 build/
#   mingw32-make run        # 构建并用 FAT32 盘启动 QEMU
#   mingw32-make run16      # 构建并用 FAT16 旧盘启动 QEMU
#
# build.ps1 只是这个文件的薄包装：-Clean → clean，-Run → 构建后启动 QEMU。
#
# 依赖跟踪必须靠 -MMD -MP：只比较 .c 的时间戳会漏掉"改了头文件"的情况，
# 而那种漏编比全量构建慢要糟糕得多（改了 program.h，程序却还是旧的）。
# =============================================================================

# 显式钉住 cmd.exe：机器上若装了 Git/MSYS 的 sh.exe，make 会改用 sh，
# 下面这些 Windows 语法（if not exist / mkdir / cd X && Y）就全废了。
SHELL := cmd.exe

CC      := gcc
LD      := ld
OBJCOPY := objcopy
NASM    := nasm
PYTHON  := python
QEMU    := qemu-system-i386

BUILD    := build
OBJDIR   := $(BUILD)/obj
PROGDIR  := $(BUILD)/programs

KERNEL_ELF := $(BUILD)/kernel.elf
KERNEL_BIN := $(BUILD)/kernel.bin
LAYOUT_JSON := $(BUILD)/layout.json
BOOT_BIN   := $(BUILD)/boot.bin
DISK_IMG   := $(BUILD)/disk.img
DISK16_IMG := $(BUILD)/disk16.img
ISO        := $(BUILD)/system.iso

# 必须与 boot/boot.asm 的 KERNEL_BASE 一致。写错了不会静默通过：
# check_layout.py 会拿 boot.asm 的值和链接结果比对，boot.bin 的大小断言也会失败。
KERNEL_BASE    := 0x9000
KERNEL_IMGBASE := 0x8000     # PE 首个节区落在 base+0x1000，.text 恰好是 0x9000
PROGRAM_BASE   := 0x400000   # PE 的 ImageBase：加载器要求它就等于窗口起点

CFLAGS := -m32 -ffreestanding -fno-pic -fno-stack-protector -nostdlib \
          -fno-common -fno-tree-loop-distribute-patterns -mno-sse -mno-mmx \
          -O2 -Wall -Wextra -Ikernel/include -MMD -MP

# 程序额外需要 -Iuserlib（crt0 + 最小 libc 的头文件）
# -ffunction-sections + 链接时 --gc-sections：libc 是整份链接进去的，不做裁剪的话
# 每个程序都会白白带上用不到的 strtok/qsort（PE 从 9.7 KiB 涨到 14.8 KiB）。
PROG_CFLAGS := -Iuserlib -ffunction-sections -fdata-sections

# ---- 源文件 -> 目标文件 ----
# $(sort ...) 不只是去重：它让链接顺序与之前的构建脚本完全一致，
# 这样从脚本迁到 make 不会因为目标文件顺序变化而改变镜像布局。
KERNEL_SRC := $(sort $(wildcard kernel/*.c) $(wildcard kernel/*/*.c))
KERNEL_OBJ := $(patsubst %.c,$(OBJDIR)/%.o,$(KERNEL_SRC))
ARCH_SRC := $(sort $(wildcard kernel/arch/*.asm))
# 汇编对象放进 asm/ 子树：kernel/arch 下同时有 gdt.c 和 gdt.asm，
# 扁平命名会让两个目标文件撞成同一个路径。
ARCH_OBJ := $(patsubst %.asm,$(OBJDIR)/asm/%.o,$(ARCH_SRC))

ENTRY_OBJ := $(OBJDIR)/asm/entry.o
PROG_SRC  := $(sort $(wildcard programs/*.c))
PROG_OBJ  := $(patsubst %.c,$(OBJDIR)/%.o,$(PROG_SRC))
PROG_EXE  := $(patsubst programs/%.c,$(PROGDIR)/%.exe,$(PROG_SRC))

# 每个程序都链这一套：crt0（入口桩）+ 最小 libc
USERLIB_SRC := $(sort $(wildcard userlib/*.c))
USERLIB_OBJ := $(patsubst userlib/%.c,$(OBJDIR)/userlib/%.o,$(USERLIB_SRC))
CRT0_OBJ    := $(OBJDIR)/userlib/crt0.o
USERLIB_ALL := $(CRT0_OBJ) $(USERLIB_OBJ)

# entry.o 必须排在所有目标文件之前，_start 才会落在镜像首字节
LINK_OBJ := $(ENTRY_OBJ) $(ARCH_OBJ) $(KERNEL_OBJ)

# 编译到 .o 再到 .elf 是两段模式规则，make 会把中间的 .o 当成"中间文件"，
# 构建结束就删掉——那样每次增量都得重编示例程序。这里显式保留。
.SECONDARY:

.DELETE_ON_ERROR:

.PHONY: all lint unit clean run run16 font help FORCE

all: lint unit $(LAYOUT_JSON) $(ISO) $(DISK_IMG) $(DISK16_IMG)
	@echo.
	@echo 构建完成:
	@echo   镜像   : $(ISO)
	@echo   数据盘 : $(DISK_IMG)  (FAT32 + MBR, 64 MiB)
	@echo   旧盘   : $(DISK16_IMG)  (FAT16 superfloppy, 16 MiB)

# VGA 文本模式只有 ASCII 字形，内核与用户程序的字符串都必须是 ASCII。
# 这个目标每次构建都跑（0.1 秒），因为它不是产物，是一道门槛。
lint:
	@$(PYTHON) tools/check_ascii.py kernel programs

# 主机侧单元测试：纯函数（路径折叠 / PE 头解析 / LFN 编码）直接在开发机上跑，
# 不进 QEMU。这是最便宜的一层保险——端到端回归一轮要几分钟，这里不到一秒。
UNIT_BIN := $(BUILD)/unit_test.exe

unit: $(UNIT_BIN)
	@$(UNIT_BIN)

$(UNIT_BIN): tools/unit_test.c kernel/lib/path.c kernel/fs/name.c \
             userlib/string.c userlib/ctype.c userlib/stdlib.c userlib/format.c \
             userlib/format.h userlib/errors.c userlib/errors.h userlib/errno.h \
             userlib/limits.h userlib/stddef.h userlib/stdarg.h userlib/stdint.h \
             userlib/stdbool.h userlib/setjmp.h userlib/setjmp.c userlib/runtime64.c \
             userlib/alloc.c userlib/alloc.h userlib/time.c userlib/time_strftime.c \
             kernel/include/loader.h kernel/include/path.h kernel/fs/fs_internal.h \
             userlib/userlib.h | $(BUILD)
	@echo   UNIT    tools/unit_test.c
	@$(CC) -O2 -Wall -Wextra -fno-builtin -ffunction-sections -fdata-sections \
	       -Ikernel/include -Ikernel/fs -Iuserlib tools/unit_test.c kernel/lib/path.c \
	       kernel/fs/name.c kernel/lib/pe.c \
	       userlib/string.c userlib/ctype.c userlib/stdlib.c userlib/format.c \
	       userlib/errors.c userlib/alloc.c userlib/time.c userlib/time_strftime.c \
	       userlib/setjmp.c userlib/runtime64.c \
	       -Wl,--gc-sections -o $@

# ---- 目录 ----
$(BUILD) $(OBJDIR) $(PROGDIR):
	@if not exist "$@" mkdir "$@"

# ---- 编译 ----
$(OBJDIR)/%.o: %.c
	@if not exist "$(@D)" mkdir "$(@D)"
	@echo   CC      $<
	@$(CC) $(CFLAGS) -mno-80387 -c $< -o $@

$(OBJDIR)/asm/%.o: %.asm
	@if not exist "$(@D)" mkdir "$(@D)"
	@echo   ASM     $<
	@$(NASM) -f win32 $< -o $@

# 更具体的模式（更短的通配部分）优先，所以程序对象会走这条
$(OBJDIR)/programs/%.o: programs/%.c
	@if not exist "$(@D)" mkdir "$(@D)"
	@echo   CC      $<
	@$(CC) $(CFLAGS) $(PROG_CFLAGS) -c $< -o $@

$(ENTRY_OBJ): boot/entry.asm | $(OBJDIR)
	@echo   ASM     boot/entry.asm
	@$(NASM) -f win32 $< -o $@

# ---- 链接内核 ----
$(KERNEL_ELF): $(LINK_OBJ) | $(BUILD)
	@echo   LINK    kernel.elf
	@$(LD) -m i386pe --image-base=$(KERNEL_IMGBASE) -e _start -o $@ $(LINK_OBJ)

# .bss 默认是 NOBITS，不物化的话内核的全局变量不会被清零。
# .idata/.reloc 是 PE 链接器生成的导入表/基址重定位表；引导器只是把 kernel.bin
# 原样 incbin 到 0x9000，从不按 PE 加载，所以这两节及 PE 的 4 KiB 节区对齐空隙
# 在扁平镜像里纯属占地方（合计约 8.7 KiB）。objcopy 一步剔除，让 .bss 真正用到 guard 前。
# 物化+剔除之后再断言镜像覆盖到最高节区末端、没越过栈顶，并且页表符号按页对齐。
# boot.asm 也是依赖：它里面的 KERNEL_BASE 是断言的一半，改了就要重新校验，
# 否则只能等到 boot.bin 的大小断言才暴露出来（信息不够直接）。
# paging.h 同理：KERNEL_STACK_GUARD 改了之后，镜像末端与 guard 的关系要重新验。
$(KERNEL_BIN): $(KERNEL_ELF) boot/boot.asm kernel/include/paging.h kernel/include/display.h tools/check_layout.py
	@echo   OBJCOPY kernel.bin
	@$(OBJCOPY) --set-section-flags .bss=alloc,load,contents --remove-section .idata --remove-section .reloc $< $(BUILD)/kernel.stage.elf
	@$(OBJCOPY) -O binary $(BUILD)/kernel.stage.elf $@
	@$(PYTHON) tools/check_layout.py kernel boot/boot.asm $< $@ kernel/include/paging.h

# 布局单一来源：测试脚本从这里读字符镜像地址与大小，不在脚本里写死魔数。
# 生成物同时记录内核末端/guard/余量，方便以后查 .bss 预算。
$(LAYOUT_JSON): $(KERNEL_BIN) boot/boot.asm kernel/include/paging.h kernel/include/display.h tools/check_layout.py
	@echo   LAYOUT  layout.json
	@$(PYTHON) tools/check_layout.py kernel boot/boot.asm $(KERNEL_ELF) $(KERNEL_BIN) kernel/include/paging.h $@

# ---- 示例程序（PE32，ImageBase = 0x400000）----
# 链接产物本身就是程序文件：不再 objcopy 压扁。bss 由 PE 的
# VirtualSize > SizeOfRawData 表达，内核加载时补零。
# userlib 也要按函数分节：链接时 --gc-sections 才能把程序没调用的 libc 函数丢掉。
# 少了这两个标志，整个 userlib 会各自抱成一团 .text，gc-sections 无从下手
# （踩过：程序从 8.7 KiB 涨到 13 KiB，全是被拽进来的 strtok/qsort/snprintf）。
$(OBJDIR)/userlib/%.o: userlib/%.c
	@if not exist "$(@D)" mkdir "$(@D)"
	@echo   CC      $<
	@$(CC) $(CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(CRT0_OBJ): userlib/crt0.asm | $(OBJDIR)
	@if not exist "$(@D)" mkdir "$(@D)"
	@echo   ASM     userlib/crt0.asm
	@$(NASM) -f win32 $< -o $@

$(PROGDIR)/%.exe: $(OBJDIR)/programs/%.o $(USERLIB_ALL) | $(PROGDIR)
	@echo   LD      $*.exe
	@$(LD) -m i386pe --image-base=$(PROGRAM_BASE) -e _program_entry -o $@ \
	        --gc-sections $(USERLIB_ALL) $(OBJDIR)/programs/$*.o
	@$(PYTHON) tools/check_layout.py program $@ $(PROGRAM_BASE)

# ---- 引导器（incbin kernel.bin，必须在 build/ 目录下汇编）----
# 注意：recipe 里的 echo 不要出现 > < |，cmd.exe 会当成重定向/管道。
$(BOOT_BIN): boot/boot.asm $(KERNEL_BIN) | $(BUILD)
	@echo   NASM    boot/boot.asm
	@cd $(BUILD) && $(NASM) -f bin ../boot/boot.asm -o boot.bin
	@$(PYTHON) tools/check_layout.py boot $@ $(KERNEL_BIN) $(KERNEL_BASE)

# ---- 数据盘 ----
# 两套盘，内容相同、几何不同：
#   disk.img     FAT32 + MBR，64 MiB，512 字节簇 —— 默认盘，run 用的就是它
#   disk16.img   FAT16 superfloppy，16 MiB，2048 字节簇 —— 旧格式的回归样本，
#                它证明"卷从 LBA 0 开始 + 固定根目录区"那条路径没有因为
#                FAT32 的加入而退化
# 数据盘不做增量：fsroot/ 里有带空格的文件名，make 的 $(wildcard) 会被空格切碎，
# 用 FORCE 每次重生成反而更简单也更可靠——两套盘加起来 0.2 秒。
FORCE:

$(DISK_IMG): FORCE tools/mkdisk.py tools/check_layout.py $(PROG_EXE) | $(BUILD)
	@echo   DISK    disk.img (FAT32 + MBR)
	@$(PYTHON) tools/mkdisk.py --src fsroot --src BIN=$(PROGDIR) --fat 32 --out $@
	@$(PYTHON) tools/check_layout.py disk $@

$(DISK16_IMG): FORCE tools/mkdisk.py tools/check_layout.py $(PROG_EXE) | $(BUILD)
	@echo   DISK    disk16.img (FAT16 superfloppy)
	@$(PYTHON) tools/mkdisk.py --src fsroot --src BIN=$(PROGDIR) --fat 16 --out $@
	@$(PYTHON) tools/check_layout.py disk $@

# ---- 字形表 ----
# kernel/drivers/font_8x16.c 是**生成好并提交**的源文件：它只依赖
# tools/mkfont.py 和一台装有 Cascadia Mono 的机器，把生成步骤放进构建会让
# 构建结果依赖开发机的字体文件（换台机器就编不出来，或者编出不同的字节）。
# 所以重新生成是一个显式的手动动作：
#   mingw32-make font                        # 用默认字体与参数重新生成
#   python tools/mkfont.py --ttf <path> ...  # 换字体/换参数
font:
	@$(PYTHON) tools/mkfont.py --out kernel/drivers/font_8x16.c

# ---- 可引导 ISO ----
$(ISO): tools/mkiso.py $(BOOT_BIN) | $(BUILD)
	@echo   ISO     system.iso
	@$(PYTHON) tools/mkiso.py $(BOOT_BIN) $(BUILD)/iso $@

# ---- 其他 ----
run: all
	@$(QEMU) -cdrom $(ISO) -drive "file=$(DISK_IMG),format=raw,if=ide,index=0" \
	         -boot order=d -m 128

run16: all
	@$(QEMU) -cdrom $(ISO) -drive "file=$(DISK16_IMG),format=raw,if=ide,index=0" \
	         -boot order=d -m 128

clean:
	@powershell -NoProfile -Command "if (Test-Path $(BUILD)) { Remove-Item $(BUILD) -Recurse -Force }"

help:
	@echo targets:
	@echo   all   增量构建（默认）
	@echo   lint  只做 ASCII 检查
	@echo   clean 删掉 $(BUILD)/
	@echo   run   构建并用 FAT32 盘启动 QEMU
	@echo   run16 构建并用 FAT16 旧盘启动 QEMU

# userlib 的头文件也是共享的（userlib.h / 标准头 / syscall.h）：漏掉 userlib 的
# 依赖文件会让改了 errno/头文件之后 userlib 目标文件不重编，程序静默链到旧语义
# （阶段 26 踩过：fopen 失败时 errno 仍是负内核码，libctest 两条断言红）。
-include $(KERNEL_OBJ:.o=.d) $(PROG_OBJ:.o=.d) $(USERLIB_OBJ:.o=.d)
