# =============================================================================
# smoke_test.ps1 — 端到端回归测试
# =============================================================================
# 无头启动 QEMU，通过 monitor 的 sendkey 真实敲入命令，然后直接读 VGA 显存
# (0xB8000) 校验屏幕内容。不依赖截图，也不依赖任何 GUI。
#
# 用法:
#   powershell tools/smoke_test.ps1
#   powershell tools/smoke_test.ps1 -Qemu "C:\Program Files\qemu\qemu-system-i386.exe"
#
# 退出码: 0 = 全部通过, 1 = 有失败项
# =============================================================================

param(
    [string]$Qemu,
    [string]$Iso,
    [string]$Disk,
    [int]$Port = 5720,
    [int]$BootWaitSec = 5
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

if (-not $Iso)  { $Iso  = Join-Path $root "build\system.iso" }
if (-not $Disk) { $Disk = Join-Path $root "build\disk.img" }
foreach ($artifact in @($Iso, $Disk)) {
    if (-not (Test-Path $artifact)) { throw "缺少构建产物: $artifact（请先运行 build.ps1）" }
}

if (-not $Qemu) {
    $command = Get-Command "qemu-system-i386" -ErrorAction SilentlyContinue
    if ($command) {
        $Qemu = $command.Source
    } elseif (Test-Path "C:\Program Files\qemu\qemu-system-i386.exe") {
        $Qemu = "C:\Program Files\qemu\qemu-system-i386.exe"
    } else {
        throw "找不到 qemu-system-i386，请安装 QEMU 或用 -Qemu 指定路径"
    }
}

$tempDir = Join-Path $root "build\smoke"
New-Item -ItemType Directory -Force -Path $tempDir | Out-Null

# ---------------------------------------------------------------- 显存解码

function Read-ScreenText([string]$path) {
    $bytes = [System.IO.File]::ReadAllBytes($path)
    $text  = New-Object System.Text.StringBuilder
    for ($row = 0; $row -lt 25; $row++) {
        for ($col = 0; $col -lt 80; $col++) {
            $code = $bytes[($row * 160) + ($col * 2)]
            if ($code -ge 32 -and $code -lt 127) {
                $null = $text.Append([char]$code)
            } else {
                $null = $text.Append(' ')
            }
        }
        $null = $text.Append("`n")
    }
    return $text.ToString()
}

# ---------------------------------------------------------------- QEMU 控制

$process = Start-Process -FilePath $Qemu -ArgumentList @(
    "-cdrom", $iso,
    "-drive", "file=$disk,format=raw,if=ide,index=0",
    "-boot", "order=d",
    "-display", "none",
    "-monitor", "tcp:127.0.0.1:$Port,server,nowait",
    "-m", "128",
    "-no-reboot", "-no-shutdown"
) -PassThru -NoNewWindow

Start-Sleep -Seconds $BootWaitSec
if ($process.HasExited) {
    throw "QEMU 在启动阶段就退出了（内核崩溃或三重故障），退出码 $($process.ExitCode)"
}

$client = New-Object System.Net.Sockets.TcpClient
$client.ReceiveTimeout = 1500
$client.Connect("127.0.0.1", $Port)
$stream = $client.GetStream()
$stream.ReadTimeout = 1200
$writer = New-Object System.IO.StreamWriter($stream)
$writer.AutoFlush = $true

function Clear-Buffer {
    $buffer = New-Object byte[] 8192
    $deadline = (Get-Date).AddMilliseconds(600)
    while ((Get-Date) -lt $deadline) {
        try {
            $count = $stream.Read($buffer, 0, $buffer.Length)
            if ($count -le 0) { break }
        } catch { break }
    }
}

function Send-Key([string]$key) {
    $writer.WriteLine("sendkey $key 40")
    Start-Sleep -Milliseconds 70
    Clear-Buffer
}

function Send-Line([string]$text) {
    foreach ($character in $text.ToCharArray()) {
        $keyName = switch -regex ([string]$character) {
            '^[a-z0-9]$' { [string]$character; break }
            '^ $'        { 'spc';   break }
            '^/$'        { 'slash'; break }
            '^\.$'       { 'dot';   break }
            '^-$'        { 'minus'; break }
            default      { throw "测试脚本尚未映射字符: '$character'" }
        }
        Send-Key $keyName
    }
    Send-Key "ret"
    Start-Sleep -Milliseconds 350
}

function Save-Screen([string]$tag) {
    $path = Join-Path $tempDir "vga_$tag.bin"
    Remove-Item $path -ErrorAction SilentlyContinue
    $writer.WriteLine("pmemsave 0xb8000 4000 $path")
    Start-Sleep -Milliseconds 600
    Clear-Buffer
    return (Read-ScreenText $path)
}

# ---------------------------------------------------------------- 测试用例

$cases = @(
    @{ tag = "boot";      input = $null;              expect = "FAT16 filesystem" },
    @{ tag = "help";      input = "help";             expect = "list all commands" },
    @{ tag = "ls";        input = "ls";               expect = "README.TXT" },
    @{ tag = "ls_docs";   input = "ls docs";          expect = "NOTES.TXT" },
    @{ tag = "cat";       input = "cat readme.txt";   expect = "hobby kernel" },
    @{ tag = "cat_nested";input = "cat docs/notes.txt"; expect = "Deliberate non-goals" },
    @{ tag = "info";      input = "info";             expect = "label 'SYSTEM'" },
    @{ tag = "mem";       input = "mem";              expect = "E820 memory map" },
    @{ tag = "bad";       input = "foo";              expect = "unknown command: foo" }
)

$failures = 0
Clear-Buffer

foreach ($case in $cases) {
    if ($case.input) {
        Send-Line $case.input
    }
    $screen = Save-Screen $case.tag
    if ($screen -like "*$($case.expect)*") {
        Write-Host ("[ PASS ] {0,-12} 期望包含 '{1}'" -f $case.tag, $case.expect) -ForegroundColor Green
    } else {
        Write-Host ("[ FAIL ] {0,-12} 未找到 '{1}'" -f $case.tag, $case.expect) -ForegroundColor Red
        $failures++
    }
}

# ---------------------------------------------------------------- 收尾

$writer.WriteLine("quit")
Start-Sleep -Milliseconds 400
Clear-Buffer
$client.Close()
if (-not $process.HasExited) { $process.Kill() }

if ($failures -gt 0) {
    Write-Host "`n$failures 项失败，显存快照保存在 build\smoke\" -ForegroundColor Red
    exit 1
}
Write-Host "`n全部 $($cases.Count) 项通过" -ForegroundColor Green
exit 0
