# =============================================================================
# build.ps1 — 构建引导器 + 内核 + FAT16 磁盘镜像 + 可引导 ISO
# =============================================================================
# 产物（全部在 build/ 下）:
#   kernel.elf / kernel.bin   链接后的内核镜像
#   boot.bin                  引导器 + 内嵌内核（El Torito 引导镜像）
#   disk.img                  FAT16 数据盘（由 fsroot/ 生成）
#   system.iso                可引导光盘
#
# 关键不变量（第 4 步会断言，不满足直接报错）:
#   .text 地址 == _start 地址 == boot.asm 的 KERNEL_BASE == 0x9000
#   kernel.bin 必须覆盖到最高节区末端（.bss 已按实际长度补零写进镜像）
#   内核镜像末端必须留在 0x90000 的引导栈顶之下（否则栈会长进内核数据）
# =============================================================================

param(
    # 构建完成后直接用 QEMU 启动
    [switch]$Run,
    # 先删掉 build/ 再构建
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
Push-Location $root

$buildDir = Join-Path $root "build"
$objDir   = Join-Path $buildDir "obj"
$isoDir   = Join-Path $buildDir "iso"

function Invoke-Tool {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe 失败 (exit $LASTEXITCODE)" }
}

try {
    # ---- 0. 环境检查 ----
    foreach ($tool in @("nasm", "oscdimg", "gcc", "ld", "objcopy", "objdump", "python")) {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "找不到 $tool，请确认已安装并在 PATH 中。"
        }
    }

    if ($Clean) {
        Remove-Item $buildDir -Recurse -Force -ErrorAction SilentlyContinue
    }
    foreach ($dir in @($buildDir, $objDir, $isoDir)) {
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
    }

    # ---- 1. 源码检查 + 编译 C 源文件 ----
    Write-Host "[1/7] 检查源码并编译内核" -ForegroundColor Cyan

    # VGA 文本模式只有 ASCII 字形，内核里任何会被打印的字符串都必须是 ASCII。
    # 用户程序也一样——它们的输出最终也是写到同一块显存里。
    # 注释里的中文不受影响（工具会先剥掉注释再扫描）。
    Invoke-Tool "python" @("tools/check_ascii.py", "kernel", "programs")

    $cflags = @(
        "-m32",
        "-ffreestanding",                    # 不假设有标准库
        "-fno-pic",                          # 裸机没有加载器来修 GOT
        "-fno-stack-protector",              # 否则会引用 __stack_chk_fail
        "-nostdlib",
        "-fno-common",                       # 未初始化全局变量不许进 common
        "-fno-tree-loop-distribute-patterns",# 防止 memset/memcpy 被优化成自我调用
        "-mno-sse", "-mno-mmx",
        "-O2",
        "-Wall", "-Wextra",
        "-Ikernel/include"
    )

    $objects = @()
    $sources = Get-ChildItem -Path "kernel" -Recurse -Filter *.c | Sort-Object FullName
    foreach ($source in $sources) {
        $relative = $source.FullName.Substring($root.Length + 1) -replace '[\\/]', '_'
        $object   = Join-Path $objDir ($relative -replace '\.c$', '.o')
        Invoke-Tool "gcc" ($cflags + @("-c", $source.FullName, "-o", $object))
        $objects += $object
        Write-Host ("      " + $relative)
    }

    # ---- 2. 编译示例程序 ----
    # 程序是平铺二进制：链接在 PROGRAM_BASE，入口必须是镜像的第一个字节。
    Write-Host "[2/7] 编译示例程序" -ForegroundColor Cyan
    $programDir = Join-Path $buildDir "programs"
    New-Item -ItemType Directory -Force -Path $programDir | Out-Null
    $programBase = 0x400000

    foreach ($source in (Get-ChildItem -Path "programs" -Filter *.c | Sort-Object Name)) {
        $name = [System.IO.Path]::GetFileNameWithoutExtension($source.Name)
        $obj  = Join-Path $objDir ("prog_" + $name + ".o")
        $elf  = Join-Path $objDir ("prog_" + $name + ".elf")
        $bin  = Join-Path $programDir ($name + ".bin")

        # -fno-toplevel-reorder：GCC 默认会把静态函数挪到前面，
        # 那样 program_entry 就不在镜像开头了。固定顺序 + 下面的地址断言双保险。
        Invoke-Tool "gcc" ($cflags + @("-fno-toplevel-reorder", "-c", $source.FullName, "-o", $obj))

        # 和内核一样的坑：PE 首个节区落在 base + 0x1000，所以要减掉 0x1000
        $imageBase = $programBase - 0x1000
        Invoke-Tool "ld" @("-m", "i386pe", ("--image-base=0x{0:X}" -f $imageBase),
                           "-e", "_program_entry", "-o", $elf, $obj)

        $progTextLine = ((& objdump -h $elf) | Select-String -Pattern '^\s*\d+\s+\.text\s').ToString()
        $progTextVma  = [Convert]::ToUInt32((($progTextLine.Trim() -split '\s+')[3]), 16)
        $progEntryHex = (((& objdump -f $elf) | Select-String -Pattern 'start address').ToString() -split '\s+')[-1]
        $progEntry    = [Convert]::ToUInt32($progEntryHex, 16)

        if ($progTextVma -ne $programBase) {
            throw ("程序 {0}: .text 在 0x{1:X}，应为 0x{2:X}" -f $name, $progTextVma, $programBase)
        }
        if ($progEntry -ne $programBase) {
            throw ("程序 {0}: 入口在 0x{1:X}，应为 0x{2:X}（program_entry 必须是第一个函数）" -f $name, $progEntry, $programBase)
        }

        # 与内核一致：.bss 是 NOBITS，不物化的话程序的全局变量不会被清零
        $stageElf = Join-Path $objDir ("prog_" + $name + ".stage.elf")
        Copy-Item $elf $stageElf -Force
        Invoke-Tool "objcopy" @("--set-section-flags", ".bss=alloc,load,contents", $stageElf)
        Invoke-Tool "objcopy" @("-O", "binary", $stageElf, $bin)

        Write-Host ("      {0}.bin {1} 字节 @ 0x{2:X}" -f $name, (Get-Item $bin).Length, $programBase)
    }

    # ---- 3. 汇编 ----
    Write-Host "[3/7] 汇编入口桩、中断桩与特权级切换" -ForegroundColor Cyan
    $asmObjects = @()

    # entry.o 必须排在所有目标文件之前，_start 才会落在镜像首字节
    $entryObj = Join-Path $objDir "entry.o"
    Invoke-Tool "nasm" @("-f", "win32", "boot/entry.asm", "-o", $entryObj)
    $asmObjects += $entryObj

    # kernel/arch 下的汇编文件自动收集：新增一个 .asm 不需要改构建脚本。
    # 对象名加 asm_ 前缀，避免和同目录同名的 .c（例如 arch/gdt.c + arch/gdt.asm）撞车。
    foreach ($source in (Get-ChildItem -Path "kernel/arch" -Filter *.asm | Sort-Object Name)) {
        $relative = "asm_" + ($source.FullName.Substring($root.Length + 1) -replace '[\\/]', '_')
        $object   = Join-Path $objDir ($relative -replace '\.asm$', '.o')
        Invoke-Tool "nasm" @("-f", "win32", $source.FullName, "-o", $object)
        $asmObjects += $object
        Write-Host ("      " + $relative)
    }

    # ---- 4. 链接（entry.o 必须排第一，_start 才会落在镜像首字节）----
    Write-Host "[4/7] 链接 kernel.elf" -ForegroundColor Cyan
    $kernelElf = Join-Path $buildDir "kernel.elf"
    $linkObjects = $asmObjects + $objects
    # --image-base=0x8000: PE 首个节区落在 base+0x1000，.text 恰好是 0x9000
    # 写成 0x9000 会让 .text 跑到 0xA000，所有绝对地址偏移 0x1000，表现为黑屏卡死。
    Invoke-Tool "ld" (@("-m", "i386pe", "--image-base=0x8000", "-e", "_start",
                        "-o", $kernelElf) + $linkObjects)

    # ---- 4. 断言链接布局 ----
    $textLine = ((& objdump -h $kernelElf) | Select-String -Pattern '^\s*\d+\s+\.text\s').ToString()
    if (-not $textLine) { throw "objdump 输出里找不到 .text 节区" }
    $textVma = [Convert]::ToUInt32((($textLine.Trim() -split '\s+')[3]), 16)

    $entryHex = (((& objdump -f $kernelElf) | Select-String -Pattern 'start address').ToString() -split '\s+')[-1]
    $entryVal = [Convert]::ToUInt32($entryHex, 16)

    $kbMatch = Select-String -Path "boot/boot.asm" -Pattern '^\s*KERNEL_BASE\s+equ\s+(0x[0-9A-Fa-f]+)'
    if (-not $kbMatch) { throw "boot/boot.asm 中找不到 KERNEL_BASE 定义" }
    $kbVal = [Convert]::ToUInt32($kbMatch.Matches[0].Groups[1].Value, 16)

    Write-Host ("      .text @ 0x{0:X4}, _start @ 0x{1:X4}, KERNEL_BASE = 0x{2:X4}" -f $textVma, $entryVal, $kbVal)
    if ($textVma -ne $entryVal) { throw ("布局错误: .text 在 0x{0:X4}, 但 _start 在 0x{1:X4} (entry.o 没排在前面?)" -f $textVma, $entryVal) }
    if ($entryVal -ne $kbVal)   { throw ("地址不一致: _start 在 0x{0:X4}, 而 KERNEL_BASE 是 0x{1:X4}" -f $entryVal, $kbVal) }

    # 统计所有节区的最高末端地址，用于校验 kernel.bin 是否覆盖了全部内容
    $maxEnd = 0
    foreach ($line in (& objdump -h $kernelElf)) {
        if ($line -match '^\s*\d+\s+\.\w+') {
            $parts = $line.Trim() -split '\s+'
            $sectionEnd = [Convert]::ToUInt32($parts[3], 16) + [Convert]::ToUInt32($parts[2], 16)
            if ($sectionEnd -gt $maxEnd) { $maxEnd = $sectionEnd }
        }
    }

    $kernelBin = Join-Path $buildDir "kernel.bin"
    # .bss 默认是 NOBITS（不占文件空间），内核没有清零它的代码。
    # 把它标成有内容的节，objcopy 才会在镜像里补上对应长度的零字节，
    # 加载到内存后 .bss 自然就是清零状态。
    $stageElf = Join-Path $buildDir "kernel.stage.elf"
    Copy-Item $kernelElf $stageElf -Force
    Invoke-Tool "objcopy" @("--set-section-flags", ".bss=alloc,load,contents", $stageElf)
    Invoke-Tool "objcopy" @("-O", "binary", $stageElf, $kernelBin)

    $expectedBinarySize = $maxEnd - $textVma
    $actualBinarySize   = (Get-Item $kernelBin).Length
    if ($actualBinarySize -ne $expectedBinarySize) {
        throw ("kernel.bin 大小异常: 实际 $actualBinarySize, 期望 $expectedBinarySize (镜像未覆盖全部节区)")
    }
    Write-Host ("      kernel.bin {0} 字节, 覆盖到 0x{1:X4}（含 .bss 零填充）" -f $actualBinarySize, $maxEnd)

    # 引导器把 esp 设在 0x90000 并向下生长；内核镜像（含 .bss 里的中断栈）必须
    # 完全留在它下面，否则深一点的调用链就会写进内核自己的数据。
    if ($maxEnd -ge 0x90000) {
        throw ("内核镜像末端 0x{0:X4} 已越过引导栈顶 0x90000（栈会踩到内核数据）" -f $maxEnd)
    }

    # ---- 5. 引导器 ----
    Write-Host "[5/7] 汇编引导器" -ForegroundColor Cyan
    $bootBin = Join-Path $buildDir "boot.bin"
    Push-Location $buildDir                      # incbin "kernel.bin" 相对于工作目录
    try {
        Invoke-Tool "nasm" @("-f", "bin", "../boot/boot.asm", "-o", "boot.bin")
    } finally {
        Pop-Location
    }
    Copy-Item $bootBin (Join-Path $isoDir "boot.bin") -Force

    $expected = ($kbVal - 0x7C00) + (Get-Item $kernelBin).Length
    $actual   = (Get-Item $bootBin).Length
    if ($actual -ne $expected) {
        throw ("boot.bin 大小异常: 实际 $actual, 期望 $expected (引导器 + kernel.bin)")
    }

    # ---- 6. 生成 FAT16 数据盘 ----
    Write-Host "[6/7] 生成 FAT16 磁盘镜像" -ForegroundColor Cyan
    $diskImage = Join-Path $buildDir "disk.img"
    Invoke-Tool "python" @("tools/mkdisk.py", "--src", "fsroot", "--src", $programDir,
                           "--out", $diskImage)

    # ---- 7. 打包 ISO ----
    Write-Host "[7/7] 打包 ISO" -ForegroundColor Cyan
    $isoPath = Join-Path $buildDir "system.iso"

    # 虚拟机常常还挂着上一次的 ISO，这时文件是只读打开的，删不掉也改不了名。
    # 先重试几次，仍然失败就给一句能看懂的提示，而不是抛出原始异常。
    if (Test-Path $isoPath) {
        $removed = $false
        for ($attempt = 1; $attempt -le 5; $attempt++) {
            try {
                Remove-Item $isoPath -Force -ErrorAction Stop
                $removed = $true
                break
            } catch {
                Start-Sleep -Milliseconds 800
            }
        }
        if (-not $removed) {
            $message = "无法覆盖 $isoPath`n" +
                       "        该文件正被其他程序占用——通常是因为虚拟机还挂着这个 ISO。" +
                       "请先在虚拟机里弹出光盘或关机，然后重新运行构建。"
            throw $message
        }
    }
    Invoke-Tool "oscdimg" @("-b$isoDir\boot.bin", "-e", $isoDir, $isoPath)

    Write-Host "`n构建完成:" -ForegroundColor Green
    Write-Host "  镜像   : $isoPath"
    Write-Host "  数据盘 : $diskImage"

    if ($Run) {
        $qemuCommand = Get-Command "qemu-system-i386" -ErrorAction SilentlyContinue
        $qemuPath = if ($qemuCommand) { $qemuCommand.Source }
                    elseif (Test-Path "C:\Program Files\qemu\qemu-system-i386.exe") { "C:\Program Files\qemu\qemu-system-i386.exe" }
                    else { $null }

        if (-not $qemuPath) {
            Write-Host "`n跳过 -Run: 找不到 qemu-system-i386 (未安装或未加入 PATH)" -ForegroundColor Yellow
        } else {
            Write-Host "`n启动 QEMU (关闭窗口即退出)..." -ForegroundColor Cyan
            & $qemuPath -cdrom $isoPath `
                -drive "file=$diskImage,format=raw,if=ide,index=0" `
                -boot order=d -m 128
        }
    }
}
finally {
    Pop-Location
}
