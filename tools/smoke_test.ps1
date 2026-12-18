# =============================================================================
# smoke_test.ps1 — 端到端回归测试
# =============================================================================
# 无头启动 QEMU，通过 monitor 的 sendkey 真实敲入命令，然后直接读 VGA 显存
# (0xB8000) 校验屏幕内容。不依赖截图，也不依赖任何 GUI。
#
# 盘有两种格式（FAT32 + MBR / FAT16 superfloppy），脚本先自己解析镜像的
# 分区表与 BPB 判断是哪一种，再据此决定"应当看到 FAT32 还是 FAT16"——
# 期望值来自盘本身，而不是手写死的常量，这样两套盘可以跑同一份用例：
#
#   powershell tools/smoke_test.ps1                        # 默认 build/disk.img
#   powershell tools/smoke_test.ps1 -Disk build/disk16.img # 旧盘
#
# 用法:
#   powershell tools/smoke_test.ps1 [-Qemu <path>] [-Disk <img>] [-Iso <iso>]
#                                   [-SkipFill] [-BootWaitSec <n>] [-Mode text|vbe]
#
# 退出码: 0 = 全部通过, 1 = 有失败项
# =============================================================================

param(
    [string]$Qemu,
    [string]$Iso,
    [string]$Disk,
    [int]$Port = 5720,
    [int]$BootWaitSec = 5,
    # fstest fill 要把 64 MiB 的盘写满再删干净，QEMU 里约十几秒；
    # 调界面时可以用 -SkipFill 跳过它。
    [switch]$SkipFill,
    # 只跑指定的用例（逗号分隔的 tag），完整矩阵太贵时用这个：
    #   -Only "run,run_ring3,run_exit"      几秒就完
    # 注意用例之间可能有状态依赖（cd/pwd、目录操作），只挑相对独立的跑。
    [string]$Only = "",
    # -Fast：日常回归用。跳过"每次开机都一模一样"的横幅检查（boot*）和满盘测试。
    # 改过启动路径 / 满盘逻辑 / 定时器之后再跑不带它的全量。
    [switch]$Fast,
    # -Skip "tag1,tag2"：显式排除若干 tag（支持 * 通配），比 -Fast 更灵活
    [string]$Skip = "",
    # -Mode text|vbe：用哪种显示后端跑这一轮。
    #   vbe  = -vga std（有 Bochs dispi，内核切开机就进 1024x768 像素模式）
    #   text = -vga cirrus（没有 dispi，vbe_probe() 失败，内核留在 80x25 文本）
    # 同一份用例两种模式都该绿：镜像地址来自 build/layout.json，读屏方式与后端无关。
    [ValidateSet("text", "vbe")]
    [string]$Mode = "vbe"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

# 构建产物 build/layout.json 是布局的唯一来源：字符镜像地址/大小都从它读，
# 脚本里不再写死地址（以前写死 0x83000，内核一改布局就可能读到别的变量）。
$layoutPath = Join-Path $root "build\layout.json"
if (-not (Test-Path $layoutPath)) {
    throw "缺少布局产物: $layoutPath（请先运行 build.ps1 或 mingw32-make）"
}
$layout = Get-Content -Raw -Encoding UTF8 $layoutPath | ConvertFrom-Json
$mirrorBase = [uint32]$layout.display_mirror_base
$mirrorBytes = [int]$layout.display_mirror_bytes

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

# ---------------------------------------------------------------- 盘格式探测

function Read-ImageBytes([string]$path, [long]$offset, [int]$count) {
    $stream = [System.IO.File]::OpenRead($path)
    try {
        $null = $stream.Seek($offset, [System.IO.SeekOrigin]::Begin)
        $buffer = New-Object byte[] $count
        $read = $stream.Read($buffer, 0, $count)
        if ($read -ne $count) { throw "读 $path 的偏移 $offset 时提前结束" }
        return $buffer
    } finally {
        $stream.Dispose()
    }
}

# 解析分区表与 BPB，返回变体、卷起点与簇数。
# 这一步同时是"镜像结构自洽"的第一道断言：解析失败说明 mkdisk.py 写坏了。
function Get-DiskVariant([string]$path) {
    $sector0 = Read-ImageBytes $path 0 512
    $volumeStart = 0
    $partitionType = $null

    if ($sector0[510] -eq 0x55 -and $sector0[511] -eq 0xAA) {
        foreach ($index in 0..3) {
            $base = 446 + $index * 16
            $type = $sector0[$base + 4]
            $start = [BitConverter]::ToUInt32($sector0, $base + 8)
            $length = [BitConverter]::ToUInt32($sector0, $base + 12)
            if (@(0x01, 0x04, 0x06, 0x0B, 0x0C, 0x0E) -contains $type -and $start -gt 0 -and $length -gt 0) {
                $volumeStart = $start
                $partitionType = $type
                break
            }
        }
    }

    if ($volumeStart -gt 0) {
        $bpb = Read-ImageBytes $path ([long]$volumeStart * 512) 512
    } else {
        $bpb = $sector0
    }

    $bytesPerSector = [BitConverter]::ToUInt16($bpb, 11)
    $sectorsPerCluster = [int]$bpb[13]
    $reserved = [BitConverter]::ToUInt16($bpb, 14)
    $numFats = [int]$bpb[16]
    $rootEntries = [BitConverter]::ToUInt16($bpb, 17)
    $total16 = [BitConverter]::ToUInt16($bpb, 19)
    $fat16 = [BitConverter]::ToUInt16($bpb, 22)
    $total32 = [BitConverter]::ToUInt32($bpb, 32)
    $fat32 = [BitConverter]::ToUInt32($bpb, 36)

    if ($bytesPerSector -ne 512) { throw "BPB 的扇区大小是 $bytesPerSector，不是 512" }
    if ($sectorsPerCluster -eq 0) { throw "BPB 的簇大小是 0" }

    $total = if ($total16 -ne 0) { $total16 } else { $total32 }
    $fatSize = if ($fat16 -ne 0) { $fat16 } else { $fat32 }
    if ($total -eq 0 -or $fatSize -eq 0) { throw "BPB 缺少总扇区数或 FAT 大小" }

    $rootSectors = [int][math]::Ceiling($rootEntries * 32 / 512)
    $dataStart = $reserved + $numFats * $fatSize + $rootSectors
    $clusters = [int][math]::Floor(($total - $dataStart) / $sectorsPerCluster)

    if ($clusters -ge 65525) { $variant = "FAT32" }
    elseif ($clusters -ge 4085) { $variant = "FAT16" }
    else { throw "簇数 $clusters 属于 FAT12 范围，本内核不支持" }

    return [pscustomobject]@{
        Variant   = $variant
        VolumeStart = $volumeStart
        Clusters  = $clusters
        ClusterBytes = $sectorsPerCluster * 512
        Mbr       = ($partitionType -ne $null)
    }
}

$diskInfo = Get-DiskVariant $Disk
Write-Host ("测试盘: {0}  {1}, {2} 个簇 × {3} 字节, 卷起点 LBA {4}" -f `
    (Split-Path -Leaf $Disk), $diskInfo.Variant, $diskInfo.Clusters, `
    $diskInfo.ClusterBytes, $diskInfo.VolumeStart) -ForegroundColor Cyan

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

# 没有 dispi 的卡（cirrus）会让内核留在文本模式；std 的 dispi 让它切像素模式
$vga = "std"
if ($Mode -eq "text") { $vga = "cirrus" }


$process = Start-Process -FilePath $Qemu -ArgumentList @(
    "-cdrom", $iso,
    "-drive", "file=$workDisk,format=raw,if=ide,index=0",
    "-boot", "order=d",
    "-vga", $vga,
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
        # 注意用 -cmatch：PowerShell 的 -match 默认不区分大小写，'D' 会落进 [a-z]
        # 分支然后被当成键名 "D" 发给 QEMU（QEMU 只认小写，字符就这么静默丢了）。
        $text = [string]$character
        $keyName = if ($text -cmatch '^[a-z0-9]$') {
            $text
        } elseif ($text -cmatch '^[A-Z]$') {
            'shift-' + $text.ToLower()
        } elseif ($text -ceq ' ') {
            'spc'
        } elseif ($text -ceq '/') {
            'slash'
        } elseif ($text -ceq '.') {
            'dot'
        } elseif ($text -ceq '-') {
            'minus'
        } elseif ($text -ceq '|') {
            'shift-backslash'          # 管道符
        } elseif ($text -ceq '"') {
            'shift-apostrophe'
        } elseif ($text -ceq '_') {
            'shift-minus'
        } else {
            throw "测试脚本尚未映射字符: '$character'"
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
    $writer.WriteLine(("pmemsave 0x{0:X} {1} {2}" -f $mirrorBase, $mirrorBytes, $path))
    Start-Sleep -Milliseconds 300
    Clear-Buffer
    return (Read-ScreenText $path)
}

# 字面子串匹配。不能用 -like：它把 [ ] * ? 当通配符，而用例里就有
# "argv[1] = alpha" 这种期望（[1] 会被当成字符集，然后就永远匹配不上）。
function Test-Contains([string]$text, [string]$needle) {
    return $text.IndexOf($needle, [System.StringComparison]::Ordinal) -ge 0
}

# 反复抓屏直到出现期望文本，避免依赖"等多久才稳定"这种脆弱假设
function Wait-ForText([string]$needle, [string]$tag, [int]$timeoutMs = 5000) {
    $deadline = (Get-Date).AddMilliseconds($timeoutMs)
    $screen = ""
    do {
        $screen = Save-Screen $tag
        if (Test-Contains $screen $needle) {
            return $screen
        }
        Start-Sleep -Milliseconds 150
    } while ((Get-Date) -lt $deadline)
    return $screen
}

# ---------------------------------------------------------------- 测试用例

$variant = $diskInfo.Variant

$cases = @(
    # 自检行按实际挂载结果打印：FAT32 盘必须报 FAT32，旧盘必须报 FAT16
    @{ tag = "boot";      input = $null;              expect = "$variant filesystem" },
    # 阶段 4：启动时上传的自定义字形（自检行会打印字体来源）
    @{ tag = "boot_font"; input = $null;              expect = "VGA font (" },
    # 阶段 6：分页自检行（映射错了这一行就变成 [fail]）
    @{ tag = "boot_paging"; input = $null;            expect = "paging + guard pages" },
    # 阶段 7：PIT 自检行（读回的计数器不合理就变成 [fail]）
    @{ tag = "boot_pit"; input = $null;               expect = "PIT 100 Hz" },
    # 阶段 8：进程表自检行
    @{ tag = "boot_proc"; input = $null;              expect = "process table (pid 0 = shell)" },
    # M4b：页框池
    @{ tag = "boot_frames"; input = $null;            expect = "physical frames:" },
    # D1a：管道对象的自检（写满、EOF、槽位回收）在启动时跑一遍
    @{ tag = "boot_pipes"; input = $null;             expect = "pipe buffers (4 x 512 bytes)" },
    @{ tag = "boot_rtc"; input = $null;               expect = "real time clock" },
    @{ tag = "boot_vbe"; input = $null;
       expect = $(if ($Mode -eq "text") { "vbe: no dispi interface" } else { "vbe: bochs dispi id" }) },
  @{ tag = "boot_display"; input = $null;           expect = "display selftest:" },
  @{ tag = "boot_mode"; input = $null;
     expect = $(if ($Mode -eq "text") { "display: text" } else { "display: framebuffer" }) },
    @{ tag = "help";      input = "help";             expect = "list all commands" },
    # 命令表 23 条、每页 20 行：fstest 在第二页，按一次空格才看得到
    @{ tag = "help_more"; input = "help";             expect = "-- more --" },
    @{ tag = "help_fstest"; input = $null; keys = @("spc"); expect = "filesystem self-tests" },
    @{ tag = "ls";        input = "ls";               expect = "DOCS" },
    @{ tag = "ls_docs";   input = "ls docs";          expect = "NOTES.TXT" },
    # 阶段 24：根目录只有 DOCS 与只读的 BIN（程序都搬进去了，裸名按 PATH 找）
    @{ tag = "ls_count";  input = "ls";               expect = "2 entries" },
    @{ tag = "ls_bin";    input = "ls bin";           expect = "hello.exe" },
    @{ tag = "bin_mkdir"; input = "mkdir bin/x";      expect = "directory is read-only" },
    @{ tag = "bin_write"; input = "write bin/x.txt hi"; expect = "directory is read-only" },
    @{ tag = "bin_rm";    input = "rm bin/hello.exe"; expect = "directory is read-only" },
    @{ tag = "bin_mv";    input = "mv bin/hello.exe /x.exe"; expect = "directory is read-only" },
    @{ tag = "path_show"; input = "path";             expect = "path: /BIN" },
    @{ tag = "path_bad";  input = "path /nope";       expect = "no such file" },
    @{ tag = "path_rel";  input = "path docs";        expect = "must be an absolute path" },
    @{ tag = "cmd_case";  input = "ECHO hi";          expect = "`nhi  " },
    # ---- 阶段 5：cd / pwd / df / help <cmd> ----
    @{ tag = "help_one";  input = "help ls";          expect = "20 entries per page" },
    @{ tag = "help_bad";  input = "help nosuch";      expect = "no such command" },
    @{ tag = "df";        input = "df";               expect = "total," },
    @{ tag = "mkdir_a";   input = "mkdir a";          expect = "created directory a" },
    # 相对路径也能建目录：a/b 建在 a 里面
    @{ tag = "mkdir_ab";  input = "mkdir a/b";        expect = "created directory a/b" },
    # 一次输入多行：cd 之后 pwd 必须打印新目录。pwd 的输出行是 "/a/b" 加 77 个空格，
    # 用 "换行 + 路径 + 两个空格" 匹配，才不会误中屏幕上别的、以 /a 开头的旧行。
    @{ tag = "pwd_deep";  input = @("cd a/b", "pwd"); expect = "`n/a/b  " },
    @{ tag = "write_rel"; input = "write inside.txt hi"; expect = "wrote 3 bytes to inside.txt" },
    # 子进程继承 shell 的 cwd：此时在 /a/b，run 的程序用相对路径打开 inside.txt
    @{ tag = "cwd_inherit"; input = "run wc.exe inside.txt"; expect = "wc: inside.txt" },
    @{ tag = "pwd_parent";input = @("cd ..", "pwd");  expect = "`n/a  " },
    # 现在在 /a，inside.txt 在 /a/b 里：找不到就说明 cwd 真的生效了
    @{ tag = "cd_effect"; input = "cat inside.txt";   expect = "no such file" },
    @{ tag = "pwd_root";  input = @("cd /", "pwd");   expect = "`n/  " },
    # ---- 阶段 5：ls 分页（25 个文件 > 每页 20 条）。分页时 shell 停在提示上，
    # 屏幕不再变化，所以"看到提示"和"按键继续"拆成两个用例，各断言一件事 ----
    @{ tag = "many";      input = "fstest many";      expect = "created 25 files" },
    @{ tag = "ls_more";   input = "ls many";          expect = "-- more --" },
    @{ tag = "ls_page2";  input = $null; keys = @("spc"); expect = "25 entries" },
    @{ tag = "many_clean";input = "fstest many clean"; expect = "removed 25 files" },
    # ---- 阶段 5：cat 分页（README 26 行、NOTES 29 行，都超过 22 行一页）----
    @{ tag = "cat_more";  input = "cat docs/readme.txt"; expect = "-- more --" },
    # README.TXT 现在 68 行（四页），所以要按三次空格才看到最后一行
    @{ tag = "cat";       input = $null; keys = @("spc", "spc", "spc"); expect = "design notes" },
    @{ tag = "cat_nested_more"; input = "cat docs/notes.txt"; expect = "-- more --" },
    # NOTES.TXT 现在 79 行（四页），所以要按三次空格
    @{ tag = "cat_nested"; input = $null; keys = @("spc", "spc", "spc"); expect = "orphaned clusters" },
    @{ tag = "info";      input = "info";             expect = "label 'SYSTEM'" },
    @{ tag = "info_variant"; input = "info";          expect = "$variant, label" },
    # M4b：页框池的用量（info 现在顺带报内存）
    @{ tag = "info_frames"; input = "info";           expect = "frames used" },
    # ---- 字形：默认自定义字形，能一键回到 ROM 字形（可回退） ----
    @{ tag = "font";      input = "font";             expect = "font: custom 8x16" },
    @{ tag = "font_rom";  input = "font rom";         expect = "font: VGA ROM 8x16" },
    @{ tag = "font_back"; input = "font custom";      expect = "font: custom 8x16" },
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
    @{ tag = "run";        input = "run hello.exe";    expect = "Hello from ring 3!" },
    @{ tag = "run_ring3";  input = "run hello.exe";    expect = "cs = 0x001b" },
    @{ tag = "run_reject"; input = "run hello.exe";    expect = "write to kernel memory rejected: yes" },
    @{ tag = "run_exit";   input = "run hello.exe";    expect = "program exited with status 0" },
    # ---- 阶段 24：/BIN + PATH：裸名字直接跑，run 也接受裸名 ----
    @{ tag = "bin_bare";   input = "hello alpha beta"; expect = "argc = 3" },
    @{ tag = "bin_bare_arg"; input = "hello alpha beta"; expect = "argv[1] = alpha" },
    @{ tag = "bin_run";    input = "run hello alpha beta"; expect = "argv[2] = beta" },
    # ---- M5a-2：main / argv / printf / malloc / 读任意文件 ----
    @{ tag = "run_argv";   input = "run hello.exe alpha beta"; expect = "argc = 3" },
    @{ tag = "run_argv2";  input = "run hello.exe alpha beta"; expect = "argv[1] = alpha" },
    @{ tag = "run_malloc"; input = "run hello.exe";    expect = "verify ok" },
    @{ tag = "cat_arg";    input = "run more.exe docs/notes.txt"; expect = "more: end of file" },
    # ---- M6a：mv（改目录项，不搬数据）与 cp（用户程序读写文件）----
    @{ tag = "mv_write";  input = "write a.txt hello mv"; expect = "wrote" },
    @{ tag = "mv";        input = "mv a.txt b.txt";       expect = "renamed a.txt to b.txt" },
    @{ tag = "mv_gone";   input = "cat a.txt";            expect = "no such file" },
    @{ tag = "mv_content";input = "cat b.txt";            expect = "hello mv" },
    @{ tag = "mv_missing";input = "mv nope.txt x.txt";    expect = "no such file" },
    @{ tag = "cp";        input = "run cp.exe b.txt c.txt"; expect = "cp: b.txt -> c.txt" },
    @{ tag = "cp_rm";     input = "rm b.txt";             expect = "removed" },
    @{ tag = "cp_clean";  input = "rm c.txt";             expect = "removed" },
    # ---- M6b：流式复制（open 写模式 + pwrite，与文件大小无关）----
    @{ tag = "cp_stream";    input = "run cp.exe docs/notes.txt copy.txt";
       expect = "cp: docs/notes.txt -> copy.txt" },
    # 复制出来的内容要能被 grep 原样找到
    @{ tag = "cp_stream_ok"; input = "run grep.exe Deliberate copy.txt";
       expect = "Deliberate non-goals" },
    @{ tag = "grep_one";     input = "run grep.exe identity docs/notes.txt";
       expect = "identity mapped: virtual == physical" },
    @{ tag = "grep_zero";    input = "run grep.exe zzzz docs/notes.txt";
       expect = "0 lines matched" },
    @{ tag = "cp_stream_rm"; input = "rm copy.txt"; expect = "removed" },
    # 写模式必须先把目标清空：否则旧内容的尾巴会留在文件里
    @{ tag = "trunc_write";  input = "write t.txt zzzzzzzzzzzzzzzzzzzzzzzzzzzzz"; expect = "wrote" },
    @{ tag = "trunc_small";  input = "write small.txt hi"; expect = "wrote" },
    @{ tag = "trunc_cp";     input = "run cp.exe small.txt t.txt";
       expect = "cp: small.txt -> t.txt (3 bytes)" },
    @{ tag = "trunc_size";   input = "ls"; expect = "3 bytes" },
    @{ tag = "trunc_clean";  input = "rm t.txt small.txt"; expect = "removed" },
    # ---- ed：基于 userlib FILE* 的简单行编辑器 ----
    @{ tag = "ed_create"; input = @("ed ed.txt", "a", "first line", "second line", ".", "w", "q");
       expect = "ed: wrote 2 lines to ed.txt" },
    @{ tag = "ed_read"; input = "cat ed.txt"; expect = "second line" },
    @{ tag = "ed_edit"; input = @("ed ed.txt", "i 2", "inserted", ".", "d 1", "s 2 changed", "w", "q");
       expect = "ed: wrote 2 lines to ed.txt" },
    @{ tag = "ed_check"; input = "cat ed.txt"; expect = "changed" },
    @{ tag = "ed_wc"; input = "run wc.exe ed.txt"; expect = "2 lines, 2 words, 17 bytes" },
    @{ tag = "ed_clean"; input = "rm ed.txt"; expect = "removed" },
    @{ tag = "help_cls"; input = "help cls"; expect = "clear the screen" },
    # ---- 用户侧 libc：argv 解析 + qsort + printf 的端到端例子 ----
    @{ tag = "libc_sort";  input = "run sort.exe 5 3 9 1 -2"; expect = "-2 1 3 5 9" },
    # snprintf：格式化到缓冲区再打印（宽度/零填充/十六进制都要对）
    @{ tag = "libc_snprintf"; input = "run hello.exe";  expect = "snprintf: ok 00042 beef" },
    # free list：同样大小的请求要复用刚释放的块（bump 分配器时代不可能）
    @{ tag = "libc_free";     input = "run hello.exe alpha beta"; expect = "free reuse: yes" },
    # ---- 阶段 25：补全 libc（stdio/time/math/signal + SYS_SEEK/DELETE/RENAME/TIME/TICKS）----
    @{ tag = "libctest_run";    input = "run libctest"; expect = "libc failures: 0" },
    @{ tag = "libctest_exit";   input = "run libctest"; expect = "program exited with status 42" },
    @{ tag = "libctest_atexit"; input = "run libctest"; expect = "atexit ran" },
    @{ tag = "libctest_time";   input = "run libctest"; expect = "time and gmtime: ok" },
    @{ tag = "libctest_math";   input = "run libctest"; expect = "math: ok" },
    # 阶段 26：setjmp/longjmp 与 64 位运行时辅助函数在目标机上也要跑通
    @{ tag = "libctest_setjmp";    input = "run libctest"; expect = "setjmp: ok" },
    @{ tag = "libctest_runtime64"; input = "run libctest"; expect = "runtime64: ok" },
    # ---- 阶段 27：匿名 mmap、mprotect/munmap、超过 3.4 MiB 的大块 malloc ----
    @{ tag = "mmaptest_malloc"; input = "run mmaptest"; expect = "mmaptest: malloc ok" },
    @{ tag = "mmaptest_big";    input = "run mmaptest"; expect = "mmaptest: big map ok" },
    @{ tag = "mmaptest_protect"; input = "run mmaptest"; expect = "mmaptest: mprotect ok" },
    @{ tag = "mmaptest_errors"; input = "run mmaptest"; expect = "mmaptest: error paths ok" },
    @{ tag = "mmaptest_pass";   input = "run mmaptest"; expect = "mmaptest: ok" },
    # ---- 阶段 28a：文件对象、dup/dup2/fcntl、目录、cwd、stat ----
    @{ tag = "fdtest_dup";       input = "run fdtest"; expect = "fdtest: dup ok" },
    @{ tag = "fdtest_stat";      input = "run fdtest"; expect = "fdtest: stat_fcntl ok" },
    @{ tag = "fdtest_dir";       input = "run fdtest"; expect = "fdtest: dir ok" },
    @{ tag = "fdtest_cwd";       input = "run fdtest"; expect = "fdtest: cwd ok" },
    @{ tag = "fdtest_errors";    input = "run fdtest"; expect = "fdtest: errors ok" },
    @{ tag = "fdtest_pass";      input = "run fdtest"; expect = "fdtest: ok" },
    # strerror：系统调用的负错误码要翻成人话
    # libc 文件流：fopen/fread/ftell 的端到端例子
    # 管道：D1 的端到端验证（cat 读文件 -> grep 从 stdin 过滤）
    @{ tag = "pipe_run"; input = "run more.exe docs/notes.txt"; expect = "more: end of file" },
    @{ tag = "pipe_grep"; input = "run more.exe docs/notes.txt | grep.exe identity"; expect = "identity mapped"; absent = "unknown error" },
    @{ tag = "pipe_status"; input = $null; expect = "pipeline: status 0 | 0" },
    # PATH 上裸名字也能进管道：左段、右段都按 PATH 解析
    @{ tag = "pipe_bare"; input = "more.exe docs/notes.txt | grep identity"; expect = "identity mapped" },
    @{ tag = "pipe_bare_status"; input = $null; expect = "pipeline: status 0 | 0" },
    @{ tag = "pipe_noleft"; input = "run | hello.exe"; expect = "missing program before '|'" },
    @{ tag = "pipe_noright"; input = "run hello.exe |"; expect = "missing program after '|'" },
    @{ tag = "pipe_two"; input = "run hello.exe | more.exe | more.exe"; expect = "only one pipe is supported" },
    @{ tag = "libc_wc"; input = "run wc.exe docs/notes.txt"; expect = "wc: docs/notes.txt" },
    # stdin：程序用 getchar() 逐字符读键盘（D2）
    # E1：RTC 与 date 命令（真机上时间可能是 2000 年，断言只看格式）
    @{ tag = "date";      input = "date";             expect = ":" },
    @{ tag = "libc_stdin"; input = "run ask.exe"; keys = @("b", "o", "b", "ret");
       expect = "hi, bob" },
    # fopen 失败要带上 strerror 的那句
    @{ tag = "libc_wc_missing"; input = "run wc.exe nope.txt"; expect = "no such file or directory" },
    @{ tag = "libc_strerror"; input = "run cp.exe nope.txt out.txt";
       expect = "no such file or directory" },
    # ---- 终端体验：命令历史（上下键）----
    @{ tag = "hist_mkdir"; input = "mkdir hist";          expect = "created directory hist" },
    @{ tag = "hist_marker"; input = "echo marker7";       expect = "marker7" },
    # Up 两次（跳过 echo marker7）回到 "mkdir hist" 再回车：目录还在，所以必须报
    # already exists —— 这一条证明执行的确实是历史里那条命令
    @{ tag = "hist_recall"; input = $null; keys = @("up", "up", "ret"); expect = "already exists" },
    @{ tag = "hist_clean"; input = "rmdir hist";          expect = "removed directory hist" },
    # ---- 终端体验：滚屏回看（逐行 / 翻屏 / Home / End）----
    # Shift+Up 一次只退一行：23 + 2 = 25（用 cat 的输出先把历史撑起来）
    @{ tag = "scroll_line"; input = "cat docs/notes.txt"; keys = @("spc", "spc", "spc", "pgup", "shift-up", "shift-up");
       expect = "scrollback: 25 line" },
    @{ tag = "scroll_back"; input = $null; keys = @("pgup");  expect = "scrollback:" },
    # 翻回实时视图：状态条必须消失，提示符还在
    @{ tag = "scroll_home"; input = $null; keys = @("home"); expect = "scrollback:" },
    # 回看时后台输出不抢屏：tick 每 30 ms 打一行，翻回去之后状态条必须留下 "(+N new)"
    @{ tag = "scroll_sticky"; input = "tick 200"; keys = @("pgup"); expect = "new)" },
    # End 直接回实时视图：状态条必须消失
    @{ tag = "scroll_live"; input = $null; keys = @("end"); expect = "system:"; absent = "scrollback:"; timeout = 12000 },
    # ---- M5a：PE 加载器。乱写的文件必须被拒绝，而不是"跳到第一个字节" ----
    @{ tag = "write_bad";  input = "write bad.exe hi";  expect = "wrote 3 bytes to bad.exe" },
    # 裸名走 PATH（/BIN），根目录里的文件要写路径
    @{ tag = "run_bad";    input = "run /bad.exe";      expect = "not a PE image" },
    @{ tag = "alive_bad";  input = "ls";                expect = "DOCS" },
    # 用户态执行特权指令只杀程序，不杀内核：这两条是 M1 最关键的行为断言
    @{ tag = "run_crash";  input = "run crash.exe";    expect = "program terminated" },
    @{ tag = "run_fault";  input = "run crash.exe";    expect = "General Protection (#13)" },
    @{ tag = "run_status"; input = "run crash.exe";    expect = "program exited with status -14" },
    # ---- 阶段 6：分页。两种 #PF 各一条：页存在但权限不够 / 页根本不存在 ----
    # fault.exe 往 0x9000（内核镜像）写一个字节：那一页的 U/S=0，所以错误码 bit0=1
    @{ tag = "run_pf_cr2";  input = "run fault.exe";   expect = "CR2=0x00009000" },
    @{ tag = "run_pf_cause";input = "run fault.exe";   expect = "protection violation, write, user" },
    @{ tag = "run_pf_exit"; input = "run fault.exe";   expect = "program exited with status -15" },
    # guard.exe 把 esp 挪到用户栈下面那一页（0x7FFEF000，没映射）：bit0=0
    @{ tag = "run_guard_cr2";   input = "run guard.exe"; expect = "CR2=0x7ffef000" },
    @{ tag = "run_guard_cause"; input = "run guard.exe"; expect = "page not present, write, user" },
    @{ tag = "run_guard_exit";  input = "run guard.exe"; expect = "program exited with status -15" },
    # ---- 阶段 7：时间片。spin.exe 是死循环且不做系统调用，唯一的出路是 IRQ0。
    # 如果 PIT 没在走，这一条会一直等到 5 秒超时才失败 ----
    @{ tag = "run_spin_kill";   input = "run spin.exe";  expect = "cpu budget exceeded" },
    @{ tag = "run_spin_status"; input = "run spin.exe";  expect = "program exited with status -100" },
    @{ tag = "alive";      input = "ls";               expect = "DOCS" },
    @{ tag = "mem";        input = "mem";              expect = "E820 memory map" },
    # ---- 阶段 6：页表实况 + 自检。断言的是"0 failed"，不是具体条数，
    # 这样以后往 paging_test.c 里加探针不必回来改这里 ----
    @{ tag = "paging_head"; input = "paging";          expect = "paging: CR3=0x" },
    @{ tag = "paging_mode"; input = "paging";          expect = "(PG=1, WP=1)" },
    # M4b 之后用户窗口是每进程的：pid 0 的空间里 0x400000 必须是空的
    @{ tag = "paging_kernel"; input = "paging";        expect = "0x00000000-0x00084000" },
    @{ tag = "paging_nowindow"; input = "paging";      expect = "0x00400000-0x80000000  not mapped" },
    @{ tag = "paging_pass"; input = "paging";          expect = "paging checks:" },
    @{ tag = "paging_fail"; input = "paging";          expect = ", 0 failed" },
    # ---- 阶段 8：进程表、后台程序、回收。两个 spin 会让 CPU 在 3 个可运行实体
    # 之间轮转（shell + 2 个进程），所以 shell 响应会慢一点，但必须仍然响应 ----
    @{ tag = "ps_idle";   input = "ps";                expect = "processes: 1 alive, 0 exited" },
    @{ tag = "spawn1";    input = "spawn spin.exe";    expect = "spawned pid 1 in the background" },
    @{ tag = "spawn2";    input = "spawn spin.exe";    expect = "spawned pid 2 in the background" },
    @{ tag = "ps_two";    input = "ps";                expect = "processes: 3 alive, 0 exited" },
    # M4b：程序窗口与用户栈都是每进程的，所以两个**不同**的程序可以同时活着
    # （M4 时代这里会被"共用窗口"拒掉）
    # 一条用例证明三件事：spawn 被接受（M4 时代这里会被"共用窗口"拒掉）、
    # 新进程有自己的地址空间、程序能读文件。不要去断言 "spawned pid 3"——
    # cat 自己的 26 行输出会把它滚出屏幕（第一次跑就踩了）。
    # 注意：more.exe 无参数时读 stdin（D2 之后），后台跑会把键盘抢走、后面的用例全崩。
    @{ tag = "spawn_cat"; input = "spawn more.exe docs/readme.txt"; expect = "more: end of file" },
    @{ tag = "kill1";     input = "kill 1";            expect = "killed pid 1" },
    @{ tag = "kill2";     input = "kill 2";            expect = "killed pid 2" },
    @{ tag = "ps_zombie"; input = "ps";                expect = "processes: 1 alive, 3 exited" },
    @{ tag = "reap_all";  input = "reap";              expect = "reaped 3 processes" },
    @{ tag = "ps_after";  input = "ps";                expect = "processes: 1 alive, 0 exited" },
    # 回收之后页框必须一个不剩（hello 的 96 KiB 堆也在里面）——漏一页这里就不是 0
    @{ tag = "frames_clean"; input = "info";           expect = "0 of " },
    @{ tag = "kill_bad";  input = "kill 99";           expect = "no such process" },
    @{ tag = "bad";        input = "foo";              expect = "unknown command: foo" },
    # ---- 文件系统自检：跨 256 个簇的大文件、255 字符名字、满盘 ----
    @{ tag = "fstest_big";   input = "fstest big";     expect = "read back byte for byte" },
    @{ tag = "fstest_names"; input = "fstest names";   expect = "255 chars created" },
    @{ tag = "fstest_256";   input = "fstest names";   expect = "256 chars rejected" },
    @{ tag = "fstest_usage"; input = "fstest bogus";   expect = "usage: fstest" },
    # fsck：干净卷 -> 故意漏两个簇 -> 必须报出来 -> 还回去 -> 又干净
    @{ tag = "fsck_clean";   input = "fsck";           expect = "fsck: clean" },
    @{ tag = "fsck_leak";    input = "fstest leak 2";  expect = "leaked 2 cluster" },
    @{ tag = "fsck_orphans"; input = "fsck";           expect = "2 orphan cluster(s)" },
    @{ tag = "fsck_unleak";  input = "fstest unleak";  expect = "freed 2 leaked cluster" },
    @{ tag = "fsck_after";   input = "fsck";           expect = "fsck: clean" }
)

if ($Fast) {
    $FastSkip = "boot,boot_display,boot_font,boot_paging,boot_pit,boot_proc,boot_frames,boot_pipes,boot_rtc,boot_vbe"
    $Skip = if ($Skip -ne "") { "$Skip,$FastSkip" } else { $FastSkip }
    $SkipFill = $true
}

if ($Skip -ne "") {
    $excluded = $Skip -split "," | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" }
    $before = $cases.Count
    $cases = @($cases | Where-Object {
        $tag = $_.tag
        -not ($excluded | Where-Object { $tag -like $_ })
    })
    Write-Host ("跳过 {0} 项（{1}）" -f ($before - $cases.Count), ($excluded -join ", ")) -ForegroundColor DarkGray
}

if ($Only -ne "") {
    $wanted = $Only -split "," | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" }
    $cases = $cases | Where-Object { $wanted -contains $_.tag }
    if ($cases.Count -eq 0) { throw "-Only 没有匹配到任何用例: $Only" }
    Write-Host ("只跑 {0} 项: {1}" -f $cases.Count, ($wanted -join ", ")) -ForegroundColor Yellow
}

if (-not $SkipFill) {
    $cases += @{ tag = "fstest_fill"; input = "fstest fill"; expect = "free clusters back to" }
    $cases += @{ tag = "after_fill";  input = "ls";          expect = "DOCS" }
}

$failures = 0
Clear-Buffer

$caseIndex = 0
foreach ($case in $cases) {
    $caseIndex++
    if ($case.input -is [array]) {
        foreach ($line in $case.input) { Send-Line $line }
    } elseif ($case.input) {
        Send-Line $case.input
    }
    # 分页的命令需要按键才能走完；按键先进键盘队列，命令执行到分页时取走
    if ($case.keys) {
        foreach ($key in $case.keys) {
            Send-Key $key
            Start-Sleep -Milliseconds 120
        }
    }
    # fstest fill 要写满 64 MiB 再删干净，给它更长的超时；scroll_live 要等
    # tick 200（约 6 s）打完并回到提示符，5 s 默认超时在临界点上，单独放宽。
    $timeout = if ($case.timeout) { $case.timeout } elseif ($case.tag -eq "fstest_fill") { 120000 } else { 5000 }
    $screen = Wait-ForText $case.expect $case.tag $timeout
    $absent_ok = $true
    if ($case.absent -and (Test-Contains $screen $case.absent)) { $absent_ok = $false }
    if ((Test-Contains $screen $case.expect) -and $absent_ok) {
        Write-Host ("[{0,2}/{1}] PASS  {2,-14} 包含 '{3}'" -f $caseIndex, $cases.Count, $case.tag, $case.expect) -ForegroundColor Green
    } else {
        Write-Host ("[{0,2}/{1}] FAIL  {2,-14} 缺少 '{3}'" -f $caseIndex, $cases.Count, $case.tag, $case.expect) -ForegroundColor Red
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
Write-Host "`n全部 $($cases.Count) 项通过 ($($diskInfo.Variant) 盘)" -ForegroundColor Green
exit 0
