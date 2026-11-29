#Requires -Version 5.1
<#
.SYNOPSIS
    Watchdog: clean up Windows Sandbox if the parent test script dies unexpectedly.

.DESCRIPTION
    沙盒测试脚本被中断（Ctrl+C、任务被终止、工具调用取消）时，finally 不会执行，
    会留下 WindowsSandboxServer / RemoteSession，导致下一次启动报「沙盒无法初始化」。
    本看门狗由测试脚本以独立进程启动，监听父进程：
    - 父进程正常结束：父进程的 finally 会先结束本看门狗，看门狗不做任何清理；
    - 父进程被强杀：看门狗发现父进程消失，强制结束所有 WindowsSandbox* 进程。

    父进程身份由 PID + 启动时间共同确定：PID 可能被系统复用给别的进程，
    只看 PID 会在父进程死后仍判断其「存活」。

.PARAMETER ParentPid
    父进程（测试脚本）的 PID。

.PARAMETER ParentStartTicks
    父进程启动时间（UTC Ticks）；为 0 时只按 PID 判断。

.PARAMETER MaxMinutes
    看门狗自身的最长存活时间，默认 45 分钟，防止异常情况下永久驻留。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [int]$ParentPid,
    [long]$ParentStartTicks = 0,
    [int]$MaxMinutes = 45
)

function Test-ParentAlive
{
    $process = Get-Process -Id $ParentPid -ErrorAction SilentlyContinue
    if (-not $process)
    {
        return $false
    }
    if ($ParentStartTicks -eq 0)
    {
        return $true
    }
    try
    {
        return $process.StartTime.ToUniversalTime().Ticks -eq $ParentStartTicks
    }
    catch
    {
        # 无权读取启动时间时保守处理：视为存活，不误杀
        return $true
    }
}

$deadline = (Get-Date).AddMinutes($MaxMinutes)
while ((Get-Date) -lt $deadline)
{
    if (-not (Test-ParentAlive))
    {
        # 父进程异常消失：清理本次可能遗留的沙盒进程
        Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue |
            Stop-Process -Force -ErrorAction SilentlyContinue
        break
    }
    Start-Sleep -Seconds 1
}
