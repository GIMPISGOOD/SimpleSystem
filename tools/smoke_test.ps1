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

# 写测试会改动数据盘，所以每次都在副本上跑，保证 build/disk.img 不被污染、测试可重复
$workDisk = Join-Path $tempDir "disk-working.img"
Copy-Item $Disk $workDisk -Force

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
    "-drive", "file=$workDisk,format=raw,if=ide,index=0",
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
$stream.ReadTimeout = 200
$writer = New-Object System.IO.StreamWriter($stream)
$writer.AutoFlush = $true

function Clear-Buffer {
    $buffer = New-Object byte[] 8192
    $deadline = (Get-Date).AddMilliseconds(250)
    while ((Get-Date) -lt $deadline) {
        try {
            $count = $stream.Read($buffer, 0, $buffer.Length)
            if ($count -le 0) { break }
        } catch { break }
    }
}

function Send-Key([string]$key) {
    $writer.WriteLine("sendkey $key 40")
    Start-Sleep -Milliseconds 60
}

function Send-Line([string]$text) {
    foreach ($character in $text.ToCharArray()) {
        $keyName = switch -regex ([string]$character) {
            '^[a-z0-9]$' { [string]$character; break }
            '^ $'        { 'spc';   break }
            '^/$'        { 'slash'; break }
            '^\.$'       { 'dot';   break }
            '^-$'        { 'minus'; break }
            '^"$'        { 'shift-apostrophe'; break }
            '^_$'        { 'shift-minus'; break }
            default      { throw "测试脚本尚未映射字符: '$character'" }
        }
        Send-Key $keyName
    }
    Send-Key "ret"
    Clear-Buffer
    Start-Sleep -Milliseconds 300
}

function Save-Screen([string]$tag) {
    $path = Join-Path $tempDir "vga_$tag.bin"
    Remove-Item $path -ErrorAction SilentlyContinue
    $writer.WriteLine("pmemsave 0xb8000 4000 $path")
    Start-Sleep -Milliseconds 300
    Clear-Buffer
    return (Read-ScreenText $path)
}

# 反复抓屏直到出现期望文本，避免依赖"等多久才稳定"这种脆弱假设
function Wait-ForText([string]$needle, [string]$tag, [int]$timeoutMs = 5000) {
    $deadline = (Get-Date).AddMilliseconds($timeoutMs)
    $screen = ""
    do {
        $screen = Save-Screen $tag
        if ($screen -like "*$needle*") {
            return $screen
        }
        Start-Sleep -Milliseconds 150
    } while ((Get-Date) -lt $deadline)
    return $screen
}

# ---------------------------------------------------------------- 测试用例

$cases = @(
    @{ tag = "boot";      input = $null;              expect = "FAT16 filesystem" },
    @{ tag = "help";      input = "help";             expect = "list all commands" },
    @{ tag = "ls";        input = "ls";               expect = "DOCS" },
    @{ tag = "ls_docs";   input = "ls docs";          expect = "NOTES.TXT" },
    # README 比一屏长，和下面的长名文件一样只校验结尾，开头会滚出可视区
    @{ tag = "cat";       input = "cat docs/readme.txt"; expect = "design notes" },
    @{ tag = "cat_nested";input = "cat docs/notes.txt"; expect = "Deliberate non-goals" },
    @{ tag = "info";      input = "info";             expect = "label 'SYSTEM'" },
    @{ tag = "lfn";       input = "ls docs";          expect = "a long file name.txt" },
    # 这个文件比屏幕长，只能校验结尾附近的文字，开头会被滚出可视区
    @{ tag = "cat_lfn";   input = 'cat "docs/a long file name.txt"'; expect = "bye for now" },
    # ---- 只读属性：随盘文件打不开写不动 ----
    @{ tag = "ls_ro";     input = "ls docs";          expect = "[ro]" },
    @{ tag = "rm_ro";     input = "rm docs/readme.txt"; expect = "read-only file" },
    @{ tag = "write_ro";  input = "write docs/readme.txt hi"; expect = "read-only file" },
    @{ tag = "rmdir_file";input = "rmdir docs/readme.txt"; expect = "not a directory" },
    # ---- 目录：建、往里写、非空拒绝、清空后删掉 ----
    @{ tag = "mkdir";     input = "mkdir work";       expect = "created directory work" },
    @{ tag = "mkdir_dup"; input = "mkdir work";       expect = "already exists" },
    @{ tag = "write_dir"; input = "write work/a.txt hi"; expect = "wrote 3 bytes to work/a.txt" },
    @{ tag = "rmdir_full";input = "rmdir work";       expect = "directory not empty" },
    @{ tag = "rm_in_dir"; input = "rm work/a.txt";    expect = "removed work/a.txt" },
    @{ tag = "rmdir";     input = "rmdir work";       expect = "removed directory work" },
    @{ tag = "write";     input = "write notes.txt hello smoke"; expect = "wrote" },
    @{ tag = "cat_new";   input = "cat notes.txt";    expect = "hello smoke" },
    @{ tag = "write_sub"; input = "write docs/made.txt in a subdir"; expect = "wrote" },
    @{ tag = "cat_sub";   input = "cat docs/made.txt"; expect = "in a subdir" },
    @{ tag = "rm";        input = "rm notes.txt docs/made.txt"; expect = "removed" },
    @{ tag = "rm_gone";   input = "cat notes.txt";    expect = "no such file" },
    # ---- ring 3 用户程序 ----
    # cs 的低两位就是 CPL：0x1b 的 3 证明程序确实跑在 ring 3，而不是被内核直接调用
    @{ tag = "run";        input = "run hello.bin";    expect = "Hello from ring 3!" },
    @{ tag = "run_ring3";  input = "run hello.bin";    expect = "cs = 0x001b" },
    @{ tag = "run_reject"; input = "run hello.bin";    expect = "write to kernel memory rejected: yes" },
    @{ tag = "run_exit";   input = "run hello.bin";    expect = "program exited with status 0" },
    # 用户态执行特权指令只杀程序，不杀内核：这两条是 M1 最关键的行为断言
    @{ tag = "run_crash";  input = "run crash.bin";    expect = "program terminated" },
    @{ tag = "run_fault";  input = "run crash.bin";    expect = "General Protection (#13)" },
    @{ tag = "run_status"; input = "run crash.bin";    expect = "program exited with status -14" },
    @{ tag = "alive";      input = "ls";               expect = "DOCS" },
    @{ tag = "mem";        input = "mem";              expect = "E820 memory map" },
    @{ tag = "bad";        input = "foo";              expect = "unknown command: foo" }
)

$failures = 0
Clear-Buffer

$caseIndex = 0
foreach ($case in $cases) {
    $caseIndex++
    if ($case.input) {
        Send-Line $case.input
    }
    $screen = Wait-ForText $case.expect $case.tag
    if ($screen -like "*$($case.expect)*") {
        Write-Host ("[{0,2}/{1}] PASS  {2,-12} 包含 '{3}'" -f $caseIndex, $cases.Count, $case.tag, $case.expect) -ForegroundColor Green
    } else {
        Write-Host ("[{0,2}/{1}] FAIL  {2,-12} 缺少 '{3}'" -f $caseIndex, $cases.Count, $case.tag, $case.expect) -ForegroundColor Red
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
