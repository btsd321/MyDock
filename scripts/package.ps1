#Requires -Version 5.1
<#
.SYNOPSIS
    Build the distributable packages for my_dock: portable ZIP and per-user MSI.

.DESCRIPTION
    流程：build → pack-runtime → 整理运行时目录 → cpack（ZIP / WIX）→ 复制到 dist/。

    build/<preset>/package/ 里只放发布需要的文件：
    - my_dock.exe / my_dock_widgets.exe / my_dock_wallpaper.exe：两个辅助进程都必须与 dock 同级
      （见 pack-runtime.ps1）；
    - FFmpeg 动态库 avcodec / avformat / avutil / swresample / swscale（LGPL-2.1+ 动态链接，
      只有壁纸辅助进程加载；swresample 用于壁纸音轨重采样）；
    - 产物目录根下的运行库 DLL（Qt、vcpkg 依赖、VC 运行库），排除只有测试用的
      Qt6Test.dll；
    - Qt 插件目录 platforms / styles / imageformats / iconengines / tls；
    - LICENSE 与 THIRD_PARTY_NOTICES.md（MIT 要求随分发保留版权与许可声明）。
    测试可执行文件（tst_*.exe、FakeWidgetHost.exe）一律不进包，脚本会断言这一点。

    CPack 会把上面这个目录整棵装进包：
    - ZIP 解压即可运行，顶层一层 my_dock-<version>-win64/；
    - MSI 是当前用户安装（默认 %LOCALAPPDATA%\my_dock，安装向导可改目录），
      带开始菜单快捷方式与卸载项，升级用固定 UpgradeCode 覆盖安装。
    详细契约见 docs/packaging.md。

    只允许 Release：Debug 的调试 CRT（ucrtbased）不可再分发，打出来的包在干净机器
    上起不来。

.PARAMETER Format
    zip / msi / both，默认 both。

.PARAMETER SkipBuild
    跳过 build.ps1（已经构建过时用）。

.PARAMETER SkipRuntime
    跳过 pack-runtime.ps1（VC 运行库已补齐到产物目录时用）。

.PARAMETER StopRunning
    构建前结束正在运行的 dock，等价于 build.ps1 -StopRunning。

.PARAMETER NoSign
    跳过自动代码签名。默认在 .env 配置 MYDOCK_SIGN_THUMBPRINT 时，给三个 exe 与 MSI 签名。

.PARAMETER OutputDir
    产物目录，默认 <repo>/dist（已被 .gitignore 忽略）。

.EXAMPLE
    .\scripts\package.ps1
    .\scripts\package.ps1 -Format zip -SkipBuild
    .\scripts\package.ps1 -Format both -SkipBuild -SkipRuntime
#>
[CmdletBinding()]
param(
    [ValidateSet('zip', 'msi', 'both')]
    [string]$Format = 'both',

    [switch]$SkipBuild,

    [switch]$SkipRuntime,

    [switch]$StopRunning,

    [switch]$NoSign,

    [string]$OutputDir
)

$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'env.ps1')

<#
.SYNOPSIS
    断言 MSI 的 Word Count 汇总位（PID 15）带「安装不需要提权」位（0x8）。
.DESCRIPTION
    WiX 4 的 Package/@Scope="perUser" 会把 Word Count 设为 10（压缩源 2 + 免提权 8），
    这是纯 per-user 包的标记。这里只读校验、不改文件：缺位说明 WiX 版本或模板行为变了，
    此时包可能被 Windows Installer 当成「需要提权」的包处理，必须失败而不是发布。
    注意 PID：Word Count 是 15，19 是 Security（早期误把 19 当 Word Count 会改坏签名信息）。
.PARAMETER MsiPath
    要校验的 .msi 路径。
#>
function Assert-MsiPerUserFlag
{
    param(
        [Parameter(Mandatory)][string]$MsiPath
    )

    $installer = New-Object -ComObject WindowsInstaller.Installer
    $database = $null
    $summary = $null
    try
    {
        $database = $installer.GetType().InvokeMember('OpenDatabase', 'InvokeMethod', $null,
            $installer, @($MsiPath, 0))
        $summary = $database.GetType().InvokeMember('SummaryInformation', 'GetProperty', $null,
            $database, @(0))
        $wordCount = [int]$summary.GetType().InvokeMember('Property', 'GetProperty', $null,
            $summary, @(15))
    }
    finally
    {
        if ($summary)
        {
            [System.Runtime.InteropServices.Marshal]::ReleaseComObject($summary) | Out-Null
        }
        if ($database)
        {
            [System.Runtime.InteropServices.Marshal]::ReleaseComObject($database) | Out-Null
        }
        [System.Runtime.InteropServices.Marshal]::ReleaseComObject($installer) | Out-Null
    }

    if (($wordCount -band 8) -eq 0)
    {
        throw "MSI 的 Word Count=$wordCount 没有「免提权安装」位（0x8）：WiX 没有按 perUser 生成包，检查 CPACK_WIX_VERSION / CPACK_WIX_INSTALL_SCOPE。"
    }
    Write-Host "[package] MSI Word Count=$wordCount（含免提权位，per-user 包）"
}

<#
.SYNOPSIS
    只读查询 MSI 表，断言安装选项页、桌面快捷方式与卸载自定义动作都编进了包。
.DESCRIPTION
    这些内容来自 cmake/wix-installer-options.wxs.in（经 CPACK_WIX_EXTRA_SOURCES 编入）。
    任何一项缺失都说明 CPack 没有带上额外源文件或 UI 引用被改回了默认值，包能装但
    没有选项页 / 卸载不清理，必须失败。数据库以只读模式（0）打开，不改文件。
.PARAMETER MsiPath
    要校验的 .msi 路径。
#>
function Assert-MsiInstallerOptions
{
    param(
        [Parameter(Mandatory)][string]$MsiPath
    )

    # 表名、主键列与期望值：主键值逐条查询，查不到即缺失
    $expectations = @(
        @{ Table = 'Dialog'; Column = 'Dialog'; Value = 'MyDockOptionsDlg' },
        @{ Table = 'Component'; Column = 'Component'; Value = 'MyDockDesktopShortcut' },
        @{ Table = 'Component'; Column = 'Component'; Value = 'MyDockAutoStartOn' },
        @{ Table = 'Component'; Column = 'Component'; Value = 'MyDockAutoStartOff' },
        @{ Table = 'Shortcut'; Column = 'Shortcut'; Value = 'MyDockDesktopShortcutLink' },
        @{ Table = 'Binary'; Column = 'Name'; Value = 'MyDockUninstallDll' },
        @{ Table = 'CustomAction'; Column = 'Action'; Value = 'MyDockUninstallPrompt' },
        @{ Table = 'CustomAction'; Column = 'Action'; Value = 'MyDockUninstallCleanup' },
        @{ Table = 'InstallExecuteSequence'; Column = 'Action'; Value = 'MyDockUninstallPrompt' },
        @{ Table = 'InstallExecuteSequence'; Column = 'Action'; Value = 'MyDockUninstallCleanup' }
    )

    $installer = New-Object -ComObject WindowsInstaller.Installer
    $database = $null
    $missing = @()
    try
    {
        $database = $installer.GetType().InvokeMember('OpenDatabase', 'InvokeMethod', $null,
            $installer, @($MsiPath, 0))
        foreach ($item in $expectations)
        {
            # 值都是本脚本里的固定标识符，不含引号，直接拼进查询是安全的
            $query = "SELECT ``{0}`` FROM ``{1}`` WHERE ``{0}`` = '{2}'" -f $item.Column, $item.Table, $item.Value
            $view = $null
            $record = $null
            try
            {
                $view = $database.GetType().InvokeMember('OpenView', 'InvokeMethod', $null,
                    $database, @($query))
                $view.GetType().InvokeMember('Execute', 'InvokeMethod', $null, $view, $null) | Out-Null
                $record = $view.GetType().InvokeMember('Fetch', 'InvokeMethod', $null, $view, $null)
                if (-not $record)
                {
                    $missing += "$($item.Table).$($item.Value)"
                }
            }
            catch
            {
                # 表本身不存在时 OpenView 会抛异常，同样算缺失；异常文本要带上：
                # 包损坏、数据库被占用、表名写错都会走到这里，只报「缺少条目」会把
                # 排查方向错拉到 CPACK_WIX_EXTRA_SOURCES 上
                $missing += "$($item.Table).$($item.Value)（$($_.Exception.Message)）"
            }
            finally
            {
                if ($record)
                {
                    [System.Runtime.InteropServices.Marshal]::ReleaseComObject($record) | Out-Null
                }
                if ($view)
                {
                    $view.GetType().InvokeMember('Close', 'InvokeMethod', $null, $view, $null) | Out-Null
                    [System.Runtime.InteropServices.Marshal]::ReleaseComObject($view) | Out-Null
                }
            }
        }
    }
    finally
    {
        if ($database)
        {
            [System.Runtime.InteropServices.Marshal]::ReleaseComObject($database) | Out-Null
        }
        [System.Runtime.InteropServices.Marshal]::ReleaseComObject($installer) | Out-Null
    }

    if ($missing.Count -gt 0)
    {
        throw "MSI 缺少安装选项 / 卸载清理相关条目：$($missing -join ', ')。检查 cmake/Package.cmake 的 CPACK_WIX_EXTRA_SOURCES 与 CPACK_WIX_UI_REF。"
    }
    Write-Host "[package] MSI 含安装选项页、桌面快捷方式组件与卸载自定义动作（$($expectations.Count) 项）"
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$preset = 'release'
$buildDir = Join-Path $repoRoot "build/$preset"
$stageDir = Join-Path $buildDir 'package'
$cpackOut = Join-Path $buildDir 'package-out'
if (-not $OutputDir)
{
    $OutputDir = Join-Path $repoRoot 'dist'
}

# ---- 1. 构建与运行时 ----
if (-not $SkipBuild)
{
    # 注意用哈希表 splatting：数组 splatting 会按位置参数传，'-Preset' 会被当成值
    $buildArgs = @{ Preset = $preset }
    if ($StopRunning)
    {
        $buildArgs['StopRunning'] = $true
    }
    if ($NoSign)
    {
        $buildArgs['NoSign'] = $true
    }
    & (Join-Path $PSScriptRoot 'build.ps1') @buildArgs
}
if (-not $SkipRuntime)
{
    & (Join-Path $PSScriptRoot 'pack-runtime.ps1') -Preset $preset
}

# Release exe 先签再进 staging：ZIP 是从 staging 直接压的，ZIP 本身不能签名，
# 只有在打包前签好 exe，解压出来的程序才带签名。build.ps1 已经签过的文件会被
# sign.ps1 识别并跳过，不会重复访问时间戳服务器。
if (-not $NoSign)
{
    if ([string]::IsNullOrWhiteSpace($env:MYDOCK_SIGN_THUMBPRINT))
    {
        Write-Warning '[package] MYDOCK_SIGN_THUMBPRINT 未设置，产物不签名；不需要签名时忽略此提示'
    }
    else
    {
        $signFiles = @('my_dock.exe', 'my_dock_widgets.exe', 'my_dock_wallpaper.exe') |
            ForEach-Object { Join-Path $buildDir $_ }
        & (Join-Path $PSScriptRoot 'sign.ps1') -Files $signFiles
    }
}

# ---- 2. 整理运行时目录 ----
# 这些文件缺一个都不该继续：打出来的包装得上却起不来，比直接失败更难排查
$required = @(
    'my_dock.exe',
    'my_dock_widgets.exe',
    'my_dock_wallpaper.exe',
    'Qt6Core.dll',
    'platforms\qwindowsdcomp.dll',
    'vcruntime140.dll'
)
foreach ($relative in $required)
{
    $full = Join-Path $buildDir $relative
    if (-not (Test-Path -LiteralPath $full))
    {
        throw "缺少 $relative（$buildDir）。先运行 scripts\build.ps1 -Preset release 与 scripts\pack-runtime.ps1 -Preset release。"
    }
}

if (Test-Path -LiteralPath $stageDir)
{
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
New-Item -ItemType Directory -Path $stageDir | Out-Null

foreach ($exe in @('my_dock.exe', 'my_dock_widgets.exe', 'my_dock_wallpaper.exe'))
{
    Copy-Item -LiteralPath (Join-Path $buildDir $exe) -Destination $stageDir
}

# 根目录的 DLL：Qt/vcpkg 运行库 + pack-runtime 补进来的 VC 运行库。
# 排除 Qt6Test.dll——只有测试目标链接它，发布包不需要，也避免暗示可以跑测试。
Get-ChildItem -LiteralPath $buildDir -Filter '*.dll' -File |
    Where-Object { $_.Name -ne 'Qt6Test.dll' } |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $stageDir }

# Qt 插件目录：缺平台插件进程起不来（本包只带自编译的 windowsdcomp），缺 tls 插件天气连不上 HTTPS
foreach ($pluginDir in @('platforms', 'styles', 'imageformats', 'iconengines', 'tls'))
{
    $source = Join-Path $buildDir $pluginDir
    if (-not (Test-Path -LiteralPath $source))
    {
        throw "缺少 Qt 插件目录：$source（重新构建让 cmake/DeployQtPlugins.cmake 部署）"
    }
    Copy-Item -LiteralPath $source -Destination $stageDir -Recurse
    Get-ChildItem -LiteralPath (Join-Path $stageDir $pluginDir) -Filter '*.pdb' -File -Recurse |
        Remove-Item -Force
}

# 平台插件只带自编译的 windowsdcomp（src/main.cpp 里默认把它设为 QT_QPA_PLATFORM），
# 再带一份 stock qwindows.dll 属于重复，且会让「实际加载的是哪个插件」变得不可验证
# （Qt 先查应用目录，测试中出现过改了插件却没被加载的情况）。
#
# 取舍：包里没有备用平台插件。qwindowsdcomp.dll 缺失或加载失败时，
# src/win/common/PlatformPlugin.cpp 的 selectDefaultPlatformPlugin() 会因为 `platforms/`
# 下找不到插件而直接跳过设置平台名，Qt 的插件查找随后失败，程序**直接起不来**（没有
# 回退到 stock qwindows 的可能）。这是有意的：宁可起不来，也不要出现「装上了、跑起来了，
# 但透明与视频层悄悄走回旧路径」这种更难排查的状态。为保证坏包不外流，上面的 $required
# 清单里列了 platforms\qwindowsdcomp.dll，缺它时打包直接 throw，不会产出 ZIP / MSI。
$stockPlatform = Join-Path $stageDir 'platforms\qwindows.dll'
if (Test-Path -LiteralPath $stockPlatform)
{
    Remove-Item -LiteralPath $stockPlatform -Force
}

foreach ($document in @('LICENSE', 'THIRD_PARTY_NOTICES.md'))
{
    $source = Join-Path $repoRoot $document
    if (-not (Test-Path -LiteralPath $source))
    {
        throw "缺少 $document（$repoRoot）"
    }
    Copy-Item -LiteralPath $source -Destination $stageDir
}

# 测试产物绝不能进包：ZIP 里出现 tst_*.exe 说明 staging 的过滤逻辑被改坏了
$stray = @(Get-ChildItem -LiteralPath $stageDir -File -Recurse |
        Where-Object { $_.Name -match '^(tst_.*\.exe|FakeWidgetHost\.exe|Qt6Test\.dll)$' })
if ($stray.Count -gt 0)
{
    $names = ($stray | ForEach-Object { $_.Name }) -join ', '
    throw "运行时目录混入测试产物：$names"
}

# 卸载自定义动作 DLL 只进 MSI 的 Binary 表：出现在安装目录里说明它被输出到了产物根目录
$strayAction = @(Get-ChildItem -LiteralPath $stageDir -Filter 'my_dock_uninstall.*' -File -Recurse)
if ($strayAction.Count -gt 0)
{
    throw "运行时目录混入卸载自定义动作：$(($strayAction | ForEach-Object { $_.Name }) -join ', ')（它只应嵌进 MSI）"
}

$stagedExes = @(Get-ChildItem -LiteralPath $stageDir -Filter '*.exe' -File)
if ($stagedExes.Count -ne 3)
{
    $names = ($stagedExes | ForEach-Object { $_.Name }) -join ', '
    throw "运行时目录应只有 my_dock.exe、my_dock_widgets.exe 与 my_dock_wallpaper.exe，实际：$names"
}

# FFmpeg 动态库（文件名带 ABI 主版本号，按前缀匹配）：缺任何一个，壁纸辅助进程起不来，
# 启动台的视频 / 场景背景会一直回退到系统壁纸，而 dock 本身看起来一切正常。
# 这五个里 avcodec / avformat / swscale 负责出帧，swresample 负责壁纸音轨重采样
# （见 src/wallpaper/media/AudioDecoder）；avutil 是 FFmpeg 的基础库，vcpkg 没有对应特性，
# 所以 vcpkg.json 的 ffmpeg 开四个特性：avcodec / avformat / swscale / swresample。
$ffmpegDlls = @('avcodec', 'avformat', 'avutil', 'swresample', 'swscale')
foreach ($prefix in $ffmpegDlls)
{
    if (-not (Get-ChildItem -LiteralPath $stageDir -Filter "$prefix-*.dll" -File))
    {
        throw "运行时目录缺少 FFmpeg 动态库 $prefix-*.dll（壁纸辅助进程依赖它）"
    }
}

$stagedSize = (Get-ChildItem -LiteralPath $stageDir -File -Recurse | Measure-Object -Property Length -Sum).Sum
Write-Host ("[package] staged {0} file(s), {1:N1} MB: {2}" -f
    (Get-ChildItem -LiteralPath $stageDir -File -Recurse).Count, ($stagedSize / 1MB), $stageDir)

# ---- 3. WiX（只有出 MSI 才需要）----
if ($Format -ne 'zip')
{
    # 安装包产品图标复用构建时生成、已嵌入 exe 的多尺寸 ICO（cmake/AppIcon.cmake），
    # 缺它说明 release 没有按当前 CMakeLists 重新构建
    $appIcon = Join-Path $buildDir 'generated/my_dock/app.ico'
    if (-not (Test-Path -LiteralPath $appIcon))
    {
        throw "缺少构建生成的应用图标：$appIcon。先运行 scripts\build.ps1 -Preset release。"
    }

    # 卸载自定义动作 DLL（src/installer/）由 wix 编进 Binary 表；缺它 wix build 只会报一句找不到文件
    $uninstallDll = Join-Path $buildDir 'installer/my_dock_uninstall.dll'
    if (-not (Test-Path -LiteralPath $uninstallDll))
    {
        throw "缺少卸载自定义动作：$uninstallDll。先运行 scripts\build.ps1 -Preset release。"
    }

    # CPACK_WIX_VERSION 从 CMake 3.27 才有；低于它 CPack 会回落到 WiX 3 的
    # candle/light，而本机装的是 WiX 4 的 wix.exe，cpack 只会报一句看不懂的错
    $cmakeExe = if ($env:CMAKE_EXE) { $env:CMAKE_EXE } else { 'cmake' }
    $cmakeVersionText = (& $cmakeExe --version | Select-Object -First 1)
    if ($cmakeVersionText -notmatch '(\d+\.\d+\.\d+)')
    {
        throw "无法识别 CMake 版本：$cmakeVersionText"
    }
    $cmakeVersion = [version]$matches[1]
    if ($cmakeVersion -lt [version]'3.27')
    {
        throw "MSI 打包需要 CMake 3.27 及以上（CPACK_WIX_VERSION 从 3.27 开始支持），当前 $cmakeVersion。"
    }

    $wixExe = $null
    $wixCommand = Get-Command wix -ErrorAction SilentlyContinue
    if ($wixCommand)
    {
        $wixExe = $wixCommand.Source
    }
    else
    {
        # dotnet tool install --global 把 wix.exe 放在这里；登录新开的终端才会自动进 PATH，
        # 当前 DSH/构建会话可能还没有，所以按固定位置兜底
        $candidate = Join-Path $env:USERPROFILE '.dotnet\tools\wix.exe'
        if (Test-Path -LiteralPath $candidate)
        {
            $wixExe = $candidate
        }
    }
    if (-not $wixExe)
    {
        throw @'
未找到 WiX 工具链（wix.exe）。MSI 需要 WiX 4：
  dotnet tool install --global wix --version 4.0.4
  wix extension add --global WixToolset.UI.wixext/4.0.4
（需要 .NET SDK 8；只想出 ZIP 时用 -Format zip。）
'@
    }

    $wixVersion = (& $wixExe --version 2>&1 | Out-String).Trim()
    if ($wixVersion -notmatch '^4\.')
    {
        throw "WiX 版本 $wixVersion 与 CPACK_WIX_VERSION=4 不匹配；请安装 wix 4.x。"
    }

    $wixExtensions = (& $wixExe extension list --global 2>&1 | Out-String)
    if ($wixExtensions -notmatch 'WixToolset\.UI\.wixext')
    {
        throw '缺少 WiX UI 扩展。运行：wix extension add --global WixToolset.UI.wixext/4.0.4'
    }

    # CPack 通过 PATH 或 %WIX% 找 wix：两个都准备好，避免依赖调用方终端的 PATH
    $wixDir = Split-Path -Parent $wixExe
    $env:WIX = $wixDir
    $env:PATH = "$wixDir;$env:PATH"
}

# ---- 4. cpack ----
$configFile = Join-Path $buildDir 'CPackConfig.cmake'
if (-not (Test-Path -LiteralPath $configFile))
{
    throw "找不到 $configFile：先运行 scripts\build.ps1 -Preset release 让 CMake 重新配置（cmake/Package.cmake 会生成它）"
}

$cpackExe = 'cpack'
$cmakeExe = if ($env:CMAKE_EXE) { $env:CMAKE_EXE } else { 'cmake' }
$cmakeCommand = Get-Command $cmakeExe -ErrorAction SilentlyContinue
if ($cmakeCommand)
{
    $candidate = Join-Path (Split-Path -Parent $cmakeCommand.Source) 'cpack.exe'
    if (Test-Path -LiteralPath $candidate)
    {
        $cpackExe = $candidate
    }
}

$generators = switch ($Format)
{
    'zip' { 'ZIP' }
    'msi' { 'WIX' }
    'both' { 'ZIP;WIX' }
}

if (Test-Path -LiteralPath $cpackOut)
{
    Remove-Item -LiteralPath $cpackOut -Recurse -Force
}

Write-Host "[package] running cpack -G $generators"
& $cpackExe --config $configFile -G $generators -B $cpackOut
if ($LASTEXITCODE -ne 0)
{
    throw "cpack 失败（退出码 $LASTEXITCODE）"
}

# ---- 5. 复制产物并校验 ----
$artifacts = @(Get-ChildItem -LiteralPath $cpackOut -File |
        Where-Object { $_.Extension -in '.zip', '.msi' })
if ($artifacts.Count -eq 0)
{
    throw "cpack 没有产出 zip/msi：$cpackOut"
}

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$copied = @()
foreach ($artifact in $artifacts)
{
    $destination = Join-Path $OutputDir $artifact.Name
    if (Test-Path -LiteralPath $destination)
    {
        Remove-Item -LiteralPath $destination -Force
    }
    Copy-Item -LiteralPath $artifact.FullName -Destination $destination
    $copied += Get-Item -LiteralPath $destination
}

# MSI 语义校验（两道都是只读断言、不改文件，放在算校验和之前，坏包不能进发布产物）：
# - Assert-MsiPerUserFlag：Word Count 里带「免提权安装」位；
# - Assert-MsiInstallerOptions：安装选项页、桌面快捷方式组件与卸载自定义动作真的编进了包。
$msiArtifact = $copied | Where-Object { $_.Extension -eq '.msi' } | Select-Object -First 1
if ($msiArtifact)
{
    Assert-MsiPerUserFlag -MsiPath $msiArtifact.FullName
    Assert-MsiInstallerOptions -MsiPath $msiArtifact.FullName

    # MSI 是独立产物，EXE 已签不代表 MSI 已签；语义校验完再签，签名不会改动 MSI 数据库。
    if (-not $NoSign -and -not [string]::IsNullOrWhiteSpace($env:MYDOCK_SIGN_THUMBPRINT))
    {
        & (Join-Path $PSScriptRoot 'sign.ps1') -Files @($msiArtifact.FullName)
    }
}

# ZIP 内容校验：必需的运行文件在、测试产物不在。只看文件存在不足以证明能运行
$zipArtifact = $copied | Where-Object { $_.Extension -eq '.zip' } | Select-Object -First 1
if ($zipArtifact)
{
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [System.IO.Compression.ZipFile]::OpenRead($zipArtifact.FullName)
    try
    {
        $entryNames = @($archive.Entries | ForEach-Object { $_.FullName -replace '\\', '/' })
        foreach ($needed in @('my_dock.exe', 'my_dock_widgets.exe', 'my_dock_wallpaper.exe', 'Qt6Core.dll',
                'platforms/qwindowsdcomp.dll', 'LICENSE', 'THIRD_PARTY_NOTICES.md'))
        {
            if (-not ($entryNames | Where-Object { $_ -like "*$needed" }))
            {
                throw "ZIP 缺少 $needed：$($zipArtifact.FullName)"
            }
        }
        foreach ($prefix in @('avcodec', 'avformat', 'avutil', 'swresample', 'swscale'))
        {
            if (-not ($entryNames | Where-Object { $_ -match "(^|/)$prefix-\d+\.dll$" }))
            {
                throw "ZIP 缺少 FFmpeg 动态库 $prefix-*.dll：$($zipArtifact.FullName)"
            }
        }
        $forbidden = @($entryNames | Where-Object {
                $_ -match '(^|/)(tst_.*\.exe|FakeWidgetHost\.exe|Qt6Test\.dll|my_dock_uninstall\.dll)$' })
        if ($forbidden.Count -gt 0)
        {
            throw "ZIP 混入测试产物：$($forbidden -join ', ')"
        }
    }
    finally
    {
        $archive.Dispose()
    }
}

# 发布用的校验和：下载页与镜像可以直接对照
$checksumLines = foreach ($artifact in $copied)
{
    $hash = (Get-FileHash -LiteralPath $artifact.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "{0}  {1}" -f $hash, $artifact.Name
}
$checksumFile = Join-Path $OutputDir 'SHA256SUMS.txt'
Set-Content -LiteralPath $checksumFile -Value $checksumLines -Encoding ascii

Write-Host '[package] artifacts:'
foreach ($artifact in $copied)
{
    Write-Host ("  {0,-44} {1,9:N1} MB" -f $artifact.Name, ($artifact.Length / 1MB))
}
Write-Host "  $checksumFile"
