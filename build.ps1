# =============================================================================
# build.ps1 — 构建引导镜像
#   1. nasm 编译 boot.asm → iso_root\boot.bin
#   2. 校验 512 字节 + 0xAA55 签名
#   3. oscdimg 生成 El Torito 可引导 ISO → build\system.iso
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
    Write-Host "[1/3] nasm: boot.asm -> iso_root\boot.bin" -ForegroundColor Cyan
    nasm -f bin boot.asm -o iso_root\boot.bin
    if ($LASTEXITCODE -ne 0) { throw "nasm 编译失败" }

    # ---- 3. 校验 ----
    $bootPath = Join-Path $root "iso_root\boot.bin"
    $size = (Get-Item $bootPath).Length
    if ($size -ne 512) {
        throw "boot.bin 大小 $size 字节，应为 512。检查 times 510 - ($ - $$) 填充。"
    }

    $bytes = [System.IO.File]::ReadAllBytes($bootPath)
    if ($bytes[510] -ne 0x55 -or $bytes[511] -ne 0xAA) {
        throw "boot.bin 末尾缺少 0xAA55 引导签名。"
    }
    Write-Host "      大小 512 字节，签名 0xAA55 校验通过" -ForegroundColor Green

    # ---- 4. 打包 ISO ----
    Write-Host "[2/3] oscdimg: iso_root -> build\system.iso" -ForegroundColor Cyan
    & oscdimg "-b$root\iso_root\boot.bin" -e iso_root build\system.iso
    if ($LASTEXITCODE -ne 0) { throw "oscdimg 打包失败" }

    Write-Host "[3/3] 完成" -ForegroundColor Green
    Write-Host "  镜像: $root\build\system.iso" -ForegroundColor Yellow
}
finally {
    Pop-Location
}