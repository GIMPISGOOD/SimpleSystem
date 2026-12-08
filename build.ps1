# =============================================================================
# build.ps1 — 构建引导镜像
# =============================================================================

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
Push-Location $root

try {
    # ---- 0. 工具检查 ----
    foreach ($tool in @("nasm", "oscdimg")) {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "找不到 $tool，请确认已安装并在 PATH 中。"
        }
    }

    # ---- 1. 准备目录 ----
    New-Item -ItemType Directory -Force -Path "iso_root" | Out-Null
    New-Item -ItemType Directory -Force -Path "build"    | Out-Null

    # ---- 2. 编译引导扇区 ----
    Write-Host "[1/2] nasm: boot.asm -> iso_root\boot.bin" -ForegroundColor Cyan
    nasm -f bin boot.asm -o iso_root\boot.bin
    if ($LASTEXITCODE -ne 0) { throw "nasm 编译失败" }

    # ---- 3. 校验大小 ----
    $bootPath = Join-Path $root "iso_root\boot.bin"
    $size = (Get-Item $bootPath).Length
    Write-Host "      boot.bin 生成成功，大小: $size 字节" -ForegroundColor Green

    # ---- 4. 打包 ISO ----
    Write-Host "[2/2] oscdimg: iso_root -> build\system.iso" -ForegroundColor Cyan
    # 正确语法：-b<路径> 后紧跟 -e。oscdimg 会自动根据 boot.bin 大小加载
    & oscdimg "-b$root\iso_root\boot.bin" -e iso_root build\system.iso
    if ($LASTEXITCODE -ne 0) { throw "oscdimg 打包失败" }

    Write-Host "完成! 镜像: $root\build\system.iso" -ForegroundColor Green
}
finally {
    Pop-Location
}