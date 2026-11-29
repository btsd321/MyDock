#Requires -Version 5.1
<#
.SYNOPSIS
    生成或校验 src/launcher/PinyinTableData.inc（汉字拼音首字母表）。

.DESCRIPTION
    数据来源是 Unicode 官方 Unihan 数据库的 kMandarin 字段：取 GB2312 覆盖的 6763 个
    汉字，每个字保留主读音的**首字母**（「微」→ w）。生成结果是 PinyinTableData.inc，
    被 src/launcher/PinyinTable.cpp 直接 #include。

    校验模式（-Check）不比较排版，只比较「码位序列 + 首字母序列」：排版由 clang-format
    决定，数据才是契约。CI 用它防止「表被人手改过、生成脚本却再也复现不出来」。

.PARAMETER UnihanZip
    Unihan.zip 的本地路径。省略时按 -Version 从 unicode.org 下载到临时目录。

.PARAMETER Version
    Unihan 版本，例如 16.0.0；默认 latest。只有需要下载时才有意义。

.PARAMETER OutFile
    生成输出路径，默认 src/launcher/PinyinTableData.inc。

.PARAMETER Check
    校验模式：重新生成并与仓库里的文件逐项比较，不一致时以退出码 1 结束。

.EXAMPLE
    .\scripts\gen-pinyin-table.ps1
    .\scripts\gen-pinyin-table.ps1 -Check
#>
[CmdletBinding()]
param(
    [string]$UnihanZip = '',
    [string]$Version = 'latest',
    [string]$OutFile = '',
    [switch]$Check
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutFile)
{
    $OutFile = Join-Path $repoRoot 'src/launcher/PinyinTableData.inc'
}

# ---- 1. 取得 Unihan_Readings.txt ----
Add-Type -AssemblyName System.IO.Compression.FileSystem | Out-Null
if (-not $UnihanZip)
{
    $UnihanZip = Join-Path ([System.IO.Path]::GetTempPath()) "Unihan-$Version.zip"
    if (-not (Test-Path -LiteralPath $UnihanZip))
    {
        $url = "https://www.unicode.org/Public/UCD/$Version/ucd/Unihan.zip"
        Write-Host "[pinyin] downloading $url"
        Invoke-WebRequest -Uri $url -OutFile $UnihanZip -UseBasicParsing
    }
}
if (-not (Test-Path -LiteralPath $UnihanZip))
{
    throw "Unihan.zip not found: $UnihanZip"
}

$zip = [System.IO.Compression.ZipFile]::OpenRead($UnihanZip)
try
{
    $entry = $zip.Entries | Where-Object { $_.Name -eq 'Unihan_Readings.txt' } | Select-Object -First 1
    if (-not $entry)
    {
        throw 'Unihan_Readings.txt not found inside the archive'
    }
    $reader = New-Object System.IO.StreamReader($entry.Open(), [System.Text.Encoding]::UTF8)
    try
    {
        $readings = $reader.ReadToEnd()
    }
    finally
    {
        $reader.Dispose()
    }
}
finally
{
    $zip.Dispose()
}

# ---- 2. kMandarin → 首字母 ----
# Unihan 的读音带声调（YĪ / LǙ / MÓU），先按表把带调字母还原成基本字母
$accentMap = @{
    'ā' = 'a'; 'á' = 'a'; 'ǎ' = 'a'; 'à' = 'a'
    'ē' = 'e'; 'é' = 'e'; 'ě' = 'e'; 'è' = 'e'; 'ê' = 'e'
    'ī' = 'i'; 'í' = 'i'; 'ǐ' = 'i'; 'ì' = 'i'
    'ō' = 'o'; 'ó' = 'o'; 'ǒ' = 'o'; 'ò' = 'o'
    'ū' = 'u'; 'ú' = 'u'; 'ǔ' = 'u'; 'ù' = 'u'
    'ǖ' = 'v'; 'ǘ' = 'v'; 'ǚ' = 'v'; 'ǜ' = 'v'; 'ü' = 'v'
    'ń' = 'n'; 'ň' = 'n'; 'ǹ' = 'n'
    'ḿ' = 'm'
}

$initials = @{}
$linePattern = [regex]'^U\+([0-9A-Fa-f]+)\tkMandarin\t(.+)$'
foreach ($line in $readings -split "`n")
{
    $match = $linePattern.Match($line.TrimEnd("`r"))
    if (-not $match.Success)
    {
        continue
    }
    $codePoint = [Convert]::ToInt32($match.Groups[1].Value, 16)
    # 多音字可能有多个读音（空格分隔），只取主读音
    $reading = ($match.Groups[2].Value -split '\s+')[0].ToLowerInvariant()
    $base = ''
    foreach ($ch in $reading.ToCharArray())
    {
        $text = [string]$ch
        if ($accentMap.ContainsKey($text))
        {
            $text = $accentMap[$text]
        }
        if ($text -match '^[a-z]$')
        {
            $base += $text
        }
    }
    if ($base.Length -eq 0)
    {
        continue
    }
    if (-not $initials.ContainsKey($codePoint))
    {
        $initials[$codePoint] = $base.Substring(0, 1)
    }
}

# ---- 3. GB2312 汉字码位（一级 B0A1–D7F9，二级 D8A1–F7FE）----
$gb2312 = [System.Text.Encoding]::GetEncoding(936)
$hanzi = New-Object System.Collections.Generic.List[int]
$ranges = @(@(0xB0, 0xD7), @(0xD8, 0xF7))
foreach ($range in $ranges)
{
    for ($lead = $range[0]; $lead -le $range[1]; $lead++)
    {
        for ($trail = 0xA1; $trail -le 0xFE; $trail++)
        {
            $bytes = [byte[]]@($lead, $trail)
            $decoded = $gb2312.GetString($bytes)
            if ($decoded.Length -ne 1)
            {
                continue
            }
            $codePoint = [int][char]$decoded[0]
            if ($codePoint -lt 0x4E00 -or $codePoint -gt 0x9FFF)
            {
                continue
            }
            $hanzi.Add($codePoint)
        }
    }
}
$hanzi.Sort()

# ---- 4. 求交：只保留有 Unihan 主读音的字 ----
$points = New-Object System.Collections.Generic.List[int]
$letters = New-Object System.Collections.Generic.List[string]
foreach ($point in $hanzi)
{
    if ($initials.ContainsKey($point))
    {
        $points.Add($point)
        $letters.Add($initials[$point])
    }
}

if ($points.Count -ne 6763)
{
    Write-Warning "[pinyin] expected 6763 hanzi with kMandarin, got $($points.Count)"
}

# ---- 5. 输出 / 校验 ----
function Format-Table([System.Collections.Generic.List[int]]$codePoints,
                      [System.Collections.Generic.List[string]]$initialLetters)
{
    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add('constexpr std::array kPinyinHanzi = {')
    for ($i = 0; $i -lt $codePoints.Count; $i += 8)
    {
        $chunk = @()
        for ($j = $i; $j -lt [Math]::Min($i + 8, $codePoints.Count); $j++)
        {
            $chunk += ("u'\\u{0:X4}'" -f $codePoints[$j])
        }
        $lines.Add('    ' + ($chunk -join ', ') + ',')
    }
    $lines.Add('};')
    $lines.Add('')
    $lines.Add('constexpr std::array kPinyinInitials = {')
    for ($i = 0; $i -lt $initialLetters.Count; $i += 16)
    {
        $chunk = @()
        for ($j = $i; $j -lt [Math]::Min($i + 16, $initialLetters.Count); $j++)
        {
            $chunk += ("'{0}'" -f $initialLetters[$j])
        }
        $lines.Add('    ' + ($chunk -join ', ') + ',')
    }
    $lines.Add('};')
    return $lines
}

function Get-Tokens([string]$text)
{
    $codes = [regex]::Matches($text, "u'\\u([0-9A-Fa-f]{4})'") | ForEach-Object { $_.Groups[1].Value.ToUpperInvariant() }
    $letters = [regex]::Matches($text, "'([a-z])'") | ForEach-Object { $_.Groups[1].Value }
    return @{ Codes = $codes; Letters = $letters }
}

if ($Check)
{
    if (-not (Test-Path -LiteralPath $OutFile))
    {
        throw "table not found: $OutFile"
    }
    $existing = Get-Tokens ([System.IO.File]::ReadAllText($OutFile))
    $issues = New-Object System.Collections.Generic.List[string]
    if ($existing.Codes.Count -ne $points.Count)
    {
        $issues.Add("码位数量不一致：仓库 $($existing.Codes.Count) / 生成 $($points.Count)")
    }
    else
    {
        for ($i = 0; $i -lt $points.Count; $i++)
        {
            $expected = '{0:X4}' -f $points[$i]
            if ($existing.Codes[$i] -ne $expected)
            {
                $issues.Add("第 $i 项码位不一致：仓库 $($existing.Codes[$i]) / 生成 $expected")
                break
            }
        }
    }
    if ($existing.Letters.Count -ne $letters.Count)
    {
        $issues.Add("首字母数量不一致：仓库 $($existing.Letters.Count) / 生成 $($letters.Count)")
    }
    else
    {
        for ($i = 0; $i -lt $letters.Count; $i++)
        {
            if ($existing.Letters[$i] -ne $letters[$i])
            {
                $issues.Add("第 $i 项首字母不一致：仓库 $($existing.Letters[$i]) / 生成 $($letters[$i])")
                break
            }
        }
    }
    if ($issues.Count -gt 0)
    {
        $issues | ForEach-Object { Write-Host "[pinyin] $_" }
        Write-Host '[pinyin] table is out of date: run .\scripts\gen-pinyin-table.ps1'
        exit 1
    }
    Write-Host "[pinyin] ok: $($points.Count) hanzi match the generated table"
    return
}

$header = @(
    '// 本文件由 scripts/gen-pinyin-table.ps1 生成，请勿手工修改。',
    '// 数据来源：Unicode Character Database (Unihan) 的 kMandarin 字段，取 GB2312 全部汉字的主读音首字母；',
    '// 许可与登记见 THIRD_PARTY_NOTICES.md；CI 用 gen-pinyin-table.ps1 -Check 校验内容。',
    ''
)
$body = Format-Table $points $letters
$all = @($header) + @($body)
$newline = "`r`n"
[System.IO.File]::WriteAllText($OutFile, (($all -join $newline) + $newline),
    (New-Object System.Text.UTF8Encoding($false)))
Write-Host "[pinyin] wrote $OutFile ($($points.Count) hanzi)"
