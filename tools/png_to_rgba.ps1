param(
    [Parameter(Mandatory = $true)][string]$In,     # any image System.Drawing can read (PNG)
    [Parameter(Mandatory = $true)][string]$Out     # raw straight RGBA8, rows top to bottom, no header
)
# Converts a reference image for tools/gpu_offscreen_test.exe --reference. The test infers the
# size from its own output (width * height * 4 bytes), so no header is written.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$bmp = New-Object Drawing.Bitmap ((Resolve-Path $In).Path)
try {
    $rect = New-Object Drawing.Rectangle 0, 0, $bmp.Width, $bmp.Height
    $data = $bmp.LockBits($rect, [Drawing.Imaging.ImageLockMode]::ReadOnly, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $stride = $data.Stride
    $bgra = New-Object byte[] ($stride * $bmp.Height)
    [Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bgra, 0, $bgra.Length)
    $bmp.UnlockBits($data)
    $rgba = New-Object byte[] ($bmp.Width * $bmp.Height * 4)
    for ($y = 0; $y -lt $bmp.Height; ++$y) {
        $src = $y * $stride; $dst = $y * $bmp.Width * 4
        for ($x = 0; $x -lt $bmp.Width; ++$x) {
            $rgba[$dst] = $bgra[$src + 2]; $rgba[$dst + 1] = $bgra[$src + 1]; $rgba[$dst + 2] = $bgra[$src]; $rgba[$dst + 3] = $bgra[$src + 3]
            $src += 4; $dst += 4
        }
    }
    $outPath = [IO.Path]::GetFullPath($Out)
    [IO.File]::WriteAllBytes($outPath, $rgba)
    Write-Output ("{0}x{1} -> {2}" -f $bmp.Width, $bmp.Height, $outPath)
}
finally { $bmp.Dispose() }
