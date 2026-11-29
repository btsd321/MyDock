#Requires -Version 5.1
<#
.SYNOPSIS
    用 clang-format 检查或修正 C++ 源码格式（只处理 C++ 文件）。

.DESCRIPTION
    文件清单固定取自 git ls-files 中的 *.cpp / *.hpp / *.h，绝不处理 Markdown、JSON、
    PowerShell 等其他文件：.clang-format 声明 Language: Cpp，clang-format 会把任何传入的
    文件当作 C++ 重排，Markdown 被它处理后标题、表格、代码块都会损坏。

    clang-format 的查找顺序：环境变量 CLANG_FORMAT_EXE → VS 自带 LLVM（VS_INSTALL_DIR）→ PATH。

.PARAMETER Fix
    就地改写文件；不加时只检查，有差异则以退出码 1 结束。

.EXAMPLE
    .\scripts\format.ps1          # 检查
    .\scripts\format.ps1 -Fix     # 修正
#>
[CmdletBinding()]
param(
    [switch]$Fix
)

$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'env.ps1') | Out-Null

$repoRoot = Split-Path -Parent $PSScriptRoot

$clangFormat = $env:CLANG_FORMAT_EXE
if (-not $clangFormat -and $env:VS_INSTALL_DIR)
{
    $candidate = Join-Path $env:VS_INSTALL_DIR 'VC\Tools\Llvm\x64\bin\clang-format.exe'
    if (Test-Path -LiteralPath $candidate) { $clangFormat = $candidate }
}
if (-not $clangFormat)
{
    $cmd = Get-Command clang-format -ErrorAction SilentlyContinue
    if ($cmd) { $clangFormat = $cmd.Source }
}
if (-not $clangFormat)
{
    throw 'clang-format not found (set CLANG_FORMAT_EXE or VS_INSTALL_DIR in .env)'
}

Push-Location $repoRoot
try
{
    # 只取 C++ 源码；新增文件需先 git add 才会进入清单
    $files = @(git ls-files -- '*.cpp' '*.hpp' '*.h')
    # git 失败时清单为空，若不检查退出码会被误判为「没有文件」而放行门禁
    if ($LASTEXITCODE -ne 0) { throw "git ls-files failed with exit code $LASTEXITCODE" }
    if ($files.Count -eq 0)
    {
        Write-Host '[format] no C++ files'
        return
    }

    if ($Fix)
    {
        & $clangFormat -i --style=file $files
        if ($LASTEXITCODE -ne 0) { throw "clang-format failed with exit code $LASTEXITCODE" }
        Write-Host "[format] formatted $($files.Count) file(s)"
        return
    }

    $dirty = @()
    foreach ($file in $files)
    {
        $output = & $clangFormat --dry-run --Werror --style=file $file 2>&1 | Out-String
        if ($LASTEXITCODE -eq 0) { continue }
        # 只有 -Wclang-format-violations 才是格式差异；其他非零退出（参数不支持、
        # .clang-format 损坏、文件不可读）是工具错误，直接报出诊断信息
        if ($output -match 'clang-format-violations')
        {
            $dirty += $file
        }
        else
        {
            throw "clang-format error on ${file} (exit $LASTEXITCODE):`n$output"
        }
    }
    if ($dirty.Count -gt 0)
    {
        $dirty | ForEach-Object { Write-Host "[format] needs formatting: $_" }
        Write-Host '[format] run .\scripts\format.ps1 -Fix'
        exit 1
    }
    Write-Host "[format] ok: $($files.Count) file(s)"
}
finally
{
    Pop-Location
}
