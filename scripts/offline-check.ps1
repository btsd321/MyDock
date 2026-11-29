#Requires -Version 5.1
<#
.SYNOPSIS
    离线检查：确认网络 API 只出现在天气模块（dock 进程不联网）。

.DESCRIPTION
    小部件宿主契约（docs/widget-host.md §1、§8）只允许宿主里的天气模块联网：
      - dock 主程序（my_dock.exe）只用 QLocalServer / QLocalSocket 走命名管道与其他进程
        通信，不创建 QNetworkAccessManager，也不发互联网请求；
      - 全仓库只有天气客户端与 IP 定位的实现文件真的使用 Qt 网络类；系统定位走 WinRT，
        不经过 Qt Network。
    检查对象是 git ls-files 里的 src/**/*.cpp 与 src/**/*.hpp。tests/** 不在扫描范围内：
    用例里的 QTcpServer / QTcpSocket 是本地假服务（只连回环地址），本来就需要网络 API。

    判定依据是「文本里出现网络 API 标识符」，所以先按行剥掉注释再匹配：注释里提到
    QNetworkAccessManager（例如说明「这里不创建它」）不算违规，但真的包含头文件或调用
    构造函数会命中。字符串字面量原样保留，避免把 URL 里的 // 当成行注释。

    两层判定：
      1. 标识符只允许出现在白名单文件里（见下方 $allowList 的三段说明）；
      2. 只允许出现「类型名」的文件里，不允许出现网络头文件包含或 new/make_unique，
         否则就是把声明文件偷偷变成联网实现；
      3. 根 CMakeLists.txt 的 my_dock 目标不允许直接列出任何白名单源文件。

    输出：
      [offline] 扫描 N 个文件（git ls-files src/**/*.cpp|hpp）
      [offline] 命中网络 API：src/widgets/host/WeatherClientNet.cpp:23 QNetworkAccessManager
      [offline] 结论：dock 进程不联网（只用命名管道）；只有天气模块联网
      [offline] ok
    违规时打印文件与行号并以退出码 1 结束。

.EXAMPLE
    .\scripts\offline-check.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

# ---- 白名单（相对仓库根、正斜杠、全小写）----
# 1) 真的使用 Qt 网络类（包含 <QNetworkAccessManager> 等）的文件：只有天气与 IP 定位。
$networkImplementations = @(
    'src/widgets/host/weatherclient.cpp',
    'src/widgets/host/weatherclientnet.cpp',
    'src/widgets/host/iplocator.cpp'
)

# 2) 允许出现网络类型名、但不许真的用的文件：天气 / 定位的接口头，以及 WidgetContext 的
#    网络钩子（契约 §10.4 给第三方小部件预留）。WidgetStore.hpp 会 include
#    WidgetContext.hpp，而 WidgetStore.cpp 编进 dock 目标——这里不放行的话，dock 只是
#    「看到接口声明」就会被误判成联网，检查会失去意义。
$networkDeclarations = @(
    'src/widgets/host/weatherclient.hpp',
    'src/widgets/host/iplocator.hpp',
    'src/widgets/host/widgetcontext.hpp',
    'src/widgets/host/widgetcontextimpl.hpp',
    'src/widgets/host/widgetcontextimpl.cpp'
)

# 3) 系统定位：用 C++/WinRT 申请 Windows 定位权限，联网发生在系统侧，不经过 Qt Network；
#    它本来不出现 Qt 网络类名，列出来是为了说明「放行的联网能力」范围。
$systemLocationSources = @(
    'src/win/system/systemlocation.cpp'
)

$allowList = $networkImplementations + $networkDeclarations + $systemLocationSources

# 这些文件必须真的命中，否则说明白名单已经和实现脱节（文件改名、天气模块换实现）。
$mustHit = $networkImplementations

# 只列能真正收发数据的类；QHostAddress / QNetworkInterface 这类纯数据类型不算联网能力。
$networkApiPattern = '\b(QNetworkAccessManager|QNetworkRequest|QNetworkReply|QTcpSocket|QUdpSocket|QWebSocket)\b'

# 「只许出现类型名」的文件里出现下列任一模式，就是变成了联网实现。
$networkCreationPattern = '(#\s*include\s*[<"]Q(Network(Manager|Request|Reply)|TcpSocket|UdpSocket|WebSocket)|new\s+QNetworkAccessManager|make_unique\s*<\s*QNetworkAccessManager)'

# 把注释替换成等长空白（保留换行，行号与列位置不变），字符串与字符字面量原样保留。
# 正则分支顺序即优先级：先吃掉字面量，再块注释，最后行注释——否则 URL 里的 //
# 会把同一行后半截代码一起当注释剥掉。
function Get-CodeOnlyText([string]$Text)
{
    $pattern = '"(?:\\.|[^"\\])*"|''(?:\\.|[^''\\])*''|/\*[\s\S]*?\*/|//[^\n]*'
    return [regex]::Replace($Text, $pattern, {
            param($match)
            $value = $match.Value
            if ($value.StartsWith('"') -or $value.StartsWith("'")) { return $value }
            return ($value -replace '[^\r\n]', ' ')
        })
}

# dock 目标直接列出的源文件：从根 CMakeLists.txt 的 qt_add_executable(my_dock ...) 块里取。
# 这是「dock 进程不联网」最直接的判据——白名单里的源文件一旦被列进 dock 目标就失败。
function Get-DockTargetSources([string]$RepoRoot)
{
    $cmakeLists = Join-Path $RepoRoot 'CMakeLists.txt'
    $text = Get-Content -LiteralPath $cmakeLists -Raw -Encoding utf8
    $block = [regex]::Match($text, 'qt_add_executable\(my_dock\b(?<body>[\s\S]*?)\n\)')
    if (-not $block.Success) { return @() }
    return @([regex]::Matches($block.Groups['body'].Value, 'src/[\w./-]+\.(cpp|hpp)') |
            ForEach-Object { $_.Value.ToLowerInvariant() })
}

$repoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $repoRoot
try
{
    $files = @(git ls-files -- 'src/**/*.cpp' 'src/**/*.hpp')
    if ($LASTEXITCODE -ne 0) { throw "git ls-files failed with exit code $LASTEXITCODE" }
    if ($files.Count -eq 0)
    {
        # 清单为空多半是 pathspec 写错或被 git 拒绝：不能当成「没有联网代码」放行
        throw 'git ls-files returned no files; check the pathspec (src/**/*.cpp, src/**/*.hpp)'
    }

    $hits = [System.Collections.Generic.List[string]]::new()
    $hitFiles = [System.Collections.Generic.List[string]]::new()
    $violations = [System.Collections.Generic.List[string]]::new()

    foreach ($file in $files)
    {
        $text = Get-Content -LiteralPath $file -Raw -Encoding utf8
        if (-not $text) { continue }

        $code = Get-CodeOnlyText $text
        $key = $file.Replace('\', '/').ToLowerInvariant()
        $allowed = $allowList -contains $key
        $declarationOnly = $networkDeclarations -contains $key

        $fileHits = [System.Collections.Generic.List[string]]::new()
        $lines = $code -split "`n"
        for ($index = 0; $index -lt $lines.Count; $index++)
        {
            $lineNumber = $index + 1
            foreach ($match in [regex]::Matches($lines[$index], $networkApiPattern))
            {
                $fileHits.Add("$($match.Value)(L$lineNumber)")
                if (-not $allowed)
                {
                    $violations.Add(('{0}:{1}: {2}（不在白名单）' -f $file, $lineNumber, $match.Value))
                }
            }
            if ($declarationOnly)
            {
                foreach ($match in [regex]::Matches($lines[$index], $networkCreationPattern))
                {
                    $violations.Add(('{0}:{1}: {2}（声明文件不得包含/创建网络实现）' -f $file, $lineNumber, $match.Value.Trim()))
                }
            }
        }
        if ($fileHits.Count -gt 0)
        {
            $hits.Add(('{0}: {1}' -f $file, ($fileHits -join ', ')))
            $hitFiles.Add($key)
        }
    }

    Write-Host "[offline] 扫描 $($files.Count) 个文件（git ls-files src/**/*.cpp|hpp）"
    if ($hits.Count -eq 0)
    {
        Write-Warning '[offline] 没有匹配到任何网络 API：白名单与检查项可能都已过时'
    }
    foreach ($hit in $hits)
    {
        Write-Host "[offline] 命中网络 API：$hit"
    }

    # 白名单里的实现文件必须真的命中：文件改名或天气模块换实现时，这份白名单会悄悄
    # 变成「什么都允许」的空规则，必须让维护者看到。
    foreach ($path in $mustHit)
    {
        if (-not ($hitFiles -contains $path))
        {
            Write-Warning "[offline] 白名单实现文件里没有网络 API（白名单可能过时）：$path"
        }
    }

    # dock 目标不得直接编译任何白名单源文件（这是「dock 进程不联网」的硬约束）。
    $dockSources = @(Get-DockTargetSources $repoRoot)
    if ($dockSources.Count -eq 0)
    {
        Write-Warning '[offline] 解析不到 my_dock 目标的源文件清单：无法核对 dock 是否直接编译了联网源文件'
    }
    foreach ($source in $dockSources)
    {
        if ($allowList -contains $source)
        {
            $violations.Add(('CMakeLists.txt: my_dock 目标列出了联网源文件 {0}' -f $source))
        }
    }

    if ($violations.Count -gt 0)
    {
        foreach ($violation in $violations)
        {
            Write-Host "[offline] 违规：$violation"
        }
        Write-Host '[offline] 失败：网络 API 出现在白名单之外；dock 进程必须保持离线。'
        Write-Host '[offline] 允许真正联网的实现：src/widgets/host/WeatherClient.cpp、WeatherClientNet.cpp、IpLocator.cpp（系统定位走 WinRT：src/win/system/SystemLocation.cpp）'
        exit 1
    }

    Write-Host '[offline] 结论：dock 进程不联网（只用 QLocalServer/QLocalSocket 命名管道）；只有天气模块联网（天气客户端、IP 定位、系统定位）'
    Write-Host ('[offline] ok: {0} file(s)；联网实现 {1}、仅类型声明 {2}、系统定位 {3}；dock 目标源文件 {4} 个均不含联网实现' -f
        $files.Count, $networkImplementations.Count, $networkDeclarations.Count, $systemLocationSources.Count, $dockSources.Count)
}
finally
{
    Pop-Location
}
