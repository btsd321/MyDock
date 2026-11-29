#Requires -Version 5.1
<#
.SYNOPSIS
    Generate the built-in skin background PNGs under assets/skins.

.DESCRIPTION
    my_dock 内置 4 套皮肤（default / light / glass / minimal），其中 default、light、
    glass 的三段式背景图片全部由本脚本按固定参数绘制：仓库只提交脚本与生成结果，
    不取任何第三方素材，版权归本项目，按 MIT 分发。

    设计基准（逻辑像素，Qt 在高 DPI 下统一缩放，图片不要自己乘缩放因子）：

    - dock 条厚度 72 = 图标 48 + 交叉轴内边距 12×2，所以每张图片高 72；
    - 两端段固定宽 24（绘制时宽度取图片自身宽度，高度拉伸到条厚），
      中段宽 8；glass 的中段是 16 宽的微纹理小图，用来验证 `fill: tile` 的平铺路径；
    - 端段（左、右）按**方角**生成（`Radius = 0`）：四角圆润由 `SkinPainter` 在绘制时按
      `skin.json` 的 `metrics.cornerRadius` 统一裁剪，这样改「圆角」设置对四套皮肤都生效，
      且四套皮肤的圆角始终一致。中段不圆角，它要和左右两段拼成连续的条。
    - 顶边皮肤的图片是本脚本画完底边图片后**逐像素垂直镜像**得到：圆角翻到上侧，
      内侧高光翻到下侧，正好对应倒挂 dock 的贴边方向，与
      [docs/skin-format.md](../docs/skin-format.md) §4.2 的回退规则一致。

    图片一律 32 位 ARGB、抗锯齿，单文件远小于 50 KB（脚本会校验，超了直接报错）。
    同样的输入重复运行产出完全相同的字节（PNG 里不含时间戳），所以生成结果可以
    放心提交，也可以用哈希比对是否被手改过。

    注意：本脚本只生成 PNG，`skin.json` 是手写并入库的契约文件。这里只负责颜色、高光与
    分段宽度；圆角、悬停高亮等几何一律取 `skin.json` 的 metrics，脚本里的 `Radius` 对内置
    皮肤固定为 0。

.PARAMETER OutDir
    皮肤根目录，默认仓库下的 assets/skins。目录不存在时自动创建；已有目录里的
    `skin.json` 以及本脚本不负责的文件不会被读写或删除。

.EXAMPLE
    .\scripts\make-skins.ps1

.EXAMPLE
    .\scripts\make-skins.ps1 -OutDir D:\tmp\skins
#>
[CmdletBinding()]
param(
    [string]$OutDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'assets/skins')
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# 单张 PNG 的体积上限（字节）。契约要求素材轻量，避免 qrc 把可执行文件撑大。
$MaxPngBytes = 50 * 1024

# ---- 绘制辅助 ---------------------------------------------------------------

<#
.SYNOPSIS
    按 A/R/G/B 四个分量构造颜色。
.DESCRIPTION
    不写 `#AARRGGBB` 字面量，避免 PowerShell 把超过 int.MaxValue 的十六进制数
    当成负数，读起来也更直观。
#>
function New-Argb
{
    param(
        [int]$Alpha,
        [int]$Red,
        [int]$Green,
        [int]$Blue
    )

    return [System.Drawing.Color]::FromArgb($Alpha, $Red, $Green, $Blue)
}

<#
.SYNOPSIS
    构造 PointF。
.DESCRIPTION
    GraphicsPath 的 AddLine 同时有 (int,int,int,int) 与 (float,...) 两个重载，
    显式传 PointF 可以避开 PowerShell 的重载选择差异，坐标精度也统一。
#>
function New-PointF
{
    param(
        [single]$X,
        [single]$Y
    )

    return [System.Drawing.PointF]::new($X, $Y)
}

<#
.SYNOPSIS
    构造单段背景的填充轮廓。
.PARAMETER Width
    图片宽度（逻辑像素）。
.PARAMETER Height
    图片高度，等于 dock 条厚度。
.PARAMETER Radius
    端角圆角半径，已由调用方裁剪到图片尺寸允许的范围。
.PARAMETER End
    该段在整条背景里的位置：`Left` 起始端、`Right` 结束端、`None` 中段。
    外侧始终在下方（本脚本只画底边皮肤，顶边由镜像得到）。
#>
function New-SegmentFillPath
{
    param(
        [single]$Width,
        [single]$Height,
        [single]$Radius,
        [string]$End
    )

    $w = $Width
    $h = $Height
    $r = $Radius
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    if ($r -le 0)
    {
        # 圆角为 0：运行时按 metrics.cornerRadius 统一裁圆角，图片本身保持方角
        $path.AddRectangle((New-Object System.Drawing.RectangleF -ArgumentList 0, 0, $w, $h))
        return $path
    }

    switch ($End)
    {
        'Left'
        {
            # 上沿 → 左上圆角 → 左竖边 → 左下圆角 → 下沿 → 闭合回上沿
            # 四个角都要圆：上沿朝向屏幕内侧，方角在视觉上会与圆角的下沿不一致
            $path.AddLine((New-PointF $w 0), (New-PointF $r 0))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList 0, 0, (2 * $r), (2 * $r)), 270, -90)
            $path.AddLine((New-PointF 0 $r), (New-PointF 0 ($h - $r)))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList 0, ($h - 2 * $r), (2 * $r), (2 * $r)), 180, -90)
            $path.AddLine((New-PointF $r $h), (New-PointF $w $h))
            $path.CloseFigure()
        }
        'Right'
        {
            # 上沿 → 右上圆角 → 右竖边 → 右下圆角 → 下沿 → 闭合回上沿
            $path.AddLine((New-PointF 0 0), (New-PointF ($w - $r) 0))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList ($w - 2 * $r), 0, (2 * $r), (2 * $r)), 270, 90)
            $path.AddLine((New-PointF $w $r), (New-PointF $w ($h - $r)))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList ($w - 2 * $r), ($h - 2 * $r), (2 * $r), (2 * $r)), 0, 90)
            $path.AddLine((New-PointF ($w - $r) $h), (New-PointF 0 $h))
            $path.CloseFigure()
        }
        default
        {
            # 中段不圆角：它左右两侧都要和相邻段无缝拼接
            $path.AddRectangle((New-Object System.Drawing.RectangleF -ArgumentList 0, 0, $w, $h))
        }
    }

    return $path
}

<#
.SYNOPSIS
    构造单段背景的描边路径。
.DESCRIPTION
    只描「整条背景的外轮廓」：内侧沿 + 外侧沿 +（左右段的）外端竖边。
    与相邻段相接的那条竖边**不描**，否则拼接处会出现一条 1px 竖线。
    路径一律开放（不 CloseFigure），避免折返产生尖角。
.PARAMETER Edges
    `Inner`：只画内侧那一条（default 的顶部高光边）；
    `All`：背景四周一圈（light / glass 的边框）。
#>
function New-SegmentBorderPath
{
    param(
        [single]$Width,
        [single]$Height,
        [single]$Radius,
        [string]$End,
        [string]$Edges
    )

    $w = $Width
    $h = $Height
    $r = $Radius
    $inset = [single]0.5
    $top = $inset
    $bottom = $h - $inset
    $left = $inset
    $right = $w - $inset
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    if ($Edges -ne 'Inner' -and $r -le 0)
    {
        # 方角段：只画平直的外轮廓，圆角由运行时蒙版负责
        switch ($End)
        {
            'Left'
            {
                $path.AddLine((New-PointF $right $top), (New-PointF $left $top))
                $path.AddLine((New-PointF $left $top), (New-PointF $left $bottom))
                $path.AddLine((New-PointF $left $bottom), (New-PointF $right $bottom))
            }
            'Right'
            {
                $path.AddLine((New-PointF $left $top), (New-PointF $right $top))
                $path.AddLine((New-PointF $right $top), (New-PointF $right $bottom))
                $path.AddLine((New-PointF $right $bottom), (New-PointF $left $bottom))
            }
            default
            {
                $path.AddLine((New-PointF $left $top), (New-PointF $right $top))
                $path.StartFigure()
                $path.AddLine((New-PointF $left $bottom), (New-PointF $right $bottom))
            }
        }
        return $path
    }

    if ($Edges -eq 'Inner')
    {
        # 外侧在下，所以内侧是图片上沿。端段的内侧圆角让上沿在切点处就开始弯，
        # 高光线必须在那里收住：直直画到图片边缘会伸进透明的圆角区域，露出一个线头
        switch ($End)
        {
            'Left'
            {
                $path.AddLine((New-PointF $right $top), (New-PointF ($left + $r) $top))
            }
            'Right'
            {
                $path.AddLine((New-PointF $left $top), (New-PointF ($right - $r) $top))
            }
            default
            {
                $path.AddLine((New-PointF $left $top), (New-PointF $right $top))
            }
        }
        return $path
    }

    switch ($End)
    {
        'Left'
        {
            # 从内侧右端出发，沿上沿走到左上圆角，过关圆角沿左竖边下来，
            # 过左下圆角，再沿下沿回到内侧（四个角都圆）
            $path.AddLine((New-PointF $right $top), (New-PointF ($left + $r) $top))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList $left, $top, (2 * $r), (2 * $r)), 270, -90)
            $path.AddLine((New-PointF $left ($top + $r)), (New-PointF $left ($bottom - $r)))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList $left, ($bottom - 2 * $r), (2 * $r), (2 * $r)), 180, -90)
            $path.AddLine((New-PointF ($left + $r) $bottom), (New-PointF $right $bottom))
        }
        'Right'
        {
            $path.AddLine((New-PointF $left $top), (New-PointF ($right - $r) $top))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList ($right - 2 * $r), $top, (2 * $r), (2 * $r)), 270, 90)
            $path.AddLine((New-PointF $right ($top + $r)), (New-PointF $right ($bottom - $r)))
            $path.AddArc((New-Object System.Drawing.RectangleF -ArgumentList ($right - 2 * $r), ($bottom - 2 * $r), (2 * $r), (2 * $r)), 0, 90)
            $path.AddLine((New-PointF ($right - $r) $bottom), (New-PointF $left $bottom))
        }
        default
        {
            # 中段只画上下两条，左右留给相邻段
            $path.AddLine((New-PointF $left $top), (New-PointF $right $top))
            $path.StartFigure()
            $path.AddLine((New-PointF $left $bottom), (New-PointF $right $bottom))
        }
    }

    return $path
}

<#
.SYNOPSIS
    把位图编码成 PNG 并写成文件。
.DESCRIPTION
    先编码到内存再整块落盘：既不依赖 GDI+ 对已存在文件的覆盖行为，也保证重复运行
    写出的字节完全一致（PNG 编码器不写时间戳）。
#>
function Save-Png
{
    param(
        [System.Drawing.Bitmap]$Bitmap,
        [string]$Path
    )

    $buffer = New-Object System.IO.MemoryStream
    try
    {
        $Bitmap.Save($buffer, [System.Drawing.Imaging.ImageFormat]::Png)
        [System.IO.File]::WriteAllBytes($Path, $buffer.ToArray())
    }
    finally
    {
        $buffer.Dispose()
    }
}

<#
.SYNOPSIS
    生成位图的逐像素垂直镜像。
.DESCRIPTION
    顶边皮肤的图片就是底边图片的垂直镜像：圆角从下侧翻到上侧，内侧高光从
    上沿翻到下沿，与 [docs/skin-format.md] §4.2 的方向回退规则完全一致。
    逐像素复制而不是「按参数重画」，保证镜像关系是精确的。
#>
function New-VerticalMirror
{
    param(
        [System.Drawing.Bitmap]$Source
    )

    $w = $Source.Width
    $h = $Source.Height
    $target = New-Object System.Drawing.Bitmap -ArgumentList $w, $h, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    for ($y = 0; $y -lt $h; $y++)
    {
        for ($x = 0; $x -lt $w; $x++)
        {
            $target.SetPixel($x, ($h - 1 - $y), $Source.GetPixel($x, $y))
        }
    }

    return $target
}

<#
.SYNOPSIS
    给中段小图叠加确定性噪点。
.DESCRIPTION
    glass 的中段用 `fill: tile` 平铺，纯渐变在小图上肉眼看不出平铺是否生效，
    所以叠一层 ±Amplitude 的 Alpha 微扰。扰动只依赖像素坐标（不依赖随机数状态），
    重复运行结果一致；取值按左右镜像取，让相邻两块拼接处不出现竖直接缝。
#>
function Add-AlphaNoise
{
    param(
        [System.Drawing.Bitmap]$Bitmap,
        [int]$Amplitude
    )

    $w = $Bitmap.Width
    $h = $Bitmap.Height
    $span = 2 * $Amplitude + 1
    for ($y = 0; $y -lt $h; $y++)
    {
        for ($x = 0; $x -lt $w; $x++)
        {
            $mirrored = [Math]::Min($x, $w - 1 - $x)
            $step = (($mirrored * 73 + $y * 137) * 31 + ($mirrored -bxor $y)) % $span
            $delta = $step - $Amplitude
            $color = $Bitmap.GetPixel($x, $y)
            $alpha = [Math]::Max(0, [Math]::Min(255, $color.A + $delta))
            $Bitmap.SetPixel($x, $y, [System.Drawing.Color]::FromArgb($alpha, $color.R, $color.G, $color.B))
        }
    }
}

<#
.SYNOPSIS
    画一段底边背景图并返回位图。
.PARAMETER Width
    段宽：两端 24，中段 8（glass 16）。
.PARAMETER Height
    段高，等于 dock 条厚度 72。
.PARAMETER Radius
    端角圆角半径；超出图片尺寸时自动裁剪并提示，不会画出破形状。
.PARAMETER End
    该段的位置：`Left` / `Right` / `None`。
.PARAMETER FillTop
    纵向渐变的上端颜色。
.PARAMETER FillBottom
    纵向渐变的下端颜色。
.PARAMETER BorderColor
    描边颜色。
.PARAMETER BorderEdges
    `Inner`（只描内侧高光）或 `All`（描一圈外轮廓）。
.PARAMETER NoiseAmplitude
    大于 0 时给整段叠加对应幅度的 Alpha 噪点。
#>
function New-SegmentBitmap
{
    param(
        [int]$Width,
        [int]$Height,
        [int]$Radius,
        [string]$End,
        [System.Drawing.Color]$FillTop,
        [System.Drawing.Color]$FillBottom,
        [System.Drawing.Color]$BorderColor,
        [string]$BorderEdges,
        [int]$NoiseAmplitude = 0
    )

    # 中段不圆角；端段四个角都圆，半径既要给 1px 边框内缩留余量，
    # 也不能超过半个段高，否则上沿会反向、路径自交
    $clamped = 0
    if ($End -ne 'None')
    {
        $clamped = [Math]::Min($Radius, [Math]::Min($Width - 1, [Math]::Floor(($Height - 1) / 2)))
        if ($clamped -lt 0)
        {
            $clamped = 0
        }
        if ($clamped -ne $Radius)
        {
            Write-Warning "[skins] radius $Radius clamped to $clamped for ${Width}x${Height} $End segment"
        }
    }

    $bitmap = New-Object System.Drawing.Bitmap -ArgumentList $Width, $Height, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $graphics.Clear([System.Drawing.Color]::Transparent)

    $fillPath = New-SegmentFillPath -Width $Width -Height $Height -Radius $clamped -End $End
    $area = New-Object System.Drawing.RectangleF -ArgumentList 0, 0, $Width, $Height
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush -ArgumentList $area, $FillTop, $FillBottom, ([System.Drawing.Drawing2D.LinearGradientMode]::Vertical)
    try
    {
        $graphics.FillPath($brush, $fillPath)

        $borderPath = New-SegmentBorderPath -Width $Width -Height $Height -Radius $clamped -End $End -Edges $BorderEdges
        $pen = New-Object System.Drawing.Pen -ArgumentList $BorderColor, ([single]1)
        try
        {
            $graphics.DrawPath($pen, $borderPath)
        }
        finally
        {
            $pen.Dispose()
            $borderPath.Dispose()
        }
    }
    finally
    {
        $brush.Dispose()
        $fillPath.Dispose()
        $graphics.Dispose()
    }

    if ($NoiseAmplitude -gt 0)
    {
        Add-AlphaNoise -Bitmap $bitmap -Amplitude $NoiseAmplitude
    }

    return $bitmap
}

# ---- 皮肤参数 ---------------------------------------------------------------
#
# 每套皮肤一组参数，与 assets/skins/<id>/skin.json 里的 colors.border / colors.background
# 对应；圆角固定为 0，运行时由 SkinPainter 按 metrics.cornerRadius 裁剪。

$ends = @(
    @{ Name = 'left'; End = 'Left'; Width = 24 },
    @{ Name = 'middle'; End = 'None'; Width = 8 },
    @{ Name = 'right'; End = 'Right'; Width = 24 }
)

$skins = @(
    [pscustomobject]@{
        Id = 'default'
        Radius = 0
        # 深色纵向渐变，≈ #CD121216，顶部略亮
        FillTop = (New-Argb 0xD6 0x1A 0x1B 0x22)
        FillBottom = (New-Argb 0xCD 0x0E 0x0E 0x12)
        # 1px 白色 38 alpha 内侧高光，与 colors.border 的 #26FFFFFF 同值
        BorderColor = (New-Argb 0x26 0xFF 0xFF 0xFF)
        BorderEdges = 'Inner'
        MiddleWidth = 8
        NoiseAmplitude = 0
        MirrorToTop = $true
    },
    [pscustomobject]@{
        Id = 'light'
        Radius = 0
        # 浅色纵向渐变 #F7F7FA → #EDEDF2
        FillTop = (New-Argb 0xFF 0xF7 0xF7 0xFA)
        FillBottom = (New-Argb 0xFF 0xED 0xED 0xF2)
        BorderColor = (New-Argb 0x33 0x00 0x00 0x00)
        BorderEdges = 'All'
        MiddleWidth = 8
        NoiseAmplitude = 0
        MirrorToTop = $false
    },
    [pscustomobject]@{
        Id = 'glass'
        Radius = 0
        # 高透明白色磨砂 #26FFFFFF → #14FFFFFF
        FillTop = (New-Argb 0x26 0xFF 0xFF 0xFF)
        FillBottom = (New-Argb 0x14 0xFF 0xFF 0xFF)
        BorderColor = (New-Argb 0x40 0xFF 0xFF 0xFF)
        BorderEdges = 'All'
        # 中段 16 宽 + 噪点 + fill: tile，专门用来验证平铺路径
        MiddleWidth = 16
        NoiseAmplitude = 2
        MirrorToTop = $false
    }
)

# ---- 生成 -------------------------------------------------------------------

$written = New-Object System.Collections.Generic.List[object]

foreach ($skin in $skins)
{
    $backgroundDir = Join-Path (Join-Path $OutDir $skin.Id) 'background'
    if (-not (Test-Path -LiteralPath $backgroundDir))
    {
        New-Item -ItemType Directory -Force -Path $backgroundDir | Out-Null
    }

    foreach ($end in $ends)
    {
        $width = $end.Width
        if ($end.End -eq 'None')
        {
            $width = $skin.MiddleWidth
        }

        $bitmap = New-SegmentBitmap -Width $width -Height 72 -Radius $skin.Radius -End $end.End `
            -FillTop $skin.FillTop -FillBottom $skin.FillBottom `
            -BorderColor $skin.BorderColor -BorderEdges $skin.BorderEdges `
            -NoiseAmplitude $skin.NoiseAmplitude
        try
        {
            $targets = @(
                @{ Suffix = 'bottom'; Bitmap = $bitmap; Owned = $false }
            )
            if ($skin.MirrorToTop)
            {
                $targets += @{ Suffix = 'top'; Bitmap = (New-VerticalMirror -Source $bitmap); Owned = $true }
            }

            foreach ($target in $targets)
            {
                $fileName = '{0}-{1}.png' -f $target.Suffix, $end.Name
                $path = Join-Path $backgroundDir $fileName
                Save-Png -Bitmap $target.Bitmap -Path $path
                $size = (Get-Item -LiteralPath $path).Length
                if ($size -ge $MaxPngBytes)
                {
                    throw "[skins] $path is $size bytes, limit is $MaxPngBytes"
                }
                $written.Add([pscustomobject]@{
                        Skin = $skin.Id
                        File = $fileName
                        Width = $target.Bitmap.Width
                        Height = $target.Bitmap.Height
                        Bytes = $size
                    })
                if ($target.Owned)
                {
                    $target.Bitmap.Dispose()
                }
            }
        }
        finally
        {
            $bitmap.Dispose()
        }
    }

    Write-Host ("[skins] {0}: {1} png" -f $skin.Id, ($written | Where-Object { $_.Skin -eq $skin.Id }).Count)
}

$written | Format-Table -AutoSize Skin, File, Width, Height, Bytes | Out-String -Width 96 | Write-Host
Write-Host ("[skins] {0} png written under {1}" -f $written.Count, $OutDir)
Write-Host '[skins] minimal 皮肤不含图片，只有手写的 skin.json，本脚本不生成它'
