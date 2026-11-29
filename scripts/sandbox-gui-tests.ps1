#Requires -Version 5.1
<#
.SYNOPSIS
    Runs inside Windows Sandbox: execute my_dock GUI tests from a local copy.

.DESCRIPTION
    Invoked by run-gui-tests-sandbox.ps1 through the .wsb LogonCommand.
    The release build directory is mapped read-only at C:\mydock-build,
    results go to C:\results.

    先把构建目录复制到沙箱本地 C:\mydock-run 再执行，避免从映射目录直接运行；
    测试结果写入映射目录后，沙盒内自行关机；客户端检测到会话结束会自动退出，\n    宿主只等待并处理可能出现的「连接已丢失」提示，超时才强杀客户端。

.PARAMETER TestNames
    Comma separated test case names (DockWindow,AppBar, ...).
#>
[CmdletBinding()]
param(
    [string]$TestNames = 'DockWindow'
)

$ErrorActionPreference = 'Continue'

$buildRoot = 'C:\mydock-build'
$resultDir = 'C:\results'
$localRunDir = 'C:\mydock-run'
New-Item -ItemType Directory -Force -Path $resultDir | Out-Null

$utf8 = New-Object System.Text.UTF8Encoding($false)
$diag = New-Object System.Collections.Generic.List[string]
$diag.Add("time=$(Get-Date -Format o)")
$diag.Add("tests=$TestNames")
$diag.Add("OS=$([System.Environment]::OSVersion.VersionString)")

$names = @($TestNames -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
$overallExit = 0

try
{
    $diag.Add("buildRoot=$buildRoot exists=$(Test-Path -LiteralPath $buildRoot)")

    # 复制到沙箱本地磁盘后执行，避免映射目录的执行差异
    if (Test-Path -LiteralPath $localRunDir) { Remove-Item -LiteralPath $localRunDir -Recurse -Force }
    robocopy.exe $buildRoot $localRunDir /E /NFL /NDL /NJH /NJS /NP | Out-Null
    # robocopy 约定：0-7 为成功码，>=8 才是错误
    if ($LASTEXITCODE -ge 8)
    {
        throw "robocopy failed with exit code $LASTEXITCODE"
    }
    $diag.Add("copied to $localRunDir, dlls=$((Get-ChildItem -LiteralPath $localRunDir -Filter *.dll).Count)")

    $env:MYDOCK_GUI_TESTS = '1'
    $env:QT_QPA_PLATFORM = 'windows'
    $diag.Add("names count=$($names.Count) list=$($names -join '|')")

    foreach ($name in $names)
    {
        # 用例目标名：tst_<小写名>（tests/auto/<模块>/<层>/tst_*.cpp 对应）
        if ([string]::IsNullOrWhiteSpace($name))
        {
            continue
        }
        $exe = Join-Path $localRunDir ("tst_" + $name.ToLowerInvariant() + ".exe")
        $logFile = Join-Path $resultDir "$name.txt"
        $diag.Add("test=$name exe exists=$(Test-Path -LiteralPath $exe)")

        if (-not (Test-Path -LiteralPath $exe))
        {
            [System.IO.File]::WriteAllText($logFile, "exit=127`r`nexecutable not found: $exe", $utf8)
            $overallExit = 1
            continue
        }

        $stdout = Join-Path $localRunDir "$name-stdout.txt"
        $stderr = Join-Path $localRunDir "$name-stderr.txt"
        $process = Start-Process -FilePath $exe -Wait -PassThru `
            -RedirectStandardOutput $stdout -RedirectStandardError $stderr
        $exitCode = $process.ExitCode

        $text = ''
        if (Test-Path -LiteralPath $stdout) { $text += (Get-Content -LiteralPath $stdout -Raw) }
        if (Test-Path -LiteralPath $stderr) { $text += "`r`n--- stderr ---`r`n" + (Get-Content -LiteralPath $stderr -Raw) }

        # 按 Totals 行的数字判定：必须有通过、零失败、零跳过。
        # 不能用 'Totals:.*0 failed' 这类子串匹配——「10 failed」也会命中，全部跳过也会被当作通过。
        if ($exitCode -eq 0)
        {
            $totals = [regex]::Match($text, 'Totals:\s*(\d+)\s+passed,\s*(\d+)\s+failed,\s*(\d+)\s+skipped')
            if (-not $totals.Success -or [int]$totals.Groups[1].Value -eq 0 -or
                [int]$totals.Groups[2].Value -ne 0 -or [int]$totals.Groups[3].Value -ne 0)
            {
                $exitCode = 1
                $diag.Add("test=$name Totals missing, failed or skipped")
            }
        }

        $diag.Add("test=$name exit=$exitCode")
        [System.IO.File]::WriteAllText($logFile, "exit=$exitCode`r`n$text", $utf8)

        if ($exitCode -ne 0)
        {
            $overallExit = 1
        }
    }
}
catch
{
    $overallExit = 1
    $diag.Add("exception=$($_.Exception.Message)")
}

$diag.Add("finalExit=$overallExit")
[System.IO.File]::WriteAllText((Join-Path $resultDir 'diagnostics.txt'), ($diag -join "`r`n"), $utf8)
"exit=$overallExit" | Out-File -LiteralPath (Join-Path $resultDir 'exit.txt') -Encoding utf8

# 主动关机：测试结果已写到映射目录，沙盒内执行 shutdown 让 VM 自行结束；
# 宿主可能看到「与沙盒的连接已丢失 (0x80072746)」提示，由宿主脚本点掉「确定」。
# 不再只依赖宿主 WM_CLOSE，否则关窗确认框一旦没点中就会一直挂到超时。
# 关机尝试的结果要落盘：diagnostics.txt 在上面已经写过一次，必须等结果确定后补写，
# 否则「shutdown requested / 失败原因」永远进不了文件。
$diag.Add('shutdown requested')
$shutdownIssued = $false
shutdown.exe /s /t 5 /f | Out-Null
# 原生命令失败不会抛异常，只能看退出码
if ($LASTEXITCODE -eq 0)
{
    $shutdownIssued = $true
}
else
{
    $diag.Add("shutdown.exe exit=$LASTEXITCODE")
}
if (-not $shutdownIssued)
{
    # shutdown.exe 被策略拦住时才退到 Stop-Computer；成功时不重复调用（会报「正在关机」）
    try
    {
        Stop-Computer -Force -ErrorAction Stop
    }
    catch
    {
        $diag.Add("Stop-Computer failed: $($_.Exception.Message)")
    }
}
[System.IO.File]::WriteAllText((Join-Path $resultDir 'diagnostics.txt'), ($diag -join "`r`n"), $utf8)



