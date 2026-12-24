# Draws resources\lightconvert.ico: a green tile with two arrows. Run once and commit the file.
param([string]$OutPath = (Join-Path $PSScriptRoot '..\resources\lightconvert.ico'))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

function New-IconBitmap([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.PixelOffsetMode = 'HighQuality'

    # Small sizes use all the space.
    $pad = [float]$(if ($size -le 24) { 0 } else { $size * 0.05 })
    $side = [float]($size - 2 * $pad)
    $rect = New-Object System.Drawing.RectangleF($pad, $pad, $side, $side)
    $d = [float]($side * 0.46)
    $tile = New-Object System.Drawing.Drawing2D.GraphicsPath
    $tile.AddArc($rect.X, $rect.Y, $d, $d, 180, 90)
    $tile.AddArc($rect.Right - $d, $rect.Y, $d, $d, 270, 90)
    $tile.AddArc($rect.Right - $d, $rect.Bottom - $d, $d, $d, 0, 90)
    $tile.AddArc($rect.X, $rect.Bottom - $d, $d, $d, 90, 90)
    $tile.CloseFigure()
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush($rect,
        [System.Drawing.Color]::FromArgb(255, 34, 184, 112), [System.Drawing.Color]::FromArgb(255, 4, 108, 78), [float]90)
    $g.FillPath($brush, $tile)

    $pen = New-Object System.Drawing.Pen([System.Drawing.Color]::White, [float]($side * 0.105))
    $pen.StartCap = 'Round'; $pen.EndCap = 'Round'; $pen.LineJoin = 'Round'
    function At($x, $y) { New-Object System.Drawing.PointF([float]($pad + $side * $x), [float]($pad + $side * $y)) }
    $g.DrawLine($pen, (At 0.22 0.36), (At 0.77 0.36))
    $g.DrawLines($pen, [System.Drawing.PointF[]]@((At 0.61 0.20), (At 0.77 0.36), (At 0.61 0.52)))
    $g.DrawLine($pen, (At 0.78 0.66), (At 0.23 0.66))
    $g.DrawLines($pen, [System.Drawing.PointF[]]@((At 0.39 0.50), (At 0.23 0.66), (At 0.39 0.82)))
    $g.Dispose()
    return $bmp
}

$sizes = @(16, 20, 24, 32, 40, 48, 64, 128, 256)
$pngs = @()
foreach ($s in $sizes) {
    $bmp = New-IconBitmap $s
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $pngs += ,$ms.ToArray()
}
$bw = New-Object System.IO.BinaryWriter([System.IO.File]::Create($OutPath))
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $bw.Write([byte]($sizes[$i] % 256)); $bw.Write([byte]($sizes[$i] % 256)); $bw.Write([uint16]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($png in $pngs) { $bw.Write($png) }
$bw.Dispose()
