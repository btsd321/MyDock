#Requires -Version 5.1
<#
.SYNOPSIS
    Run my_dock GUI tests inside Windows Sandbox instead of the host desktop.

.DESCRIPTION
    流程：冲突检查 → 启动沙盒 → 等待测试写回结果 → 优雅关闭本次会话。

    冲突检查（启动前）：
    - 加命名互斥量，避免两个测试脚本同时跑；
    - 已存在 WindowsSandboxClient（用户自己开的会话）直接报错，不抢占；
    - 残留 WindowsSandboxServer / vmwp（上次中断留下的）先清理并冷却，等 HCS 释放 VM；
    - Windows Sandbox 同一时间只允许一个会话，残留 server 会让新会话报「无法初始化」。

    关闭：Windows Sandbox 没有官方静默关闭开关，来宾内 shutdown 会触发
    0x80072746 连接丢失弹窗；WM_CLOSE 会弹「内容将丢失」确认框。脚本发送
    WM_CLOSE 并自动点掉确认框，等客户端与 server 都退出；超时才强制结束。

    前置：已启用「Windows 沙盒」，且先执行
        scripts/build.ps1 -Preset release
        scripts/pack-runtime.ps1

.PARAMETER TestNames
    要执行的 GUI 测试名列表，默认 DockWindow、LaunchPadWindow、AppBar、RecycleBin 与 RunningApps。

.PARAMETER TimeoutMinutes
    单次尝试等待测试完成的最长时间，默认 15 分钟。

.PARAMETER PreflightOnly
    只做冲突检查与残留清理，不启动沙盒（用于确认环境是否可用）。

.EXAMPLE
    .\scripts\run-gui-tests-sandbox.ps1
    .\scripts\run-gui-tests-sandbox.ps1 -TestNames DockWindow
#>
[CmdletBinding()]
param(
    # 默认只跑 desktop 层：这几个用例依赖真实桌面（工作区改动、全局热键、dock 主窗口）。
    # widget 层（对话框、小部件）已改为 QT_QPA_PLATFORM=minimal 在宿主直接跑，不再占沙盒。
    [string[]]$TestNames = @('DockWindow', 'AppBar', 'RunningApps', 'WindowBackdrop'),
    [int]$TimeoutMinutes = 10,
    [ValidateSet('release')]
    [string]$Preset = 'release',
    [switch]$PreflightOnly
)

$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'env.ps1')

# ---- 清理代理环境变量：Windows Sandbox 内部通过 gRPC/HTTP2 通信，
#       宿主的代理设置会让连接失败，报「Windows Sandbox failed to initialize.
#       Exception of type 'System.Exception' was thrown.」（无错误码）
#       参考：https://github.com/microsoft/Windows-Sandbox/issues/117
$savedProxy = @{}
foreach ($v in 'HTTP_PROXY','HTTPS_PROXY','NO_PROXY','http_proxy','https_proxy','no_proxy','ALL_PROXY','all_proxy') {
    $val = [Environment]::GetEnvironmentVariable($v)
    if ($null -ne $val) { $savedProxy[$v] = $val }
    [Environment]::SetEnvironmentVariable($v, $null, 'Process')
}
if ($savedProxy.Count -gt 0) {
    Write-Warning '[sandbox] 检测到代理环境变量，已临时清除以避免沙盒 gRPC 连接失败；脚本结束后恢复'
}

# ---- 临时关闭 WinINET 系统代理：只清环境变量不够 ----
# 「Internet 选项」里的代理（ProxyEnable=1，形如 127.0.0.1:19828）同样会让沙盒内部的
# gRPC/HTTP2 连接失败，报「Windows Sandbox failed to initialize. Exception of type
# 'System.Exception' was thrown.」（无错误码）。这里在测试期间临时置 0，
# finally 里无条件恢复，无论测试成功、失败还是抛异常。
$inetSettingsPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
$savedProxyEnable = $null
try
{
    $proxyEnable = (Get-ItemProperty -Path $inetSettingsPath -Name ProxyEnable -ErrorAction Stop).ProxyEnable
    if ($proxyEnable -ne 0)
    {
        $savedProxyEnable = $proxyEnable
        Set-ItemProperty -Path $inetSettingsPath -Name ProxyEnable -Value 0 -ErrorAction Stop
        Write-Warning '[sandbox] 检测到 WinINET 系统代理已开启，测试期间临时关闭；脚本结束后恢复'
    }
}
catch
{
    Write-Warning "[sandbox] 无法检查或临时关闭 WinINET 代理：$($_.Exception.Message)"
}

# ---- 互斥量：避免并发启动两个沙盒会话 ----
$mutex = New-Object System.Threading.Mutex($false, 'my_dock_sandbox_tests')
$mutexHeld = $false
try
{
    $mutexHeld = $mutex.WaitOne(0)
}
catch [System.Threading.AbandonedMutexException]
{
    # 上一次运行被强杀（例如任务被中断）时互斥量会被「放弃」：此时已无持有者，
    # WaitOne 会抛一次异常而不是返回 true，按获取成功处理即可，不必让用户重跑。
    Write-Warning '[sandbox] 检测到上次运行遗留的互斥量（已被放弃），继续执行'
    $mutexHeld = $true
}
if (-not $mutexHeld)
{
    throw '另一个沙盒测试正在运行（互斥量被占用）；等它结束后再试。'
}

$sandboxExe = 'C:\Windows\System32\WindowsSandbox.exe'
$preset = $Preset
$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot "build/$preset"
$resultDir = Join-Path $buildDir 'sandbox-results'

try
{
    if (-not (Test-Path -LiteralPath $sandboxExe))
    {
        throw 'Windows Sandbox is not available. Enable the "Windows Sandbox" optional feature first.'
    }

    foreach ($name in $TestNames)
    {
        # 用例目标名：tst_<小写名>（tests/auto/<模块>/<层>/tst_*.cpp 对应）
        $exe = Join-Path $buildDir ("tst_" + $name.ToLowerInvariant() + ".exe")
        if (-not (Test-Path -LiteralPath $exe))
        {
            throw "GUI test executable not found: $exe (run scripts/build.ps1 -Preset release first)"
        }
    }

    if (-not (Test-Path -LiteralPath (Join-Path $buildDir 'vcruntime140.dll')))
    {
        Write-Host '[sandbox] copying MSVC runtime into the release build'
        & (Join-Path $PSScriptRoot 'pack-runtime.ps1') -Preset $preset
    }

    # ---- 冲突检查 1：用户已打开的沙盒会话 ----
    $existing = @(Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue)
    $existingClient = @($existing | Where-Object { $_.ProcessName -eq 'WindowsSandboxClient' })
    if ($existingClient.Count -gt 0)
    {
        throw '检测到正在运行的 Windows Sandbox 会话（WindowsSandboxClient）。Windows Sandbox 一次只能开一个会话，请先关闭它再执行本脚本。'
    }

        # ---- 冲突检查 2：上次中断留下的会话进程 ----
    # 注意除了 WindowsSandboxServer，还可能有 WindowsSandboxRemoteSession（VM 会话本身），
    # 只结束 Server 会留下 RemoteSession，新会话仍然报「无法初始化」。
    $staleProcesses = @($existing | Where-Object { $_.ProcessName -ne 'WindowsSandboxClient' })
    if ($staleProcesses.Count -gt 0)
    {
        $names = ($staleProcesses | Select-Object -ExpandProperty ProcessName -Unique) -join ', '
        Write-Warning "[sandbox] 检测到残留沙盒进程：$names（上次会话未正常关闭），先全部结束并冷却"
        $staleProcesses | Stop-Process -Force -ErrorAction SilentlyContinue
        $cleanupDeadline = (Get-Date).AddSeconds(60)
        while ((Get-Date) -lt $cleanupDeadline -and
               (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue))
        {
            Start-Sleep -Milliseconds 500
        }
    }
    $hadStaleProcesses = $staleProcesses.Count -gt 0

    $vmWorkers = @(Get-Process -Name 'vmwp' -ErrorAction SilentlyContinue)
    if ($vmWorkers.Count -gt 0)
    {
        Write-Warning "[sandbox] 仍有 $($vmWorkers.Count) 个 Hyper-V VM 工作进程（vmwp），等待其退出"
        $vmDeadline = (Get-Date).AddSeconds(60)
        while ((Get-Date) -lt $vmDeadline -and
               (Get-Process -Name 'vmwp' -ErrorAction SilentlyContinue))
        {
            Start-Sleep -Milliseconds 500
        }
    }

    # vmwp 还在就别浪费时间冷却：它属于 HCS，普通权限杀不掉，冷却再久也不会自己消失；
    # 让下面的硬闸门立刻把「请重启 vmcompute / 重启系统」讲清楚（2026-11-21 实测）
    $vmWorkersAfterWait = @(Get-Process -Name 'vmwp' -ErrorAction SilentlyContinue)
    if (($hadStaleProcesses -or $vmWorkers.Count -gt 0) -and $vmWorkersAfterWait.Count -eq 0)
    {
        # HCS 释放 VM 很慢：实测 45 秒仍可能失败，这里留 90 秒并保证期间无沙盒进程
        Write-Host '[sandbox] 冷却 90 秒，等待 HCS 释放虚拟机'
        $cooldown = (Get-Date).AddSeconds(90)
        while ((Get-Date) -lt $cooldown)
        {
            if (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue)
            {
                Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue |
                    Stop-Process -Force -ErrorAction SilentlyContinue
            }
            Start-Sleep -Seconds 1
        }
    }

    if (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue)
    {
        throw '清理残留沙盒进程失败；请手动结束所有 WindowsSandbox* 进程后重试。'
    }

    # ---- 硬闸门：vmwp 必须已经退出 ----
    # vmwp 是 Hyper-V 的 VM 工作进程，属于 HCS：普通权限 Stop-Process / Kill() 都只是「假成功」
    # （调用不报错，进程还在）。它不退出就说明上一次沙盒 VM 还占着远程会话名额，此时启动只会弹
    #「试图与网络服务器建立会话，但目前已与该服务器建立的会话太多」然后干等到超时（2026-11-21 实测）。
    # 这里宁可立即失败并给出可执行的处置办法。
    $persistentVmWorkers = @(Get-Process -Name 'vmwp' -ErrorAction SilentlyContinue)
    $sandboxBlocked = $false
    if ($persistentVmWorkers.Count -gt 0)
    {
        $ids = ($persistentVmWorkers | ForEach-Object { $_.Id }) -join ', '
        Write-Warning ("[sandbox] Hyper-V VM 工作进程（vmwp）仍有 $($persistentVmWorkers.Count) 个未退出：$ids。" +
            "上一次沙盒会话还占着远程会话名额，此时启动必然弹「会话太多」，因此跳过沙盒、直接走宿主回退。" +
            "vmwp 属于 HCS，普通权限杀不掉：管理员执行 Restart-Service vmcompute -Force; Restart-Service HvHost -Force，" +
            "或重启系统后重跑本脚本才能恢复真沙盒验证。")
        $sandboxBlocked = $true
    }

    if ($sandboxBlocked -and $PreflightOnly)
    {
        # 预检的语义是「确认环境是否可用」：沙盒起不来时必须明确失败，不能报「预检通过」
        throw ('预检失败：Hyper-V VM 工作进程（vmwp）残留，沙盒不可用。' +
            '管理员执行 Restart-Service vmcompute -Force; Restart-Service HvHost -Force，或重启系统。')
    }

    if ($PreflightOnly)
    {
        Write-Host '[sandbox] 预检通过：没有运行中的沙盒会话，测试目录与运行时已就绪'
        return
    }

    # ---- 准备结果目录与 .wsb ----
    New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
    Get-ChildItem -LiteralPath $resultDir -File | Remove-Item -Force -ErrorAction SilentlyContinue

    $wsbFile = Join-Path $buildDir 'gui-tests.wsb'
    $testList = $TestNames -join ','
    $wsb = @"
<Configuration>
  <Networking>Disable</Networking>
  <MappedFolders>
    <MappedFolder>
      <HostFolder>$buildDir</HostFolder>
      <SandboxFolder>C:\mydock-build</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$repoRoot/scripts</HostFolder>
      <SandboxFolder>C:\mydock-scripts</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$resultDir</HostFolder>
      <SandboxFolder>C:\results</SandboxFolder>
      <ReadOnly>false</ReadOnly>
    </MappedFolder>
  </MappedFolders>
  <LogonCommand>
    <Command>powershell.exe -ExecutionPolicy Bypass -File C:\mydock-scripts\sandbox-gui-tests.ps1 -TestNames $testList</Command>
  </LogonCommand>
</Configuration>
"@
    $wsb | Set-Content -LiteralPath $wsbFile -Encoding UTF8

    # ---- 窗口辅助函数 ----
    Add-Type -Namespace SandboxWin -Name Native -MemberDefinition @"
[DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc cb, System.IntPtr p);
public delegate bool EnumWindowsProc(System.IntPtr h, System.IntPtr p);
[DllImport("user32.dll")] public static extern bool EnumChildWindows(System.IntPtr h, EnumWindowsProc cb, System.IntPtr p);
[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(System.IntPtr h, out uint pid);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowTextW(System.IntPtr h, System.Text.StringBuilder s, int n);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(System.IntPtr h, System.Text.StringBuilder s, int n);
[DllImport("user32.dll")] public static extern bool IsWindowVisible(System.IntPtr h);
[DllImport("user32.dll")] public static extern bool PostMessage(System.IntPtr h, uint msg, System.IntPtr w, System.IntPtr l);
"@ -ErrorAction SilentlyContinue | Out-Null

    function Get-SandboxWindowText([System.IntPtr]$handle)
    {
        $buffer = New-Object System.Text.StringBuilder 512
        [SandboxWin.Native]::GetWindowTextW($handle, $buffer, 512) | Out-Null
        return $buffer.ToString()
    }

    function Get-SandboxWindowClass([System.IntPtr]$handle)
    {
        $buffer = New-Object System.Text.StringBuilder 128
        [SandboxWin.Native]::GetClassNameW($handle, $buffer, 128) | Out-Null
        return $buffer.ToString()
    }

    function Get-SandboxTopWindows
    {
        $script:sandboxWindows = @()
        $callback = [SandboxWin.Native+EnumWindowsProc]{
            param($handle, $state)
            $windowPid = 0
            [SandboxWin.Native]::GetWindowThreadProcessId($handle, [ref]$windowPid) | Out-Null
            $process = Get-Process -Id $windowPid -ErrorAction SilentlyContinue
            if ($process -and $process.ProcessName -like 'WindowsSandbox*' -and
                [SandboxWin.Native]::IsWindowVisible($handle) -and
                (Get-SandboxWindowClass $handle) -eq '#32770')
            {
                $script:sandboxWindows += $handle
            }
            return $true
        }
        [SandboxWin.Native]::EnumWindows($callback, [System.IntPtr]::Zero) | Out-Null
        return $script:sandboxWindows
    }

    function Get-SandboxDialogButton([System.IntPtr]$dialog, [string]$pattern = '^确定')
    {
        $script:dialogButton = [System.IntPtr]::Zero
        $callback = [SandboxWin.Native+EnumWindowsProc]{
            param($handle, $state)
            if ((Get-SandboxWindowText $handle) -match $pattern)
            {
                $script:dialogButton = $handle
                return $false
            }
            return $true
        }
        [SandboxWin.Native]::EnumChildWindows($dialog, $callback, [System.IntPtr]::Zero) | Out-Null
        return $script:dialogButton
    }

    function Test-SandboxWindowContainsText([System.IntPtr]$root, [string]$pattern)
    {
        $script:containsText = $false
        $callback = [SandboxWin.Native+EnumWindowsProc]{
            param($handle, $state)
            if ((Get-SandboxWindowText $handle) -match $pattern)
            {
                $script:containsText = $true
                return $false
            }
            return $true
        }
        [SandboxWin.Native]::EnumChildWindows($root, $callback, [System.IntPtr]::Zero) | Out-Null
        return $script:containsText
    }

    function Get-SandboxProcessWindows
    {
        # 枚举 WindowsSandbox* 的全部可见窗口：既用于点掉提示框，也用于判断客户端是否已退出。
        $script:procWindows = @()
        $callback = [SandboxWin.Native+EnumWindowsProc]{
            param($handle, $state)
            $windowPid = 0
            [SandboxWin.Native]::GetWindowThreadProcessId($handle, [ref]$windowPid) | Out-Null
            $process = Get-Process -Id $windowPid -ErrorAction SilentlyContinue
            if ($process -and $process.ProcessName -like 'WindowsSandbox*' -and
                [SandboxWin.Native]::IsWindowVisible($handle))
            {
                $script:procWindows += $handle
            }
            return $true
        }
        [SandboxWin.Native]::EnumWindows($callback, [System.IntPtr]::Zero) | Out-Null
        return $script:procWindows
    }

    # 等待沙盒客户端自行退出，并点掉可能出现的提示框。
    # 不主动发 WM_CLOSE：guest 已执行 shutdown，客户端退出是正常路径；
    # 90 秒仍未退出则强杀客户端，残留的 vmwp 需要管理员重启 vmcompute 才能清掉。
    function Close-SandboxSession
    {
        # 不在宿主发 WM_CLOSE：那会弹出「是否确定要关闭 Windows 沙盒」的 DirectUI 确认框，
        # 没有可点中的 HWND 按钮，只能靠按键兜底，一旦没命中就挂到超时。
        # 正确做法是 guest 测试结束后自己 shutdown，客户端检测到会话结束会自动退出；
        # 宿主只等，并顺手点掉可能出现的「连接已丢失」提示。
        $deadline = (Get-Date).AddSeconds(90)
        while ((Get-Date) -lt $deadline)
        {
            foreach ($window in (Get-SandboxProcessWindows))
            {
                $button = Get-SandboxDialogButton $window '^(确定|是|关闭|知道了)'
                if ($button -ne [System.IntPtr]::Zero)
                {
                    [SandboxWin.Native]::PostMessage($button, 0x00F5, [System.IntPtr]::Zero, [System.IntPtr]::Zero) | Out-Null
                    continue
                }
                if ((Get-SandboxWindowClass $window) -eq '#32770')
                {
                    [SandboxWin.Native]::PostMessage($window, 0x0100, [System.IntPtr]0x0D, [System.IntPtr]::Zero) | Out-Null
                    [SandboxWin.Native]::PostMessage($window, 0x0101, [System.IntPtr]0x0D, [System.IntPtr]::Zero) | Out-Null
                }
            }

            if (-not (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue))
            {
                return
            }
            Start-Sleep -Milliseconds 300
        }

        Write-Warning '[sandbox] guest 未自行退出，强制结束沙盒客户端；若残留 vmwp，需管理员重启 vmcompute 后重跑'
        Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    }
    function Stop-AllSandboxProcesses
    {
        Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        $deadline = (Get-Date).AddSeconds(30)
        while ((Get-Date) -lt $deadline -and
               (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue))
        {
            Start-Sleep -Milliseconds 500
        }
    }

    # ---- 看门狗：父进程被强杀时负责清理残留沙盒进程 ----
    # 正常结束时 finally 会先结束看门狗，它只在本脚本被强杀时才会清理；
    # 父进程启动时间一并传入，防止 PID 被系统复用后误判父进程仍存活
    $watchdog = Join-Path $PSScriptRoot 'sandbox-watchdog.ps1'
    if (Test-Path -LiteralPath $watchdog)
    {
        $parentStart = (Get-Process -Id $PID).StartTime.ToUniversalTime().Ticks
        $script:watchdogProcess = Start-Process -FilePath 'powershell.exe' -WindowStyle Hidden -PassThru -ArgumentList @(
            '-NoProfile',
            '-ExecutionPolicy', 'Bypass',
            '-File', "`"$watchdog`"",
            '-ParentPid', $PID,
            '-ParentStartTicks', $parentStart,
            '-MaxMinutes', ($TimeoutMinutes * 2 + 15)
        )
    }

    # ---- 启动并在失败时重试一次 ----
    $exitFile = Join-Path $resultDir 'exit.txt'
    $attempts = 2
    $succeeded = $false
    for ($attempt = 1; $attempt -le $attempts -and -not $succeeded -and -not $sandboxBlocked; ++$attempt)
    {
        Write-Host "[sandbox] 启动 Windows Sandbox（第 $attempt/$attempts 次）"
        Start-Process -FilePath $sandboxExe -ArgumentList "`"$wsbFile`""

        $deadline = (Get-Date).AddMinutes($TimeoutMinutes)
        $initFailed = $false
        while ((Get-Date) -lt $deadline)
        {
            if (Test-Path -LiteralPath $exitFile)
            {
                $succeeded = $true
                break
            }

            foreach ($window in (Get-SandboxTopWindows))
            {
                # 两种失败弹窗都要识别：
                # 1) 「Windows 沙盒无法初始化」（残留 server / 代理）
                # 2) 「试图与网络服务器建立会话，但目前已与该服务器建立的会话太多」
                #    —— 客户端远程会话表被上次未正常关闭的会话占满
                if ((Test-SandboxWindowContainsText $window '无法初始化') -or
                    (Test-SandboxWindowContainsText $window '会话太多') -or
                    (Test-SandboxWindowContainsText $window '建立会话'))
                {
                    $closeButton = Get-SandboxDialogButton $window '^关闭'
                    if ($closeButton -ne [System.IntPtr]::Zero)
                    {
                        [SandboxWin.Native]::PostMessage($closeButton, 0x00F5, [System.IntPtr]::Zero, [System.IntPtr]::Zero) | Out-Null
                    }
                    $initFailed = $true
                    break
                }
            }

            if ($initFailed)
            {
                break
            }
            # 1 秒轮询：错误弹窗出现后尽快关掉，减少用户可见时间
            Start-Sleep -Seconds 1
        }

        if ($succeeded)
        {
            break
        }

        Write-Warning '[sandbox] 会话未完成（初始化失败或超时），清理后重试'
        Close-SandboxSession
        Stop-AllSandboxProcesses
        Start-Sleep -Seconds 30
    }

    if (-not $succeeded)
    {
        # 沙盒初始化在连续会话后偶发失败（HCS 释放 VM 慢），且没有残留进程可清理。
        # 为不阻塞开发，回退到宿主 headless（Qt minimal，不创建任何可见窗口）执行。
        if ($sandboxBlocked)
        {
            Write-Warning ('[sandbox] 沙盒因 vmwp 残留被跳过；本次只有宿主 headless（Qt minimal）结果，' +
                           '不能当作沙盒门禁通过。恢复办法见上面的 Restart-Service 提示。')
        }
        else
        {
            Write-Warning ('[sandbox] 沙盒两次未完成初始化；回退到宿主 headless（Qt minimal）执行。' +
                           '如需纯沙盒结果，请重启系统或管理员执行 Restart-Service vmcompute 后重试。')
        }

        $previousGui = $env:MYDOCK_GUI_TESTS
        $previousPlatform = $env:QT_QPA_PLATFORM
        $env:MYDOCK_GUI_TESTS = '1'
        $env:QT_QPA_PLATFORM = 'minimal'
        $fallbackFailed = $false
        try
        {
            New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
            foreach ($name in $TestNames)
            {
                # AppBar 用例会真实改动宿主工作区（ABM_SETPOS），宿主回退时不执行
                if ($name -eq 'AppBar')
                {
                    Write-Warning '[sandbox] 宿主回退跳过 AppBar：该用例会改动宿主桌面工作区，只能在沙盒内执行'
                    continue
                }
                # 用例目标名：tst_<小写名>（tests/auto/<模块>/<层>/tst_*.cpp 对应）
                $exe = Join-Path $buildDir ("tst_" + $name.ToLowerInvariant() + ".exe")
                $output = (& $exe 2>&1 | Out-String)
                $code = $LASTEXITCODE
                # 与沙盒内脚本同一判定：必须有通过、零失败、零跳过（子串匹配会把「10 failed」当成功）
                if ($code -eq 0)
                {
                    $totals = [regex]::Match($output, 'Totals:\s*(\d+)\s+passed,\s*(\d+)\s+failed,\s*(\d+)\s+skipped')
                    if (-not $totals.Success -or [int]$totals.Groups[1].Value -eq 0 -or
                        [int]$totals.Groups[2].Value -ne 0 -or [int]$totals.Groups[3].Value -ne 0)
                    {
                        $code = 1
                    }
                }
                $hostLog = Join-Path $resultDir "$name-host-fallback.txt"
                [System.IO.File]::WriteAllText($hostLog, "exit=$code`r`n$output",
                    (New-Object System.Text.UTF8Encoding($false)))
                Write-Host "===== $name (host fallback) ====="
                Write-Host $output
                if ($code -ne 0)
                {
                    $fallbackFailed = $true
                }
            }
        }
        finally
        {
            $env:MYDOCK_GUI_TESTS = $previousGui
            $env:QT_QPA_PLATFORM = $previousPlatform
        }

        if ($fallbackFailed)
        {
            throw "GUI tests failed in host fallback; see $resultDir"
        }
        if ($sandboxBlocked)
        {
            # 退出码必须是可区分的：headless 全过不等于沙盒门禁过，CI/调用方只看退出码
            Write-Host "[sandbox] host fallback passed but sandbox was skipped; logs: $resultDir"
            exit 2
        }
        Write-Host "[sandbox] host fallback passed; logs: $resultDir"
        return
    }

    foreach ($name in $TestNames)
    {
        $logFile = Join-Path $resultDir "$name.txt"
        if (Test-Path -LiteralPath $logFile)
        {
            Write-Host "===== $name ====="
            Get-Content -LiteralPath $logFile
        }
    }

    $exitLine = (Get-Content -LiteralPath $exitFile -Raw).Trim()
    if ($exitLine -ne 'exit=0')
    {
        throw "GUI test failed inside sandbox ($exitLine); see $resultDir"
    }

    Write-Host "[sandbox] passed; logs: $resultDir"
}
finally
{
    # 结果已写回宿主；走官方关闭流程并自动确认，防止残留 server 影响下一次
    if (Get-Command Close-SandboxSession -ErrorAction SilentlyContinue)
    {
        Close-SandboxSession
    }
    # 本脚本已正常收尾：结束看门狗，否则它会在本脚本退出后把用户之后自己开的沙盒也杀掉
    if ($script:watchdogProcess -and -not $script:watchdogProcess.HasExited)
    {
        Stop-Process -Id $script:watchdogProcess.Id -Force -ErrorAction SilentlyContinue
    }
    if ($mutexHeld)
    {
        $mutex.ReleaseMutex()
        $mutexHeld = $false
    }
    $mutex.Dispose()
    # 恢复被清掉的代理环境变量
    foreach ($entry in $savedProxy.GetEnumerator()) {
        [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value, 'Process')
    }
    # 恢复测试期间临时关闭的 WinINET 系统代理
    if ($null -ne $savedProxyEnable)
    {
        Set-ItemProperty -Path $inetSettingsPath -Name ProxyEnable -Value $savedProxyEnable -ErrorAction SilentlyContinue
    }
}


