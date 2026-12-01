#Requires -Version 5.1
<#
.SYNOPSIS
    Generate the multi-size application ICO from the 256x256 launcher icon PNG.

.DESCRIPTION
    ICO 含 16 / 24 / 32 / 48 / 64 / 256 六个条目：
    - 16~64：用 HighQualityBicubic 从 256 源图缩放，存成 32 位 BMP（DIB）条目，
      资源管理器、任务栏与开始菜单的小图标走这些条目，不依赖 PNG 压缩解码；
    - 256：直接嵌入源 PNG 原始字节（PNG 压缩条目，Windows Vista 起支持）。

    产物不入库：构建时由 CMake 调用本脚本生成到 build 目录，再经 .rc 嵌入 my_dock.exe、
    my_dock_widgets.exe 与 my_dock_wallpaper.exe 三个 exe，
    scripts/package.ps1 也复用同一份 ICO 作为 MSI 的产品图标。
    同样的输入重复运行得到相同的字节。

.PARAMETER SourcePng
    源 PNG 路径，必须是 256x256。

.PARAMETER DestinationIco
    输出 ICO 路径；父目录不存在时自动创建。

.EXAMPLE
    .\scripts\make-app-icon.ps1 -SourcePng assets\icons\app\app-launcher.png -DestinationIco build\app.ico
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourcePng,
    [Parameter(Mandatory)][string]$DestinationIco
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# 条目尺寸：前五个走 BMP，最后一个（256）走 PNG 压缩
$bmpSizes = @(16, 24, 32, 48, 64)
$pngSize = 256

$sourcePath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($SourcePng)
$destinationPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DestinationIco)
if (-not (Test-Path -LiteralPath $sourcePath))
{
    throw ('缺少应用图标：{0}' -f $sourcePath)
}

<#
.SYNOPSIS
    把源图高质量缩放到 Size x Size 的 32 位 ARGB 位图。
.DESCRIPTION
    TileFlipXY 的环绕模式避免边缘像素与透明背景混合出一圈光晕。
.PARAMETER Image
    源图（256x256 的 System.Drawing.Image）。
.PARAMETER Size
    目标边长（像素）。
.OUTPUTS
    System.Drawing.Bitmap：Size x Size、Format32bppArgb，调用方负责 Dispose。
#>
function New-ResizedBitmap
{
    param(
        [Parameter(Mandatory)][System.Drawing.Image]$Image,
        [Parameter(Mandatory)][int]$Size
    )

    $bitmap = New-Object System.Drawing.Bitmap($Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $attributes = New-Object System.Drawing.Imaging.ImageAttributes
    try
    {
        $graphics.Clear([System.Drawing.Color]::Transparent)
        $graphics.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
        $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $attributes.SetWrapMode([System.Drawing.Drawing2D.WrapMode]::TileFlipXY)
        $target = New-Object System.Drawing.Rectangle(0, 0, $Size, $Size)
        $graphics.DrawImage($Image, $target, 0, 0, $Image.Width, $Image.Height,
            [System.Drawing.GraphicsUnit]::Pixel, $attributes)
    }
    finally
    {
        $attributes.Dispose()
        $graphics.Dispose()
    }
    return $bitmap
}

<#
.SYNOPSIS
    把 32 位 ARGB 位图编码成 ICO 里的 DIB 条目数据。
.DESCRIPTION
    结构：BITMAPINFOHEADER（高度写成 2 倍，含 AND 掩码）+ 自下而上的 BGRA 像素 +
    1 位 AND 掩码（全 0，透明度由 alpha 通道表达，行按 4 字节对齐）。
.PARAMETER Bitmap
    要编码的位图（正方形，边长决定条目尺寸；按 32 位 ARGB 读取）。
.OUTPUTS
    byte[]：ICO 目录项指向的条目数据，不含 ICONDIR 与 ICONDIRENTRY。
#>
function ConvertTo-IconDib
{
    param(
        [Parameter(Mandatory)][System.Drawing.Bitmap]$Bitmap
    )

    $size = $Bitmap.Width
    $rect = New-Object System.Drawing.Rectangle(0, 0, $size, $size)
    $data = $Bitmap.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $rowBytes = $size * 4
    $pixels = New-Object byte[] ($rowBytes * $size)
    try
    {
        for ($y = 0; $y -lt $size; ++$y)
        {
            # LockBits 的行自上而下，DIB 要自下而上：第 y 行写到第 size-1-y 行
            $source = [IntPtr]($data.Scan0.ToInt64() + [int64]$data.Stride * $y)
            [System.Runtime.InteropServices.Marshal]::Copy($source, $pixels, $rowBytes * ($size - 1 - $y), $rowBytes)
        }
    }
    finally
    {
        $Bitmap.UnlockBits($data)
    }

    $maskStride = [int]([Math]::Ceiling($size / 32.0) * 4)
    $mask = New-Object byte[] ($maskStride * $size)

    $stream = New-Object System.IO.MemoryStream
    $writer = New-Object System.IO.BinaryWriter($stream)
    try
    {
        $writer.Write([UInt32]40)                       # biSize
        $writer.Write([Int32]$size)                     # biWidth
        $writer.Write([Int32]($size * 2))               # biHeight：像素 + AND 掩码
        $writer.Write([UInt16]1)                        # biPlanes
        $writer.Write([UInt16]32)                       # biBitCount
        $writer.Write([UInt32]0)                        # biCompression = BI_RGB
        $writer.Write([UInt32]($pixels.Length + $mask.Length))
        $writer.Write([Int32]0)                         # biXPelsPerMeter
        $writer.Write([Int32]0)                         # biYPelsPerMeter
        $writer.Write([UInt32]0)                        # biClrUsed
        $writer.Write([UInt32]0)                        # biClrImportant
        $writer.Write($pixels)
        $writer.Write($mask)
        $writer.Flush()
        return , $stream.ToArray()
    }
    finally
    {
        $writer.Dispose()
        $stream.Dispose()
    }
}

# ---- 1. 读取并校验源图 ----
$source = [System.Drawing.Image]::FromFile($sourcePath)
$entries = New-Object System.Collections.Generic.List[object]
try
{
    if ($source.Width -ne $pngSize -or $source.Height -ne $pngSize)
    {
        throw ('应用图标必须是 256x256 PNG：{0}（实际 {1}x{2}）' -f $sourcePath, $source.Width, $source.Height)
    }

    foreach ($size in $bmpSizes)
    {
        $bitmap = New-ResizedBitmap -Image $source -Size $size
        try
        {
            $entries.Add([pscustomobject]@{ Size = $size; Bytes = (ConvertTo-IconDib -Bitmap $bitmap) })
        }
        finally
        {
            $bitmap.Dispose()
        }
    }
}
finally
{
    $source.Dispose()
}
$entries.Add([pscustomobject]@{ Size = $pngSize; Bytes = [System.IO.File]::ReadAllBytes($sourcePath) })

# ---- 2. 组装 ICO：ICONDIR + N 个 ICONDIRENTRY + 各条目数据 ----
$stream = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter($stream)
try
{
    $writer.Write([UInt16]0)                 # 保留字段
    $writer.Write([UInt16]1)                 # 类型：1 = 图标
    $writer.Write([UInt16]$entries.Count)

    $offset = 6 + 16 * $entries.Count
    foreach ($entry in $entries)
    {
        $dimension = if ($entry.Size -ge 256) { 0 } else { $entry.Size }    # 0 表示 256
        $writer.Write([Byte]$dimension)      # 宽
        $writer.Write([Byte]$dimension)      # 高
        $writer.Write([Byte]0)               # 调色板颜色数
        $writer.Write([Byte]0)               # 保留
        $writer.Write([UInt16]1)             # 色彩平面数
        $writer.Write([UInt16]32)            # 位深
        $writer.Write([UInt32]$entry.Bytes.Length)
        $writer.Write([UInt32]$offset)
        $offset += $entry.Bytes.Length
    }
    foreach ($entry in $entries)
    {
        $writer.Write($entry.Bytes)
    }
    $writer.Flush()

    $directory = Split-Path -Parent $destinationPath
    if ($directory -and -not (Test-Path -LiteralPath $directory))
    {
        New-Item -ItemType Directory -Path $directory -Force | Out-Null
    }
    [System.IO.File]::WriteAllBytes($destinationPath, $stream.ToArray())
}
finally
{
    $writer.Dispose()
    $stream.Dispose()
}

$sizeText = ($entries | ForEach-Object { $_.Size }) -join '/'
Write-Host ('[make-app-icon] {0}（{1}，{2} 字节）' -f $destinationPath, $sizeText, (Get-Item -LiteralPath $destinationPath).Length)
