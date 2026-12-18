<#
  Regenerates docs/preview-light.png and docs/preview-dark.png from real fast3dthumbs output.
  All sample files are synthetic (docs/preview/gen_samples.py). Needs build.cmd to have run, and Python 3.
#>
param([string]$Work = (Join-Path $env:TEMP 'fast3dthumbs-preview'))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$dll = Join-Path $root 'fast3dthumbs.dll'
$bench = Join-Path $root 'bench.exe'
$gen = Join-Path $PSScriptRoot 'gen_samples.py'
function Invoke-Py { if (Get-Command py -ErrorAction SilentlyContinue) { & py -3 -I @args } else { & python -I @args }; if ($LASTEXITCODE) { throw "python failed" } }

if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
$models = Join-Path $Work 'models'; $renders = Join-Path $Work 'renders'; $tiles = Join-Path $Work 'tiles'
New-Item -ItemType Directory -Force $renders, $tiles | Out-Null
Invoke-Py $gen models $models
& $bench $dll 512 $renders @((Get-ChildItem $models).FullName) | Out-Null

function Get-Tinted([string]$png, [double[]]$rgb) {
    # renders use base colour C9D3E0; rescale channels to the wanted colour
    $src = [Drawing.Image]::FromFile($png)
    $dst = New-Object Drawing.Bitmap $src.Width, $src.Height
    $g = [Drawing.Graphics]::FromImage($dst)
    $cm = New-Object Drawing.Imaging.ColorMatrix
    $cm.Matrix00 = $rgb[0] / 0.788; $cm.Matrix11 = $rgb[1] / 0.827; $cm.Matrix22 = $rgb[2] / 0.878
    $ia = New-Object Drawing.Imaging.ImageAttributes; $ia.SetColorMatrix($cm)
    $g.DrawImage($src, (New-Object Drawing.Rectangle 0, 0, $src.Width, $src.Height), 0, 0, $src.Width, $src.Height, 'Pixel', $ia)
    $g.Dispose(); $src.Dispose()
    return $dst
}

# Slicer-style plate preview embedded in plate.3mf
$plate = New-Object Drawing.Bitmap 512, 512
$g = [Drawing.Graphics]::FromImage($plate); $g.SmoothingMode = 'AntiAlias'; $g.InterpolationMode = 'HighQualityBicubic'
$g.Clear([Drawing.Color]::FromArgb(255, 36, 38, 42))
$bed = New-Object Drawing.Drawing2D.LinearGradientBrush (New-Object Drawing.Point 0, 0), (New-Object Drawing.Point 0, 512), ([Drawing.Color]::FromArgb(255, 70, 74, 80)), ([Drawing.Color]::FromArgb(255, 48, 51, 56))
$g.FillRectangle($bed, 16, 16, 480, 480)
$pen = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(40, 255, 255, 255)), 1
for ($x = 16; $x -le 496; $x += 40) { $g.DrawLine($pen, $x, 16, $x, 496); $g.DrawLine($pen, 16, $x, 496, $x) }
$gearImg = Get-Tinted (Join-Path $renders 'gear.stl.png') @(0.95, 0.55, 0.16)
$vaseImg = Get-Tinted (Join-Path $renders 'vase.stl.png') @(0.17, 0.70, 0.64)
$g.DrawImage($gearImg, 10, 170, 300, 300); $g.DrawImage($vaseImg, 250, 40, 260, 260)
$g.Dispose(); $gearImg.Dispose(); $vaseImg.Dispose()
$platePng = Join-Path $Work 'plate_thumb.png'; $plate.Save($platePng, [Drawing.Imaging.ImageFormat]::Png); $plate.Dispose()
Invoke-Py $gen pack3mf (Join-Path $models 'plate.3mf') $platePng

# Rhino-style viewport preview embedded in knob.3dm (24-bit DIB, as Rhino stores it)
$rh = New-Object Drawing.Bitmap 360, 240, ([Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [Drawing.Graphics]::FromImage($rh); $g.SmoothingMode = 'AntiAlias'; $g.InterpolationMode = 'HighQualityBicubic'
$g.Clear([Drawing.Color]::FromArgb(255, 160, 160, 160))
$minor = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(255, 150, 150, 150)), 1
$major = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(255, 120, 120, 120)), 1
for ($i = -12; $i -le 12; $i++) {
    $p = if ($i % 4 -eq 0) { $major } else { $minor }
    $g.DrawLine($p, 180 + $i * 16, 140 + 0, 180 + $i * 34, 240); $g.DrawLine($p, 0, 150 + [math]::Abs($i) * 0 + ($i + 12) * 4, 360, 150 + ($i + 12) * 4)
}
$knobImg = Get-Tinted (Join-Path $renders 'knob.stl.png') @(0.72, 0.20, 0.20)
$g.DrawImage($knobImg, 85, 25, 190, 190)
$g.Dispose(); $knobImg.Dispose()
$rhBmp = Join-Path $Work 'knob_preview.bmp'; $rh.Save($rhBmp, [Drawing.Imaging.ImageFormat]::Bmp); $rh.Dispose()
Invoke-Py $gen pack3dm (Join-Path $models 'knob.3dm') $rhBmp

# Final tiles: what the handler returns, plus its time at Explorer's usual 256 px
$order = @(
    @{ f = 'gear.stl'; how = 'rendered' }, @{ f = 'vase.stl'; how = 'rendered' }, @{ f = 'tower.stl'; how = 'rendered' },
    @{ f = 'knot.obj'; how = 'rendered' }, @{ f = 'terrain.obj'; how = 'rendered' }, @{ f = 'honeycomb.3mf'; how = 'rendered' },
    @{ f = 'plate.3mf'; how = 'embedded preview' }, @{ f = 'knob.3dm'; how = 'Rhino preview' })
$paths = $order | ForEach-Object { Join-Path $models $_.f }
& $bench $dll 512 $tiles @paths | Out-Null
& $bench $dll 256 - @paths | Out-Null                       # warm-up
$times = @{}
& $bench $dll 256 - @paths | ForEach-Object { if ($_ -match '^\s*([\d.]+) ms\s+ok\s+\S+\s+(.+)$') { $times[$Matches[2].Trim()] = [double]$Matches[1] } }

function New-Sheet([string]$out, [bool]$dark) {
    $S = 2; $cols = 4; $tw = 200 * $S; $th = 238 * $S; $pad = 12 * $S
    $W = $pad * 2 + $cols * $tw; $H = $pad * 2 + 2 * $th
    $bg = if ($dark) { [Drawing.Color]::FromArgb(255, 25, 25, 25) } else { [Drawing.Color]::White }
    $fg = if ($dark) { [Drawing.Color]::FromArgb(255, 240, 240, 240) } else { [Drawing.Color]::FromArgb(255, 26, 26, 26) }
    $sub = if ($dark) { [Drawing.Color]::FromArgb(255, 150, 150, 150) } else { [Drawing.Color]::FromArgb(255, 110, 110, 110) }
    $bmp = New-Object Drawing.Bitmap $W, $H
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.Clear($bg); $g.InterpolationMode = 'HighQualityBicubic'; $g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'
    $f1 = New-Object Drawing.Font 'Segoe UI', (10.5 * $S), ([Drawing.FontStyle]::Regular), ([Drawing.GraphicsUnit]::Point)
    $f2 = New-Object Drawing.Font 'Segoe UI', (9 * $S), ([Drawing.FontStyle]::Regular), ([Drawing.GraphicsUnit]::Point)
    $center = New-Object Drawing.StringFormat; $center.Alignment = 'Center'
    for ($i = 0; $i -lt $order.Count; $i++) {
        $x = $pad + ($i % $cols) * $tw; $y = $pad + [math]::Floor($i / $cols) * $th
        $box = 176 * $S
        $im = [Drawing.Image]::FromFile((Join-Path $tiles ($order[$i].f + '.png')))
        $k = [math]::Min($box / $im.Width, $box / $im.Height)
        $iw = [int]($im.Width * $k); $ih = [int]($im.Height * $k)
        $g.DrawImage($im, [int]($x + ($tw - $iw) / 2), [int]($y + 8 * $S + ($box - $ih) / 2), $iw, $ih); $im.Dispose()
        $ty = $y + 8 * $S + $box + 8 * $S
        $g.DrawString($order[$i].f, $f1, (New-Object Drawing.SolidBrush $fg), (New-Object Drawing.RectangleF $x, $ty, $tw, (24 * $S)), $center)
        $ms = $times[$order[$i].f]
        $g.DrawString(('{0} · {1:N0} ms' -f $order[$i].how, [math]::Max(1, $ms)), $f2, (New-Object Drawing.SolidBrush $sub), (New-Object Drawing.RectangleF $x, ($ty + 22 * $S), $tw, (22 * $S)), $center)
    }
    $g.Dispose()
    $bmp.Save($out, [Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
}
New-Sheet (Join-Path $root 'docs\preview-light.png') $false
New-Sheet (Join-Path $root 'docs\preview-dark.png') $true
$times.GetEnumerator() | Sort-Object Name | ForEach-Object { '{0,-14} {1,6:N1} ms' -f $_.Name, $_.Value }
