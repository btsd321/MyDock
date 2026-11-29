#Requires -Version 5.1
<#
.SYNOPSIS
    Run clang-tidy against my_dock using an MSVC-compatible compile database.

.DESCRIPTION
    CMake 为 Ninja + MSVC 生成的 compile_commands.json 使用 cl.exe 风格参数
    （/Zc:__cplusplus、/external:W0、/utf-8 等），clang-tidy 无法直接消费。
    本脚本先把这些参数转换成 clang 形式，在 build/<preset>/tidy/ 下重建数据库，
    再对 src/ 与 tests/ 下的源文件运行 .clang-tidy 规则。

.PARAMETER Preset
    debug 或 release（默认 debug），需先执行 scripts/build.ps1 生成 compile_commands.json。

.PARAMETER Files
    可选，只分析指定的文件；缺省扫描 src/ 与 tests/ 下的全部 .cpp。

.EXAMPLE
    .\scripts\clang-tidy.ps1
    .\scripts\clang-tidy.ps1 -Preset release

.NOTES
    已知限制（2026-11-21 实测，LLVM 22.1.3 + MSVC 14.52）：
    clang-tidy 以 MSVC 兼容模式解析时读不进当前 MSVC 的 STL 头
    （<algorithm> / <atomic> / <memory> / <optional> 里的模板声明解析失败），
    Qt 的 qcompilerdetection.h 也会因为 __cplusplus 取值再报一次错。
    此时脚本按「解析环境不可用」直接失败，**不输出任何检查结论**——
    错误恢复模式下给出的结论是假阳性（实测把「下一行就在用」的局部变量报成未使用、
    把内容不同的 if/else 报成分支相同）。
    要恢复可用的静态检查，任选其一：
      1. 换用与本机 MSVC 工具集匹配的 LLVM/clang-tidy 版本；
      2. 在 CI 上用 clang-cl + 对应的 MSVC STL 版本（保留 /Zc:__cplusplus）。
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')]
    [string]$Preset = 'debug',
    [string[]]$Files
)

$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'env.ps1')

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot "build/$Preset"
$dbPath = Join-Path $buildDir 'compile_commands.json'

if (-not (Test-Path -LiteralPath $dbPath))
{
    throw "compile_commands.json not found under $buildDir; run scripts/build.ps1 first"
}

$clangTidy = (Get-Command clang-tidy -ErrorAction SilentlyContinue).Source
if (-not $clangTidy)
{
    throw 'clang-tidy not found in PATH (install LLVM or run: pip install clang-tidy)'
}

# ---- 1. 重建 clang 可消费的编译数据库 ----
$tidyDir = Join-Path $buildDir 'tidy'
New-Item -ItemType Directory -Force -Path $tidyDir | Out-Null

$database = Get-Content -LiteralPath $dbPath -Raw | ConvertFrom-Json
$sanitized = foreach ($entry in $database)
{
    # CMake 的命令串形如 "cl.exe" /nologo /TP -D...；先去掉带引号的编译器路径，
    # 再还原 MSVC 写出的转义引号（-DQT_TESTCASE_BUILDDIR=\"...\"），最后按空白切分。
    $commandLine = $entry.command
    if ($commandLine.StartsWith('"'))
    {
        $closingQuote = $commandLine.IndexOf('"', 1)
        if ($closingQuote -gt 0) { $commandLine = $commandLine.Substring($closingQuote + 1) }
    }

    $commandLine = $commandLine.Replace('\"', '"')
    $tokens = $commandLine -split '\s+' | Where-Object { $_ -ne '' }

    $cleaned = @()
    foreach ($token in $tokens)
    {
        if ($token -match '^[-/]Zc:') { $cleaned += $token; continue }
        if ($token -match '^-external:I(.*)$') { $cleaned += "-I$($Matches[1])"; continue }
        if ($token -match '^/I(.*)$')          { $cleaned += "-I$($Matches[1])"; continue }
        if ($token -match '^/D(.*)$')          { $cleaned += "-D$($Matches[1])"; continue }
        if ($token -match '^-std:(.*)$')       { $cleaned += "-std=$($Matches[1])"; continue }
        # /Zc:__cplusplus 必须保留：clang-tidy 以 MSVC 兼容模式解析时，少了它 Qt 的
        # qcompilerdetection.h 会直接判「不是 C++17 编译器」并中断解析，后续检查
        # （未使用变量、分支相同等）全部在错误恢复状态下产生假阳性
        if ($token -match '^[-/](nologo|TP|c|W[0-9]+|WX|permissive-|utf-8|external:[^\s]*|FS|Od|Ob[0-9]|Zi|MDd?|EHsc|RTC[0-9]|Fd[^\s]*|Fo[^\s]*)$')
        {
            continue
        }
        $cleaned += $token
    }

    [pscustomobject]@{
        directory = $entry.directory
        file      = $entry.file
        arguments = @($cleaned)
    }
}

$sanitized | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $tidyDir 'compile_commands.json') -Encoding UTF8

# ---- 2. 选择分析目标 ----
if (-not $Files)
{
    $Files = Get-ChildItem -Path (Join-Path $repoRoot 'src'), (Join-Path $repoRoot 'tests') `
        -Recurse -Include '*.cpp' | ForEach-Object { $_.FullName }
}

Write-Host "[tidy] preset=$Preset files=$($Files.Count)"
# clang-tidy 把诊断写到 stderr，而本脚本开头设了 $ErrorActionPreference = 'Stop'：
# Windows PowerShell 5.1 会把合并进来的 stderr 当成 NativeCommandError 直接终止脚本，
# 下面的分类判定就永远跑不到。这里临时放宽为 Continue，并在 finally 里还原。
# 输出用 Write-Output 转发（不是 Write-Host），保证 `.\scripts\clang-tidy.ps1 > log.txt` 能重定向。
$previousPreference = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try
{
    $output = & $clangTidy -p $tidyDir @Files 2>&1
    $exitCode = $LASTEXITCODE
}
finally
{
    $ErrorActionPreference = $previousPreference
}
$output | ForEach-Object { Write-Output $_ }

# 解析失败的判定必须排在「有问题」之前：clang-tidy 在解析失败后会进入错误恢复模式，
# 此时它给出的 bugprone-* 结论并不可信（2026-11-21 实测：Qt 的 __cplusplus 检查失败后，
# 它把「下一行就在用」的局部变量报成未使用、把内容不同的 if/else 报成分支相同）。
# 分类按**诊断路径的来源**做，而不是按「有没有本仓库路径」：
#   - 头文件侧（MSVC STL / Qt / LLVM）出现 clang-diagnostic-error → 解析环境不可用；
#   - 此时本仓库文件里的同类诊断是**连带错误**（例如 unknown type name 'QWidget'），
#     不能当成真实代码缺陷报出来；
#   - 只有在没有头文件侧错误时，本仓库文件里的 clang-diagnostic-error 才是真缺陷。
$parseErrors = @($output | Select-String -Pattern 'clang-diagnostic-error')
$repoRootPattern = [regex]::Escape($repoRoot)
$buildRootPattern = [regex]::Escape((Join-Path $repoRoot 'build'))
$projectErrors = @(
    $parseErrors | Where-Object {
        $_.Line -match $repoRootPattern -and $_.Line -notmatch $buildRootPattern
    }
)
$hostErrors = @(
    $parseErrors | Where-Object {
        $_.Line -notmatch $repoRootPattern -or $_.Line -match $buildRootPattern
    }
)
if ($hostErrors.Count -gt 0)
{
    $message = ("clang-tidy 无法解析本工程的编译环境：$($hostErrors.Count) 条 clang-diagnostic-error " +
        "落在 MSVC STL / Qt / LLVM 头文件里（例如 qcompilerdetection.h 的 __cplusplus 检查、" +
        "MSVC <algorithm> / <atomic> / <optional> 的模板声明）。" +
        "这是 clang-tidy 与当前 MSVC 工具集（14.52）的兼容问题，不是代码缺陷；" +
        "本次不产出任何结论。修法见脚本头部「已知限制」。")
    if ($projectErrors.Count -gt 0)
    {
        $message += ("`n另有 $($projectErrors.Count) 条落在本仓库文件里，属同一轮解析失败的连带错误" +
            "（不作为代码缺陷判定）：`n" + (($projectErrors | ForEach-Object { $_.Line }) -join "`n"))
    }
    throw $message
}
if ($projectErrors.Count -gt 0)
{
    throw ("clang-tidy 解析失败：$($projectErrors.Count) 条 clang-diagnostic-error 落在本仓库源码中，" +
        "属真实代码缺陷，先修代码再看静态检查结论：`n" +
        (($projectErrors | ForEach-Object { $_.Line }) -join "`n"))
}
if ($exitCode -ne 0)
{
    throw "clang-tidy reported issues (exit code $exitCode)"
}

Write-Host '[tidy] no issues'
