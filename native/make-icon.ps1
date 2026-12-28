# Draws native\app.ico: two nodes joined by a wire, like the app's canvas.
# Run: pwsh -File native\make-icon.ps1
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
function Get-Color($hex) { [Drawing.ColorTranslator]::FromHtml("#$hex") }
function New-Card($x, $y, $size, $r) {
    $p = New-Object Drawing.Drawing2D.GraphicsPath
    $far = $size - $r
    $p.AddArc($x, $y, $r, $r, 180, 90); $p.AddArc($x + $far, $y, $r, $r, 270, 90)
    $p.AddArc($x + $far, $y + $far, $r, $r, 0, 90); $p.AddArc($x, $y + $far, $r, $r, 90, 90); $p.CloseFigure()
    , $p
}
function New-Fade($x, $y, $size, $from, $to, $angle) {
    # One unit larger on each side, because the brush starts again at its edges.
    New-Object Drawing.Drawing2D.LinearGradientBrush (New-Object Drawing.RectangleF ($x - 1), ($y - 1), ($size + 2), ($size + 2)), (Get-Color $from), (Get-Color $to), $angle
}

function New-Icon([int]$n) {
    # Small icons fill their square and get a simpler, thicker wire, so that they stay readable.
    $small = $n -le 24
    if ($small) { $edge = 0; $round = 24; $card = 20; $r = 8; $at = 10; $wire = 6 }
    else { $edge = 2; $round = 28; $card = 19.5; $r = 12; $at = 10.5; $wire = 4.6 }
    # Whole pixels keep the small cards sharp.
    if ($small) { $px = 64 / $n; $at = [math]::Round($at / $px) * $px; $card = [math]::Round($card / $px) * $px }
    $to = 64 - $at - $card # where the second card starts

    $big = New-Object Drawing.Bitmap ($n * 4), ($n * 4) # drawn large and shrunk, for clean edges
    $g = [Drawing.Graphics]::FromImage($big)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'Half'
    $g.ScaleTransform($n / 16, $n / 16) # everything below is on a 64 x 64 grid
    $back = New-Card $edge $edge (64 - 2 * $edge) $round
    $g.FillPath((New-Fade 0 0 64 'FCFCFE' 'DDDFE8' 90), $back)
    if (-not $small) { $g.DrawPath((New-Object Drawing.Pen (Get-Color 'C9CBD6'), 1), $back) } # keeps its shape on white

    $ink = New-Object Drawing.Pen (Get-Color '22222A'), $wire; $mid = $at + $card / 2; $mid2 = $to + $card / 2
    if ($small) { # down from the first card, then across to the second
        $g.DrawBezier($ink, $mid, ($at + $card - 2), $mid, $mid2, $mid, $mid2, ($to + 2), $mid2)
    }
    else {
        $x1 = $at + $card - 3; $x2 = $to + 3
        $g.DrawBezier($ink, $x1, $mid, ($x1 + 15), $mid, ($x2 - 15), $mid2, $x2, $mid2)
    }
    $g.FillPath((New-Object Drawing.SolidBrush (Get-Color '22222A')), (New-Card $at $at $card $r))
    $g.FillPath((New-Fade $to $to $card 'FF8A5C' 'F2467A' 45), (New-Card $to $to $card $r))
    $g.Dispose()

    $icon = New-Object Drawing.Bitmap $n, $n
    $g = [Drawing.Graphics]::FromImage($icon)
    $g.InterpolationMode = 'HighQualityBicubic'; $g.PixelOffsetMode = 'HighQuality'
    $g.DrawImage($big, (New-Object Drawing.Rectangle 0, 0, $n, $n))
    $g.Dispose(); $big.Dispose()
    $icon
}

$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$pics = foreach ($n in $sizes) { $m = New-Object IO.MemoryStream; (New-Icon $n).Save($m, [Drawing.Imaging.ImageFormat]::Png); , $m.ToArray() }
$out = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $out
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count); $at = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $d = [byte]($sizes[$i] % 256) # 0 means 256
    $w.Write($d); $w.Write($d); $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]32)
    $w.Write([uint32]$pics[$i].Length); $w.Write([uint32]$at); $at += $pics[$i].Length
}
foreach ($p in $pics) { $w.Write($p) }
[IO.File]::WriteAllBytes("$PSScriptRoot\app.ico", $out.ToArray())
"app.ico: $($sizes.Count) sizes, $([math]::Round($out.Length / 1KB)) KB"
