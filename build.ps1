# =============================================================================
# build.ps1 — Makefile 的薄包装（PowerShell 习惯用法保留在这个入口）
# =============================================================================
# 真正的构建规则都在 Makefile 里（增量编译、头文件依赖、并行走那里）。
# 这个脚本只做三件事：找到 mingw32-make、把 -Clean/-Run 转过去、构建完可选启动 QEMU。
#
#   .\build.ps1              # 增量构建
#   .\build.ps1 -Clean       # 先删 build/ 再构建
#   .\build.ps1 -Run         # 构建并用 FAT32 数据盘启动 QEMU
# =============================================================================

param(
    [switch]$Run,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot

$make = Get-Command "mingw32-make" -ErrorAction SilentlyContinue
if (-not $make) {
    throw "找不到 mingw32-make（在 MinGW 的 bin 目录里，请确认它在 PATH 中）。"
}

Push-Location $root
try {
    $jobs = if ($env:NUMBER_OF_PROCESSORS) { [int]$env:NUMBER_OF_PROCESSORS } else { 4 }

    # clean 和 all 必须分两次调用：一起传给 make 时，-j 会让它们并行执行，
    # clean 删目录和 all 建目录互相踩，结果是构建产物被自己的 clean 删掉。
    if ($Clean) {
        & $make.Source "clean"
        if ($LASTEXITCODE -ne 0) { throw "make clean 失败 (exit $LASTEXITCODE)" }
    }

    & $make.Source "-j$jobs" "all"
    if ($LASTEXITCODE -ne 0) { throw "构建失败 (make exit $LASTEXITCODE)" }

    if ($Run) {
        $qemu = Get-Command "qemu-system-i386" -ErrorAction SilentlyContinue
        $qemuPath = if ($qemu) { $qemu.Source }
                    elseif (Test-Path "C:\Program Files\qemu\qemu-system-i386.exe") { "C:\Program Files\qemu\qemu-system-i386.exe" }
                    else { $null }

        if (-not $qemuPath) {
            Write-Host "`n跳过 -Run: 找不到 qemu-system-i386 (未安装或未加入 PATH)" -ForegroundColor Yellow
        } else {
            Write-Host "`n启动 QEMU (关闭窗口即退出)..." -ForegroundColor Cyan
            & $qemuPath -cdrom (Join-Path $root "build\system.iso") `
                -drive "file=$(Join-Path $root 'build\disk.img'),format=raw,if=ide,index=0" `
                -boot order=d -m 128
        }
    }
}
finally {
    Pop-Location
}
