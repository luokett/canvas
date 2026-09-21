param(
    [string]$A,
    [string]$B,
    [int]$BottomRows = 48
)

Add-Type -AssemblyName System.Drawing

$ia = [System.Drawing.Bitmap]::FromFile($A)
$ib = [System.Drawing.Bitmap]::FromFile($B)
if ($ia.Width -ne $ib.Width -or $ia.Height -ne $ib.Height) {
    Write-Output ("size mismatch {0}x{1} vs {2}x{3}" -f $ia.Width, $ia.Height, $ib.Width, $ib.Height)
    exit 1
}

$total = 0.0
$count = 0
$maxDiff = 0
for ($y = $ia.Height - $BottomRows; $y -lt $ia.Height; $y += 2) {
    for ($x = 0; $x -lt $ia.Width; $x += 8) {
        $pa = $ia.GetPixel($x, $y)
        $pb = $ib.GetPixel($x, $y)
        $d = [Math]::Abs($pa.R - $pb.R) + [Math]::Abs($pa.G - $pb.G) + [Math]::Abs($pa.B - $pb.B)
        $total += $d
        if ($d -gt $maxDiff) { $maxDiff = $d }
        $count++
    }
}

Write-Output ("rows={0} samples={1} meanAbsSum={2:N2} maxAbsSum={3}" -f `
    $BottomRows, $count, ($total / $count), $maxDiff)
$ia.Dispose()
$ib.Dispose()
