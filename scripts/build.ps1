#Requires -Version 5.1
<#
.SYNOPSIS
    Configure and build my_dock with the CMake presets.

.DESCRIPTION
    Loads .env through scripts/env.ps1, then runs cmake configure + build.
    Optionally runs ctest and starts the built executable.

    my_dock.exe 与 my_dock_widgets.exe 运行时会锁住自己的输出文件，不清掉它们链接阶段会报
    LNK1168（无法打开 exe 进行写入）。默认只给出可操作提示并失败，显式传 -StopRunning 才结束进程。

.PARAMETER Preset
    debug or release (default: debug).

.PARAMETER Test
    Run ctest after a successful build.

.PARAMETER Run
    Start build/<preset>/my_dock.exe after a successful build.

.PARAMETER Clean
    Delete build/<preset> before configuring.

.PARAMETER StopRunning
    End a running my_dock / my_dock_widgets before building.

.PARAMETER NoSign
    Skip automatic code signing after a successful release build.
    Release builds sign the three executables when .env sets MYDOCK_SIGN_THUMBPRINT.

.PARAMETER ConfigureOnly
    Stop after cmake configure. The configure step is what makes vcpkg install the
    manifest dependencies, so this is the way to warm (or verify) the dependency tree
    without compiling the project.

.PARAMETER CleanVcpkgAfterBuild
    Let vcpkg delete the buildtrees and packages of each port right after it is built.
    CI uses this: a cold Qt build leaves ~22 GB of buildtrees plus ~6 GB of packages on
    the runner's system disk, which is what overflows it. Locally the default (keep
    them) stays, so incremental vcpkg rebuilds keep working.

.EXAMPLE
    .\scripts\build.ps1
    .\scripts\build.ps1 -Preset release -Test
    .\scripts\build.ps1 -StopRunning -Test
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')]
    [string]$Preset = 'debug',
    [switch]$Test,
    [switch]$Run,
    [switch]$Clean,
    [switch]$StopRunning,
    [switch]$NoSign,
    [switch]$ConfigureOnly,
    [switch]$CleanVcpkgAfterBuild
)

$ErrorActionPreference = 'Stop'

# 加载 .env（同会话生效）
. (Join-Path $PSScriptRoot 'env.ps1')

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot "build/$Preset"

# 正在运行的 my_dock 会锁住 build/<preset>/my_dock.exe：链接阶段报 LNK1168。
# 这里先给出明确提示，避免只看到一条「无法打开 exe 进行写入」的链接错误。
# -ConfigureOnly 不链接产物，运行中的实例不影响它，因此不需要先退出。
if (-not $ConfigureOnly)
{
    $running = @(Get-Process -Name my_dock, my_dock_widgets -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0)
    {
        $names = ($running | ForEach-Object { "$($_.ProcessName)(pid $($_.Id))" }) -join '、'
        if (-not $StopRunning)
        {
            throw "my_dock 正在运行（$names），构建会在链接阶段失败（LNK1168）。请先退出它，或用 -StopRunning 让脚本结束它。"
        }
        Write-Host "[build] stopping $names"
        $running | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
        # 进程句柄释放有延迟：轮询到进程真的消失再进链接，避免偶发 LNK1168
        for ($attempt = 0; $attempt -lt 30; ++$attempt)
        {
            if (-not (Get-Process -Name my_dock, my_dock_widgets -ErrorAction SilentlyContinue))
            {
                break
            }
            Start-Sleep -Milliseconds 100
        }
    }
}

if ($Clean -and (Test-Path -LiteralPath $buildDir))
{
    Write-Host "[build] removing $buildDir"
    Remove-Item -LiteralPath $buildDir -Recurse -Force
}

$cmake = $env:CMAKE_EXE
if (-not (Get-Command $cmake -ErrorAction SilentlyContinue))
{
    throw "cmake not found: $cmake (set CMAKE_EXE in .env)"
}

Write-Host "[build] configure preset: $Preset"
# vcpkg 的中间产物本机留着（增量重建要用），CI 上必须建完就清，否则冷构建的
# 22 GB buildtrees + 5.8 GB packages 会把 runner 的系统盘写满。
# 显式传空值而不只是「不传」：避免沿用上一次配置里残留的旧选项。
$vcpkgInstallOptions = if ($CleanVcpkgAfterBuild) {
    '--clean-buildtrees-after-build;--clean-packages-after-build'
} else {
    ''
}
Write-Host "[build] vcpkg install options: '$vcpkgInstallOptions'"
& $cmake --preset $Preset "-DVCPKG_INSTALL_OPTIONS=$vcpkgInstallOptions"
if ($LASTEXITCODE -ne 0) { throw "configure failed with exit code $LASTEXITCODE" }

if ($ConfigureOnly)
{
    # 只跑到 configure：vcpkg 的 manifest 依赖在这一步装好，CI 的依赖预热任务只需要这些
    Write-Host '[build] configure only: dependencies installed, skipping build'
    return
}

Write-Host "[build] build preset: $Preset"
# 中文版 VS 的 /showIncludes 依赖行无法被 CMake 按本地化前缀过滤，会在日志里刷屏；
# 这里只丢弃这类依赖行，编译器告警与错误原样保留。
& $cmake --build --preset $Preset 2>&1 | Where-Object {
    $line = "$_"
    $line -notmatch '包含文件:' -and $line -notmatch '^Note: including file:'
}
if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

if ($Test)
{
    $ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
    if (-not (Test-Path -LiteralPath $ctest)) { $ctest = 'ctest' }
    Write-Host "[build] running tests"
    & $ctest --preset $Preset --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "tests failed with exit code $LASTEXITCODE" }
}

# Release 产物自动签名：只在 .env 配置了指纹时执行；Debug 不签（调试 CRT 不可分发）。
# 测试跑完再签，测试失败时不必浪费时间访问时间戳服务器。
if (-not $NoSign -and $Preset -eq 'release')
{
    if ([string]::IsNullOrWhiteSpace($env:MYDOCK_SIGN_THUMBPRINT))
    {
        Write-Warning '[build] MYDOCK_SIGN_THUMBPRINT 未设置，release 产物不签名；不需要签名时忽略此提示'
    }
    else
    {
        $signFiles = @('my_dock.exe', 'my_dock_widgets.exe', 'my_dock_wallpaper.exe') |
            ForEach-Object { Join-Path $buildDir $_ }
        & (Join-Path $PSScriptRoot 'sign.ps1') -Files $signFiles
    }
}

$exe = Join-Path $buildDir 'my_dock.exe'
if (-not (Test-Path -LiteralPath $exe))
{
    throw "executable not found: $exe"
}

Write-Host "[build] done: $exe"
if ($Run) { Start-Process -FilePath $exe }
