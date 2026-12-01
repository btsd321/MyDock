#Requires -Version 5.1
<#
.SYNOPSIS
    Copy the MSVC C/C++ runtime next to a build so it runs on a clean machine/sandbox.

.DESCRIPTION
    Visual Studio 的调试 CRT（ucrtbased / vcruntime140d）不可再分发，所以只有 Release
    产物可以拷贝运行时；Debug 产物请在装有 VS 的机器上运行。
    补齐后产物目录可整体复制到未装 VC 运行库的机器：windeployqt 只负责 Qt 部分。

    产物是**三个进程**：dock（my_dock.exe）与它拉起的小部件宿主（my_dock_widgets.exe）、
    壁纸辅助进程（my_dock_wallpaper.exe）。两个监督者都按 dock 可执行文件所在目录拼路径，
    因此三者必须同级；脚本在拷贝 CRT 前先确认三个 exe 都在产物目录里，
    避免打出一个「dock 能起、小部件永远拉不起来」的包。

.PARAMETER Preset
    debug 或 release，默认 release。

.EXAMPLE
    .\scripts\pack-runtime.ps1
    .\scripts\pack-runtime.ps1 -Preset debug   # 仅调试机使用，通常会失败
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')]
    [string]$Preset = 'release'
)

$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'env.ps1')

if ($Preset -eq 'debug')
{
    Write-Warning 'Debug CRT (ucrtbased) is not redistributable; a clean sandbox will fail to start Debug binaries.'
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$targetDir = Join-Path $repoRoot "build/$Preset"
if (-not (Test-Path -LiteralPath $targetDir))
{
    throw "build directory not found: $targetDir (run scripts/build.ps1 -Preset $Preset first)"
}

# ---- 三个可执行文件必须同级 ----
# 两个监督者（WidgetHostSupervisor / WallpaperHostSupervisor）都按 dock 可执行文件所在目录拼
# my_dock_widgets.exe / my_dock_wallpaper.exe，两个辅助进程都不能落在别的目录。根
# CMakeLists.txt 已把三个 exe 输出到同一个 build/<preset>/，所以这里做的是「确认两个辅助进程
# 跟 dock 一起被构建出来」，而不是搬家（源与目标同一路径，自拷贝没有意义）。缺任何一个直接
# 失败：否则打出的包 dock 能起，小部件却永远拉不起来、动态壁纸一直回退到系统壁纸，而构建
# 日志里只有一行「host 不存在」的告警。
$executables = @('my_dock.exe', 'my_dock_widgets.exe', 'my_dock_wallpaper.exe')
foreach ($name in $executables)
{
    $exePath = Join-Path $targetDir $name
    if (-not (Test-Path -LiteralPath $exePath))
    {
        throw "$name not found in $targetDir (run scripts/build.ps1 -Preset $Preset first)"
    }
}
Write-Host "[runtime] executables present: $($executables -join ', ')"

if (-not $env:VS_INSTALL_DIR)
{
    throw 'VS_INSTALL_DIR is not set in .env; cannot locate the VC redistributable.'
}

$redistRoot = Join-Path $env:VS_INSTALL_DIR 'VC/Redist/MSVC'
if (-not (Test-Path -LiteralPath $redistRoot))
{
    throw "VC redistributable not found under: $redistRoot"
}

# 取工具集版本号最大的 CRT 目录：VS 2022 为 14.4x/VC143，VS 2026 为 14.5x/VC145。
# 只看形如 14.52.37025 的版本目录（v145 之类只放 vc_redist 安装包），按 [version] 排序而非字符串排序。
$crtDir = Get-ChildItem -LiteralPath $redistRoot -Directory |
    Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
    Sort-Object -Property { [version]$_.Name } -Descending |
    ForEach-Object {
        Get-ChildItem -LiteralPath (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue
    } |
    Select-Object -First 1 -ExpandProperty FullName

if (-not $crtDir)
{
    throw 'x64/Microsoft.VC*.CRT not found; check the Visual Studio C++ workload.'
}
Write-Host "[runtime] using CRT from $crtDir"

$copied = 0
foreach ($dll in Get-ChildItem -LiteralPath $crtDir -Filter '*.dll')
{
    Copy-Item -LiteralPath $dll.FullName -Destination $targetDir -Force
    $copied++
}

Write-Host "[runtime] copied $copied VC runtime DLL(s) to $targetDir"
