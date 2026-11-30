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
    Unihan.zip 的本地路径。省略时按 -Version 下载到 $env:RUNNER_TEMP（CI）或系统临时目录。

.PARAMETER Version
    Unihan 版本：latest（默认）或具体版本号如 16.0.0。URL 规则不同：
    latest → Public/UCD/latest/ucd/Unihan.zip；具体版本 → Public/<version>/ucd/Unihan.zip。

.PARAMETER OutFile
    生成输出路径，默认 src/launcher/PinyinTableData.inc。

.PARAMETER UnihanSha256
Unihan.zip 的 SHA-256（64 位十六进制，大小写均可）。给定后先校验归档再读数据：
CI 用它把「表格是从哪份归档生成的」变成可验证的事实。省略时不校验（本地随手生成用）。

.PARAMETER Check
    校验模式：重新生成并与仓库里的文件逐项比较，不一致时以退出码 1 结束。

.EXAMPLE
    .\scripts\gen-pinyin-table.ps1
    .\scripts\gen-pinyin-table.ps1 -Check
    .\scripts\gen-pinyin-table.ps1 -Version 16.0.0 -Check
#>
[CmdletBinding()]
param(
    [string]$UnihanZip = '',
    [string]$Version = 'latest',
    [string]$OutFile = '',
    # Unihan 归档的 SHA-256（64 位十六进制，大小写均可）。给了就校验归档，防止上游悄悄更新让 -Check 误报。
    # 显式传了空串或长度不对时直接报错：CI 里的锁一旦失效要吵出来，而不是静默跳过校验
    [ValidateScript({ if ($_ -eq '' -or $_ -match '^[0-9A-Fa-f]{64}$') { $true } else { throw 'UnihanSha256 必须是 64 位十六进制字符串' } })]
    [string]$UnihanSha256 = "",
    [switch]$Check
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutFile)
{
    $OutFile = Join-Path $repoRoot 'src/launcher/PinyinTableData.inc'
}

# GB2312（936）不是 .NET Core 的默认编码集：PowerShell 7 上必须显式注册代码页提供程序，
# 否则 GetEncoding(936) 直接抛异常。Windows PowerShell 5.1 没有这个类型，故按版本分支。
if ($PSVersionTable.PSEdition -eq 'Core')
{
    [System.Text.Encoding]::RegisterProvider([System.Text.CodePagesEncodingProvider]::Instance)
}

# ---- 1. 取得 Unihan_Readings.txt ----
Add-Type -AssemblyName System.IO.Compression.FileSystem | Out-Null
if (-not $UnihanZip)
{
    $cacheRoot = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [System.IO.Path]::GetTempPath() }
    $UnihanZip = Join-Path $cacheRoot "Unihan-$Version.zip"
    if (-not (Test-Path -LiteralPath $UnihanZip))
    {
        # 版本化归档不在 Public/UCD/<version> 下：只有 latest 是别名，具体版本是 Public/<version>/ucd
        $url = if ($Version -eq 'latest')
        {
            'https://www.unicode.org/Public/UCD/latest/ucd/Unihan.zip'
        }
        else
        {
            "https://www.unicode.org/Public/$Version/ucd/Unihan.zip"
        }
        Write-Host "[pinyin] downloading $url"
        # 先下到临时名再改名：中断的下载不会被后续运行当成有效缓存
        $partial = "$UnihanZip.partial"
        Invoke-WebRequest -Uri $url -OutFile $partial -UseBasicParsing
        Move-Item -LiteralPath $partial -Destination $UnihanZip -Force
    }
}
if (-not (Test-Path -LiteralPath $UnihanZip))
{
    throw "Unihan.zip not found: $UnihanZip"
}
if ($UnihanSha256)
{
    # 锁定的哈希是「这份数据是从哪个归档生成的」的一部分：上游更新后哈希会变，
    # 这时要么用新归档重新生成表格，要么把新哈希写进 CI 的调用参数
    $actual = (Get-FileHash -LiteralPath $UnihanZip -Algorithm SHA256).Hash
    if ($actual -ne $UnihanSha256.ToUpperInvariant())
    {
        throw ("Unihan 归档的 SHA-256 与锁定值不一致：$actual（期望 $($UnihanSha256.ToUpperInvariant())），归档：$UnihanZip。" +
               '本地通常是缓存的归档过期：删掉它（或用 -UnihanZip 指向正确的文件）后重试。' +
               'CI 的锁定值在 .github/workflows/pinyin-table.yml 的 UNIHAN_SHA256；' +
               '换版本时先更新哈希，若 kMandarin 数据也变了还要重新生成表格（.\\scripts\\gen-pinyin-table.ps1）')
    }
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

# 数量不对说明数据源或解析规则变了：直接失败，不要写出一张会被 static_assert 拒绝的表
if ($points.Count -ne 6763)
{
    throw "[pinyin] expected 6763 hanzi with kMandarin, got $($points.Count)"
}

<#
.SYNOPSIS
    把码位与首字母列表渲染成 C++ 源文本。
.PARAMETER CodePoints
    升序码位列表。
.PARAMETER InitialLetters
    与码位一一对应的拼音首字母。
.OUTPUTS
    预格式化好的 C++ 源码行（含两张表的注释与定义）。
#>
function Format-PinyinTableSource(
    [System.Collections.Generic.List[int]]$CodePoints,
    [System.Collections.Generic.List[string]]$InitialLetters)
{
    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add('/// 表中汉字码位，按码位升序排列，与 kPinyinInitials 下标一一对应。')
    $lines.Add('constexpr std::array kPinyinHanzi = {')
    for ($i = 0; $i -lt $CodePoints.Count; $i += 8)
    {
        $chunk = @()
        for ($j = $i; $j -lt [Math]::Min($i + 8, $CodePoints.Count); $j++)
        {
            $chunk += ("u'\u{0:X4}'" -f $CodePoints[$j])
        }
        $lines.Add('    ' + ($chunk -join ', ') + ',')
    }
    $lines.Add('};')
    $lines.Add('')
    $lines.Add('/// 每个汉字的拼音首字母（小写 a–z），下标与 kPinyinHanzi 对齐。')
    $lines.Add('constexpr std::array kPinyinInitials = {')
    for ($i = 0; $i -lt $InitialLetters.Count; $i += 16)
    {
        $chunk = @()
        for ($j = $i; $j -lt [Math]::Min($i + 16, $InitialLetters.Count); $j++)
        {
            $chunk += ("'{0}'" -f $InitialLetters[$j])
        }
        $lines.Add('    ' + ($chunk -join ', ') + ',')
    }
    $lines.Add('};')
    return $lines
}

<#
.SYNOPSIS
    从已有 .inc 文本里取出「码位序列 + 首字母序列」。
.PARAMETER Text
    .inc 文件全文。
.OUTPUTS
    哈希表：Codes 是四位大写十六进制码位串，Letters 是小写首字母；排版被忽略。
#>
function Get-PinyinTableTokens([string]$Text)
{
    $codes = [regex]::Matches($Text, "u'\\u([0-9A-Fa-f]{4})'") |
        ForEach-Object { $_.Groups[1].Value.ToUpperInvariant() }
    $letters = [regex]::Matches($Text, "'([a-z])'") | ForEach-Object { $_.Groups[1].Value }
    return @{ Codes = $codes; Letters = $letters }
}

if ($Check)
{
    if (-not (Test-Path -LiteralPath $OutFile))
    {
        throw "table not found: $OutFile"
    }
    $existing = Get-PinyinTableTokens ([System.IO.File]::ReadAllText($OutFile))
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
    '// 许可与登记见 THIRD_PARTY_NOTICES.md；CI 用 scripts/gen-pinyin-table.ps1 -Check 校验内容。',
    '// 表外汉字与多音字的备用读音见 src/launcher/PinyinTable.cpp（人工维护，不参与生成）。'
)
$body = Format-PinyinTableSource $points $letters
$all = @($header) + @('') + @($body)
$newline = "`r`n"
[System.IO.File]::WriteAllText($OutFile, (($all -join $newline) + $newline),
    (New-Object System.Text.UTF8Encoding($false)))
Write-Host "[pinyin] wrote $OutFile ($($points.Count) hanzi)"
