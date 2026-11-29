#Requires -Version 5.1
<#
.SYNOPSIS
    三项验收：默认条目可启动数量、悬停放大帧计时、小部件宿主资源占用。

.DESCRIPTION
    默认条目可启动性：静态检查 defaultItems 种子与系统可执行文件，确认每个默认条目都能点击启动
    （App 条目按本机是否装了对应 exe 折算，非 App 条目恒可启动）。

    帧计时：以 QT_LOGGING_RULES="mydock.paint.debug=true" 启动 my_dock.exe，
    程序在每次 paintEvent 输出一行「frame cost_us=<绘制耗时> interval_us=<与上一帧间隔>」。
    采集结束后统计：
      - 绘制耗时（cost）：平均、P50、P95、P99、最大值；
      - 帧间隔（interval）：只统计 ≤ GapMs 的间隔（更大的视为鼠标停顿，不算掉帧），
        给出平均帧率、P95、超过 16.7ms 与 33.3ms 的比例。
    判定：有效间隔 ≥ 30 个、cost P99 < 8ms、超过 33.3ms 的间隔 < 1% 时通过。

    采集期间需要鼠标在 dock 上来回划动：
      - 默认手动：脚本提示后由你在 FrameCaptureSec 秒内划动；
      - -AutoSweep：脚本用 SetCursorPos 先在停靠边唤出 dock，再按 SweepHz 频率
        沿图标排列方向来回移动光标，结束后把光标放回原位。只移动光标，不点击。

    -Widgets：不采帧，改测小部件宿主的资源占用。流程是「确认没有已运行的
    dock/宿主 → 启动 my_dock.exe → 等它拉起 my_dock_widgets.exe → 采集宿主私有工作集
    与平均 CPU → 关闭 dock」。判定阈值：私有工作集 < 60 MB、静音空闲 30 秒平均 CPU < 1%
    （播放音频时频谱 CPU < 5% 要在放音频时另跑一次，本脚本只测静音空闲）。
    这项会真的在宿主桌面拉起 dock，因此要求没有已运行实例；找不到宿主进程直接报错退出。

    my_dock 是单实例程序：已有实例在运行时帧计时无法采集，脚本会提示并跳过。
    采集结束时向 dock 窗口发送 WM_CLOSE 正常退出（会注销 AppBar），超时才强制结束。

.PARAMETER Preset
    使用 build/<Preset>/ 下的产物，默认 release（帧率以 Release 为准）。

.PARAMETER FrameCaptureSec
    帧计时采集时长（秒），默认 10。

.PARAMETER AutoSweep
    自动移动光标扫过 dock；不加时由人手动划动。

.PARAMETER SweepHz
    自动扫动时的光标移动频率，默认 120（接近常见鼠标上报率的下限）。

.PARAMETER GapMs
    帧间隔超过该值视为停顿，不计入帧率统计，默认 100。

.PARAMETER FrameOnly
    跳过条目可启动性检查，只做帧计时。

.PARAMETER Widgets
    不做条目与帧计时，只做宿主资源度量（会拉起 dock 与宿主，结束后关闭）。

.PARAMETER DurationSeconds
    -Widgets 的采集时长（秒），默认 30：静音空闲 CPU 的判定就按 30 秒平均算。

.EXAMPLE
    .\scripts\metrics.ps1 -FrameOnly -AutoSweep
    .\scripts\metrics.ps1 -FrameCaptureSec 15
    .\scripts\metrics.ps1 -Widgets -Preset release
#>
[CmdletBinding()]
param(
    [string]$DockExe = '',
    [ValidateSet('debug', 'release')]
    [string]$Preset = 'release',
    [ValidateRange(2, 120)]
    [int]$FrameCaptureSec = 10,
    [switch]$AutoSweep,
    [ValidateRange(30, 500)]
    [int]$SweepHz = 120,
    [ValidateRange(20, 2000)]
    [double]$GapMs = 100,
    [switch]$FrameOnly,
    [switch]$Widgets,
    [ValidateRange(5, 600)]
    [int]$DurationSeconds = 30
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repo = $PSScriptRoot | Split-Path -Parent
. (Join-Path $PSScriptRoot 'env.ps1') | Out-Null

if (-not $DockExe) {
    $DockExe = Join-Path $repo "build\$Preset\my_dock.exe"
}

# ---------------------------------------------------------------- 默认条目可启动性
$m1Result = '未执行（-FrameOnly）'
if (-not $FrameOnly -and -not $Widgets) {
    Write-Host '=== 验收：默认条目可启动数量 ===' -ForegroundColor Cyan

    # 种子表就是事实来源：每行形如 {"id", "名称", "target", ItemClass::Xxx}
    # 这里连类型一起捕获，App / 非 App 的分类都从表里推导，脚本不再另存一份清单
    $modelSrc = Get-Content (Join-Path $repo 'src\core\DockModel.cpp') -Encoding utf8 -Raw
    $seedMatches = [regex]::Matches($modelSrc, '"[^"]+",\s*"[^"]+",\s*"[^"]*",\s*ItemClass::(\w+)')
    Write-Host "  defaultItems 种子条目数：$($seedMatches.Count)"
    $appStems = @()
    $nonAppCount = 0
    foreach ($seed in $seedMatches) {
        if ($seed.Groups[1].Value -eq 'App') {
            # App 条目的 id 就是 exe 主名，defaultItems() 用「id + .exe」找可执行文件
            $appStems += [regex]::Match($seed.Value, '^"([^"]+)"').Groups[1].Value
        } else {
            $nonAppCount++
        }
    }

    $modelTest = Join-Path $repo "build\$Preset\tst_dockmodel.exe"
    if (Test-Path $modelTest) {
        $result = & $modelTest 2>&1
        $totals = $result | Select-String 'Totals:'
        if ($totals) { Write-Host "  DockModel 测试：$($totals.Line.Trim())" }
        if ($result | Select-String 'FAIL!') { Write-Warning '  DockModel 测试有失败项' }
    } else {
        Write-Warning "  未找到 $modelTest，请先运行 build.ps1 -Preset $Preset"
    }

    # App 类默认条目：本机找不到 exe 时该条目不会写进配置，因此不算可启动
    $found = 0
    foreach ($app in $appStems) {
        $paths = @(
            "$env:SystemRoot\System32\$app.exe",
            "$env:SystemRoot\$app.exe",
            "$env:SystemRoot\SysWOW64\$app.exe",
            "$env:LOCALAPPDATA\Microsoft\WindowsApps\$app.exe"
        )
        $hit = $paths | Where-Object { Test-Path $_ } | Select-Object -First 1
        if ($hit) {
            Write-Host "  ✅ $app.exe → $hit" -ForegroundColor Green
            $found++
        } else {
            Write-Warning "  $app.exe 未找到（系统可能未安装）"
        }
    }
    # 非 App 默认条目（启动台 / 电源 / 回收站 / Url / 菜单等）不需要文件路径，恒可启动
    $totalLaunchable = $found + $nonAppCount
    $expectedLaunchable = $seedMatches.Count
    Write-Host "  可启动条目：App=$found + 非 App=$nonAppCount → 合计 $totalLaunchable（种子表 $expectedLaunchable 项）"
    # 种子表解析为空时不能判通过：那样 $totalLaunchable -ge 0 恒真，门禁会假绿
    if ($expectedLaunchable -le 0) {
        Write-Warning '  未能从 DockModel.cpp 解析出种子条目，无法判定'
        $m1Result = '⚠️ 未达标（种子解析为空）'
    } else {
        $m1Result = if ($totalLaunchable -ge $expectedLaunchable) { "✅ 通过（$totalLaunchable 个）" } else { "⚠️ 未达标（$totalLaunchable < $expectedLaunchable）" }
    }
    Write-Host ''
}

# ---------------------------------------------------------------- 帧计时工具函数

# 窗口查找、唤出与光标扫动放在 C# 里：需要 Win32 API 与毫秒级定时
if (-not ('MyDockMetrics.Native' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace MyDockMetrics
{
    public static class Native
    {
        [StructLayout(LayoutKind.Sequential)]
        public struct RECT { public int Left, Top, Right, Bottom; }
        [StructLayout(LayoutKind.Sequential)]
        public struct POINT { public int X, Y; }
        [StructLayout(LayoutKind.Sequential)]
        struct MONITORINFO { public int cbSize; public RECT rcMonitor; public RECT rcWork; public uint dwFlags; }

        delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
        [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr lParam);
        [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd, StringBuilder sb, int max);
        [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
        [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
        [DllImport("user32.dll")] static extern bool GetCursorPos(out POINT p);
        [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
        [DllImport("user32.dll")] static extern bool GetMonitorInfo(IntPtr mon, ref MONITORINFO info);
        [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
        [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr ctx);
        [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
        [DllImport("winmm.dll")] static extern uint timeEndPeriod(uint ms);

        // 物理像素坐标：GetWindowRect 与 SetCursorPos 必须在同一 DPI 感知上下文中使用
        // 返回切换前的上下文，调用方结束时必须还原，避免影响同一 PowerShell 会话后续的坐标计算
        static IntPtr PerMonitorAware() { return SetThreadDpiAwarenessContext(new IntPtr(-4)); }

        public static IntPtr FindDockWindow(int pid)
        {
            IntPtr found = IntPtr.Zero;
            EnumWindows((h, l) =>
            {
                uint wpid;
                GetWindowThreadProcessId(h, out wpid);
                if (wpid != (uint)pid) return true;
                var sb = new StringBuilder(64);
                GetWindowText(h, sb, sb.Capacity);
                if (sb.ToString() == "my_dock") { found = h; return false; }
                return true;
            }, IntPtr.Zero);
            return found;
        }

        public static void Close(IntPtr hwnd) { PostMessage(hwnd, 0x0010 /* WM_CLOSE */, IntPtr.Zero, IntPtr.Zero); }

        /// 先在停靠边的触发条带唤出 dock，再沿主轴来回移动光标 durationMs 毫秒；返回移动次数。
        public static int Sweep(IntPtr hwnd, string edge, int durationMs, int hz)
        {
            IntPtr previousDpi = PerMonitorAware();
            POINT original;
            GetCursorPos(out original);
            timeBeginPeriod(1);
            try
            {
                var info = new MONITORINFO { cbSize = Marshal.SizeOf(typeof(MONITORINFO)) };
                GetMonitorInfo(MonitorFromWindow(hwnd, 2 /* NEAREST */), ref info);
                RECT r; GetWindowRect(hwnd, out r);
                int cx = (r.Left + r.Right) / 2, cy = (r.Top + r.Bottom) / 2;
                RECT w = info.rcWork;
                switch (edge)
                {
                    case "top": SetCursorPos(cx, w.Top); break;
                    case "left": SetCursorPos(w.Left, cy); break;
                    case "right": SetCursorPos(w.Right - 1, cy); break;
                    default: SetCursorPos(cx, w.Bottom - 1); break;
                }
                Thread.Sleep(800);  // 唤出轮询 + 滑入动画
                GetWindowRect(hwnd, out r);
                cx = (r.Left + r.Right) / 2; cy = (r.Top + r.Bottom) / 2;
                bool vertical = edge == "left" || edge == "right";
                int start = vertical ? r.Top : r.Left, end = vertical ? r.Bottom : r.Right;
                int pad = (end - start) / 10;
                start += pad; end -= pad;

                // 三角波：约 1.5 秒走完一个来回
                const double periodMs = 1500.0;
                double tickMs = 1000.0 / hz;
                var clock = Stopwatch.StartNew();
                int moves = 0;
                double next = 0;
                while (clock.Elapsed.TotalMilliseconds < durationMs)
                {
                    double t = clock.Elapsed.TotalMilliseconds;
                    double phase = (t % periodMs) / periodMs;
                    double tri = phase < 0.5 ? phase * 2 : (1 - phase) * 2;
                    int pos = start + (int)Math.Round((end - start) * tri);
                    if (vertical) SetCursorPos(cx, pos); else SetCursorPos(pos, cy);
                    moves++;
                    next += tickMs;
                    while (clock.Elapsed.TotalMilliseconds < next) Thread.Sleep(1);
                }
                return moves;
            }
            finally
            {
                timeEndPeriod(1);
                SetCursorPos(original.X, original.Y);
                if (previousDpi != IntPtr.Zero) SetThreadDpiAwarenessContext(previousDpi);
            }
        }
    }
}
'@
}

function Get-Percentile([double[]]$Sorted, [double]$P) {
    # 最近秩法：第 ceil(p·n) 个
    if ($Sorted.Count -eq 0) { return [double]::NaN }
    $rank = [math]::Ceiling($P * $Sorted.Count)
    return $Sorted[[math]::Max(0, $rank - 1)]
}

function Format-Ms([double]$Us) { return ('{0:N2} ms' -f ($Us / 1000.0)) }

# ---------------------------------------------------------------- 小部件宿主资源度量
# -Widgets 与默认（条目可启动性 / 帧计时）互斥：这里跑完直接结束脚本，不再拉起第二个 dock 去采帧。
# 判定阈值：
#   宿主带 8 个小部件：私有工作集 < 60 MB；静音空闲 30 秒平均 CPU < 1%；
#   播放音频时频谱 CPU < 5%。
if ($Widgets) {
    Write-Host '=== 验收：小部件宿主资源占用 ===' -ForegroundColor Cyan

    $privateWorkingSetLimitMb = 60.0
    $idleCpuLimitPercent = 1.0
    $hostExe = Join-Path $repo "build\$Preset\my_dock_widgets.exe"
    $widgetsJson = Join-Path $env:LOCALAPPDATA 'my_dock\my_dock\widgets.json'

    # widgets.json 的实例数决定这组数字代表「空宿主」还是「带 8 个小部件」：阈值按 8 个
    # 实例定的，实例数不足时结论只算基线，不能当成门禁通过。
    $instanceCount = 0
    if (Test-Path -LiteralPath $widgetsJson) {
        try {
            $widgetsConfig = Get-Content -LiteralPath $widgetsJson -Raw -Encoding utf8 | ConvertFrom-Json
            if ($widgetsConfig.instances) { $instanceCount = @($widgetsConfig.instances).Count }
        } catch {
            Write-Warning "  读取 $widgetsJson 失败：$_"
        }
    }
    Write-Host "  widgets.json 实例数：$instanceCount（阈值按 8 个实例；不足时只作基线）"

    if (-not (Test-Path -LiteralPath $DockExe)) {
        throw "未找到 $DockExe，请先运行 .\scripts\build.ps1 -Preset $Preset"
    }
    if (-not (Test-Path -LiteralPath $hostExe)) {
        throw "未找到 $hostExe：宿主目标没有构建（见根 CMakeLists.txt 的 my_dock_widgets）"
    }
    if (Get-Process -Name my_dock -ErrorAction SilentlyContinue) {
        throw '已有 my_dock 在运行：单实例程序无法再起一个带宿主的进程，请先退出它再跑 -Widgets'
    }
    $staleHosts = @(Get-Process -Name my_dock_widgets -ErrorAction SilentlyContinue)
    if ($staleHosts.Count -gt 0) {
        throw "已有 my_dock_widgets 在运行（pid $($staleHosts.Id -join ', ')）：请先结束残留宿主再测"
    }

    $dockProc = $null
    $hostPid = 0
    $cores = [Environment]::ProcessorCount
    $privateWorkingSet = [System.Collections.Generic.List[double]]::new()
    $cpuPercent = 0.0
    $cpuOneCorePercent = 0.0
    $privateBytesMb = 0.0

    try {
        Write-Host "  启动 $DockExe，采集 $DurationSeconds 秒（期间不要操作小部件）"
        $dockProc = Start-Process -FilePath $DockExe -PassThru

        # 宿主由 dock 用 QProcess 拉起：按 ParentProcessId 认领，避免误认别的同名进程
        $hostInfo = $null
        $deadline = (Get-Date).AddSeconds(30)
        while (-not $hostInfo -and (Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 250
            if ($dockProc.HasExited) { throw "dock 提前退出（返回码 $($dockProc.ExitCode)）" }
            $hostInfo = Get-CimInstance Win32_Process -Filter "Name='my_dock_widgets.exe'" -ErrorAction SilentlyContinue |
                Where-Object { $_.ParentProcessId -eq $dockProc.Id } |
                Select-Object -First 1
        }
        if (-not $hostInfo) {
            throw '30 秒内没有出现 my_dock_widgets.exe：dock 没有拉起宿主，或宿主启动即崩溃'
        }
        $hostPid = [int]$hostInfo.ProcessId
        Write-Host "  宿主 pid：$hostPid"

        # 私有工作集取 Win32_PerfRawData_PerfProc_Process.WorkingSetPrivate：它就是任务管理器
        # 「内存」列的口径，且 WMI 属性名与系统语言无关（Get-Counter 的计数器名在中文
        # Windows 上是本地化的，写死英文名会解析失败）。CPU 用 TotalProcessorTime 差值算平均，
        # 只需要 .NET 的 Process，不引入新依赖。
        $perf = $null
        $perfDeadline = (Get-Date).AddSeconds(10)
        while (-not $perf -and (Get-Date) -lt $perfDeadline) {
            $perf = Get-CimInstance Win32_PerfRawData_PerfProc_Process -Filter "IDProcess=$hostPid" -ErrorAction SilentlyContinue
            if (-not $perf) { Start-Sleep -Milliseconds 300 }
        }
        if (-not $perf) { throw "读不到宿主 $hostPid 的性能计数器（进程可能已退出）" }

        $cpuBefore = (Get-Process -Id $hostPid -ErrorAction Stop).TotalProcessorTime
        $clock = [System.Diagnostics.Stopwatch]::StartNew()
        $sampleIndex = 0
        while ($clock.Elapsed.TotalSeconds -lt $DurationSeconds) {
            $perf = Get-CimInstance Win32_PerfRawData_PerfProc_Process -Filter "IDProcess=$hostPid" -ErrorAction SilentlyContinue
            if (-not $perf) { throw "宿主 $hostPid 在采集期间退出（第 $([int]$clock.Elapsed.TotalSeconds) 秒）" }
            $privateWorkingSet.Add([double]$perf.WorkingSetPrivate)
            $sampleIndex++
            $sleepMs = ($sampleIndex * 500) - $clock.Elapsed.TotalMilliseconds
            if ($sleepMs -gt 0) { Start-Sleep -Milliseconds ([int]$sleepMs) }
        }
        $clock.Stop()
        $after = Get-Process -Id $hostPid -ErrorAction Stop
        $cpuAfter = $after.TotalProcessorTime
        $privateBytesMb = $after.PrivateMemorySize64 / 1MB

        $elapsed = $clock.Elapsed.TotalSeconds
        $cpuSeconds = ($cpuAfter - $cpuBefore).TotalSeconds
        if ($elapsed -gt 0) {
            # 两个口径都给出：整机百分比与任务管理器一致，折合单核便于和单线程预算比较
            $cpuPercent = $cpuSeconds / ($elapsed * $cores) * 100.0
            $cpuOneCorePercent = $cpuSeconds / $elapsed * 100.0
        }
    } finally {
        # 关闭顺序按契约 §1：先 WM_CLOSE dock（它会给宿主发 host.shutdown），宿主没退再强杀；
        # 只结束本脚本自己拉起的进程，不按名字误杀别人的。
        if ($dockProc -and -not $dockProc.HasExited) {
            $hwnd = [MyDockMetrics.Native]::FindDockWindow($dockProc.Id)
            if ($hwnd -ne [IntPtr]::Zero) { [MyDockMetrics.Native]::Close($hwnd) }
        }
        if ($dockProc -and -not $dockProc.WaitForExit(8000)) {
            Write-Warning '  dock 未在 8 秒内退出，强制结束'
            try { $dockProc.Kill() } catch { }
            [void]$dockProc.WaitForExit(3000)
        }
        if ($hostPid -gt 0 -and (Get-Process -Id $hostPid -ErrorAction SilentlyContinue)) {
            Write-Warning "  宿主 $hostPid 没有随 dock 退出，强制结束"
            try { Stop-Process -Id $hostPid -Force -ErrorAction Stop } catch { }
        }
    }

    if ($privateWorkingSet.Count -eq 0) {
        throw '采集失败：没有拿到宿主进程的私有工作集样本'
    }

    $wsAverageMb = ($privateWorkingSet | Measure-Object -Average).Average / 1MB
    $wsPeakMb = ($privateWorkingSet | Measure-Object -Maximum).Maximum / 1MB
    Write-Host ('  私有工作集：平均 {0:N1} MB，峰值 {1:N1} MB（{2} 个样本）' -f
        $wsAverageMb, $wsPeakMb, $privateWorkingSet.Count)
    Write-Host ('  私有字节（commit）：{0:N1} MB' -f $privateBytesMb)
    Write-Host ('  平均 CPU：整机口径 {0:N2}%（{1} 核）；折合单核 {2:N2}%' -f
        $cpuPercent, $cores, $cpuOneCorePercent)

    $wsPass = $wsPeakMb -lt $privateWorkingSetLimitMb
    $cpuPass = $cpuPercent -lt $idleCpuLimitPercent
    $coverageNote = if ($instanceCount -lt 8) {
        "；注意只有 $instanceCount 个小部件实例，8 实例门禁未覆盖"
    } else {
        ''
    }
    $m6Result = if ($wsPass -and $cpuPass) {
        '✅ 通过（私有工作集峰值 {0:N1} MB < 60 MB，平均 CPU {1:N2}% < 1%{2}）' -f $wsPeakMb, $cpuPercent, $coverageNote
    } else {
        '❌ 未通过（私有工作集峰值 {0:N1} MB / 阈值 60 MB，平均 CPU {1:N2}% / 阈值 1%）' -f $wsPeakMb, $cpuPercent
    }

    Write-Host ''
    Write-Host '=== 验收摘要 ===' -ForegroundColor Cyan
    Write-Host "  小部件宿主资源：$m6Result"
    Write-Host '  说明：判定阈值见脚本头部注释；'
    Write-Host '        播放音频时的频谱 CPU（< 5%）本脚本不采集，需在放音频时另测'
    if (-not ($wsPass -and $cpuPass)) { exit 1 }
    exit 0
}

# ---------------------------------------------------------------- 帧计时
Write-Host '=== 验收：悬停放大帧计时 ===' -ForegroundColor Cyan
$m2Result = '⚠️ 未采集'

if (-not (Test-Path $DockExe)) {
    Write-Warning "  未找到 $DockExe，请先运行 .\scripts\build.ps1 -Preset $Preset"
} elseif (Get-Process -Name my_dock -ErrorAction SilentlyContinue) {
    Write-Warning '  已有 my_dock 在运行：单实例程序无法再起一个带计时日志的进程，请先退出它'
} else {
    # 只保留最近 5 份历史帧日志，避免 %TEMP% 无限累积
    Get-ChildItem -Path $env:TEMP -Filter 'mydock_paint_*.log' -File -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -Skip 5 |
        Remove-Item -Force -ErrorAction SilentlyContinue
    $logFile = Join-Path $env:TEMP ("mydock_paint_{0}.log" -f [DateTimeOffset]::UtcNow.ToUnixTimeSeconds())
    # 记住调用方会话里原有的值，结束后还原（未设置的才删除）
    $savedRules = $env:QT_LOGGING_RULES
    $savedStderr = $env:QT_FORCE_STDERR_LOGGING
    $env:QT_LOGGING_RULES = 'mydock.paint.debug=true'
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $proc = $null
    try {
        $proc = Start-Process -FilePath $DockExe -PassThru -RedirectStandardError $logFile
        $hwnd = [IntPtr]::Zero
        $deadline = (Get-Date).AddSeconds(10)
        while ($hwnd -eq [IntPtr]::Zero -and (Get-Date) -lt $deadline -and -not $proc.HasExited) {
            Start-Sleep -Milliseconds 200
            $hwnd = [MyDockMetrics.Native]::FindDockWindow($proc.Id)
        }
        if ($hwnd -eq [IntPtr]::Zero) { throw 'dock 窗口 10 秒内没有出现' }

        if ($AutoSweep) {
            # 停靠边从配置文件读：子进程运行期间 stderr 重定向是异步写入的，日志里的
            # geometry 行此刻未必已落盘，不能作为依据
            $edge = $null
            $configFile = Join-Path $env:LOCALAPPDATA 'my_dock\my_dock\dock.json'
            try {
                $config = Get-Content $configFile -Raw -Encoding utf8 | ConvertFrom-Json
                $configured = $config.settings.edge
                if ($configured -in @('top', 'bottom', 'left', 'right')) { $edge = $configured }
                elseif (-not $configured) { $edge = 'bottom' }  # 未配置时程序默认底边
            } catch {
                Write-Warning "  读取 $configFile 失败：$_"
            }
            if (-not $edge) {
                # 读不到停靠边时光标可能沿错误的边移动，dock 不会唤出，结果只会显示「数据不足」
                Write-Warning '  无法确定停靠边，按 bottom 扫动；若停靠边不是底边，本次结果无效'
                $edge = 'bottom'
            }
            Write-Host "  自动扫动：停靠边 $edge，$SweepHz Hz，$FrameCaptureSec 秒（期间请勿操作鼠标）"
            $moves = [MyDockMetrics.Native]::Sweep($hwnd, $edge, $FrameCaptureSec * 1000, $SweepHz)
            Write-Host "  光标移动 $moves 次"
        } else {
            Write-Host "  请在接下来 $FrameCaptureSec 秒内把鼠标移到 dock 上，沿图标来回匀速划动" -ForegroundColor Yellow
            Start-Sleep -Seconds $FrameCaptureSec
        }

        [MyDockMetrics.Native]::Close($hwnd)
        if (-not $proc.WaitForExit(5000)) {
            Write-Warning '  dock 未在 5 秒内退出，强制结束'
            try { $proc.Kill() } catch { }  # 两次检查之间进程可能已自行退出
        }
    } catch {
        Write-Warning "  采集失败：$_"
        if ($proc -and -not $proc.HasExited) {
            try { $proc.Kill() } catch { }
        }
    } finally {
        # 等进程完全结束再解析，确保析构时补写的尾部采样已落盘；限时等待，超时强制结束，
        # 避免 Ctrl+C 或 dock 无响应时脚本卡死、环境变量也得不到还原
        if ($proc -and -not $proc.WaitForExit(10000)) {
            Write-Warning '  dock 10 秒内仍未退出，强制结束'
            try { $proc.Kill() } catch { }
            [void]$proc.WaitForExit(5000)
        }
        if ($null -eq $savedRules) { Remove-Item Env:QT_LOGGING_RULES -ErrorAction SilentlyContinue }
        else { $env:QT_LOGGING_RULES = $savedRules }
        if ($null -eq $savedStderr) { Remove-Item Env:QT_FORCE_STDERR_LOGGING -ErrorAction SilentlyContinue }
        else { $env:QT_FORCE_STDERR_LOGGING = $savedStderr }
    }

    $costs = [System.Collections.Generic.List[double]]::new()
    $intervals = [System.Collections.Generic.List[double]]::new()
    $gapUs = $GapMs * 1000.0
    $dropped = 0
    $stalls = 0
    if (Test-Path $logFile) {
        $logLines = Get-Content $logFile -Encoding utf8
        foreach ($m in ($logLines | Select-String 'frame cost_us=(\d+) interval_us=(-?\d+)')) {
            $costs.Add([double]$m.Matches[0].Groups[1].Value)
            $iv = [double]$m.Matches[0].Groups[2].Value
            if ($iv -gt 0 -and $iv -le $gapUs) {
                $intervals.Add($iv)
            } elseif ($iv -gt $gapUs) {
                # 超过 GapMs 的间隔是真实的 GUI 线程停顿（图标加载、窗口合成），不能丢弃不计
                $stalls++
            }
        }
        # 程序端采样缓冲（每秒 2048 帧）写满时丢弃的帧数
        foreach ($m in ($logLines | Select-String 'frame dropped_samples=(\d+)')) {
            $dropped += [int]$m.Matches[0].Groups[1].Value
        }
    }
    Write-Host "  日志：$logFile"
    Write-Host "  绘制帧数：$($costs.Count)，有效间隔（≤ $GapMs ms）：$($intervals.Count)，停顿（> $GapMs ms）：$stalls"
    if ($dropped -gt 0) {
        Write-Warning "  采样缓冲写满丢弃了 $dropped 帧：统计基于不完整数据，结论仅供参考"
    }
    if ($stalls -gt 0) {
        Write-Warning "  检测到 $stalls 次 GUI 线程停顿（帧间隔 > $GapMs ms），通常由首次图标加载、窗口合成或系统干预引起"
    }

    if ($costs.Count -gt 0) {
        $c = [double[]]($costs | Sort-Object)
        $cAvg = ($c | Measure-Object -Average).Average
        Write-Host ('  绘制耗时：平均 {0}，P50 {1}，P95 {2}，P99 {3}，最大 {4}' -f
            (Format-Ms $cAvg), (Format-Ms (Get-Percentile $c 0.50)), (Format-Ms (Get-Percentile $c 0.95)),
            (Format-Ms (Get-Percentile $c 0.99)), (Format-Ms $c[-1]))
    }

    if ($intervals.Count -ge 30) {
        $i = [double[]]($intervals | Sort-Object)
        $iAvg = ($i | Measure-Object -Average).Average
        $over16 = @($i | Where-Object { $_ -gt 16667 }).Count / $i.Count
        $over33 = @($i | Where-Object { $_ -gt 33333 }).Count / $i.Count
        $costP99 = Get-Percentile ([double[]]($costs | Sort-Object)) 0.99
        Write-Host ('  帧间隔：平均 {0}（≈ {1:N1} fps），P50 {2}，P95 {3}，最大 {4}' -f
            (Format-Ms $iAvg), (1e6 / $iAvg), (Format-Ms (Get-Percentile $i 0.50)),
            (Format-Ms (Get-Percentile $i 0.95)), (Format-Ms $i[-1]))
        Write-Host ('  间隔 > 16.7ms：{0:P1}；> 33.3ms：{1:P1}' -f $over16, $over33)

        $pass = ($costP99 -lt 8000) -and ($over33 -lt 0.01)
        # 判定以指标为准：有停顿也要先看是否达标，否则「停顿」会掩盖超过 1% 的失败
        if (-not $pass) {
            $m2Result = '❌ 未通过（cost P99 {0}，>33.3ms {1:P1}；阈值 8ms / 1%{2}）' -f (Format-Ms $costP99), $over33, $(if ($stalls -gt 0) { "，另有 $stalls 次停顿" } else { '' })
        } elseif ($stalls -gt 0) {
            $m2Result = '⚠️ 通过但检测到 {2} 次停顿（cost P99 {0}，>33.3ms {1:P1}）' -f (Format-Ms $costP99), $over33, $stalls
        } elseif ($pass -and $dropped -gt 0) {
            $m2Result = '⚠️ 指标达标但丢弃了 {2} 帧采样（cost P99 {0}，>33.3ms {1:P1}）' -f (Format-Ms $costP99), $over33, $dropped
        } else {
            $m2Result = '✅ 通过（cost P99 {0}，>33.3ms {1:P1}）' -f (Format-Ms $costP99), $over33
        }
    } else {
        Write-Warning '  有效间隔不足 30 个：采集期间鼠标没有在 dock 上持续划动，或计时日志未输出'
        $m2Result = '⚠️ 数据不足'
    }
}

Write-Host ''
Write-Host '=== 验收摘要 ===' -ForegroundColor Cyan
Write-Host "  默认条目全部可启动：$m1Result"
Write-Host "  悬停放大帧计时：$m2Result"
Write-Host '  说明：cost 只含 paintEvent 的 CPU 绘制，不含分层窗口合成；肉眼流畅度可另用 60fps 录屏复核'
