#requires -Version 5.1
<#
.SYNOPSIS
  Builds a multi-size Windows .ico (16..256 px) for the application icon, from pixel-art rows or a PNG/BMP.

.DESCRIPTION
  There is NO built-in/sample icon: you must supply your own picture.
  The picture comes from one of two sources:
    -Art "..11..", ".1221.", ...   your own pixel art in the same format as sprites.h: '1'..'9' pick colors
                                   from -Palette (required with -Art), '.' or ' ' is transparent. Every icon
                                   size is filled with the largest matching integer scale (nearest
                                   neighbour) and centred, so the result stays crisp at 16 px and 256 px.
    -Source picture.png|bmp        your own image of any size; fitted into a square canvas, aspect kept,
                                   transparent padding, -Filter Nearest (default) or Bicubic.
  With neither -Art nor -Source the script stops with an error.

  Output:
    -Out app.ico      the icon: 32-bit DIB entries for sizes below 256 and a PNG entry for 256 (what
                      Windows expects for Explorer, the title bar, the taskbar and Alt+Tab).
    -Rc app.rc        optional resource script:  1 ICON "app.ico"   Put it in src\ next to the .ico;
                      build.ps1 compiles every src\*.rc with windres, so the exe gets the icon, and
                      app.c automatically puts the same icon on the window (title bar / taskbar).
    -Preview icon.png optional contact sheet (each size on a light and a dark background) for README:
                      docs\screenshots\icon.png.

.PARAMETER Out
  Output .ico path (required).

.PARAMETER Art
  Pixel-art rows of equal length: '1'..'9' -> -Palette colors, '.' or ' ' transparent. A single string
  with rows separated by ';' or newlines is accepted too.

.PARAMETER Source
  PNG or BMP to convert instead of -Art.

.PARAMETER Palette
  Up to 9 colors "#RRGGBB" for the digits '1'..'9' in your -Art rows. Required with -Art.

.PARAMETER Background
  Solid "#RRGGBB" (or "#RRGGBBAA") background; default transparent.

.PARAMETER Sizes
  Icon sizes in pixels (8..256). Default: 16,24,32,48,64,128,256.

.PARAMETER Filter
  Nearest (default, crisp pixel art) or Bicubic (smooth art) when scaling -Source.

.PARAMETER Rc
  Also write a resource script here:  1 ICON "<ico file name>". Keep it in src\ next to the .ico.

.PARAMETER Preview
  Also write a PNG contact sheet to this path.

.EXAMPLE
  # own image (any size PNG/BMP):
  powershell -NoProfile -ExecutionPolicy Bypass -File make-icon.ps1 -Out C:\work\MyGame\src\app.ico `
      -Rc C:\work\MyGame\src\app.rc -Preview C:\work\MyGame\docs\screenshots\icon.png `
      -Source C:\work\MyGame\art\icon.png
  # own pixel art + own palette:
  powershell -NoProfile -ExecutionPolicy Bypass -File make-icon.ps1 -Out C:\work\MyGame\src\app.ico `
      -Rc C:\work\MyGame\src\app.rc -Art "..111..",".12221.","11.1.11" -Palette "#FFD800","#1A1634"
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string[]]$Art = @(),
    [string]$Source = "",
    [string[]]$Palette = @(),
    [string]$Background = "",
    [string[]]$Sizes = @('16', '24', '32', '48', '64', '128', '256'),
    [ValidateSet('Nearest', 'Bicubic')][string]$Filter = 'Nearest',
    [string]$Rc = "",
    [string]$Preview = ""
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

function Parse-Color([string]$hex, [string]$what) {
    $h = $hex.Trim().TrimStart('#')
    if ($h.Length -eq 6) { $h = $h + 'FF' }
    if ($h.Length -ne 8 -or $h -notmatch '^[0-9A-Fa-f]{8}$') {
        throw "Bad color for $what`: '$hex' (use #RRGGBB or #RRGGBBAA)"
    }
    $r = [Convert]::ToInt32($h.Substring(0, 2), 16)
    $g = [Convert]::ToInt32($h.Substring(2, 2), 16)
    $b = [Convert]::ToInt32($h.Substring(4, 2), 16)
    $a = [Convert]::ToInt32($h.Substring(6, 2), 16)
    return [System.Drawing.Color]::FromArgb($a, $r, $g, $b)
}

# PNG bytes of a bitmap (used for the 256 px icon entry).
function Get-PngBytes($bmp) {
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return ,$bytes
}

# 32-bit BGRA DIB for an ICO entry: BITMAPINFOHEADER, XOR pixels bottom-up, AND mask (1 bpp, 4-byte rows).
function Get-DibBytes($bmp) {
    $w = $bmp.Width
    $h = $bmp.Height
    $rect = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
    $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $stride = $data.Stride
    $buf = New-Object byte[] ([int]($stride * $h))
    [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $buf, 0, $buf.Length)
    $bmp.UnlockBits($data)

    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    # BITMAPINFOHEADER (40 bytes): height is doubled (XOR + AND masks)
    $bw.Write([uint32]40); $bw.Write([int32]$w); $bw.Write([int32]($h * 2))
    $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]0)
    $bw.Write([uint32]0); $bw.Write([int32]0); $bw.Write([int32]0)
    $bw.Write([uint32]0); $bw.Write([uint32]0)
    # XOR pixels: bottom-up rows of B,G,R,A (Format32bppArgb memory layout)
    for ($y = $h - 1; $y -ge 0; $y--) {
        $bw.Write($buf, [int]($y * $stride), [int]($w * 4))
    }
    # AND mask: 1 bit per pixel (1 = transparent), rows padded to 4 bytes, bottom-up
    $andStride = [int]([Math]::Floor(($w + 31) / 32) * 4)
    $row = New-Object byte[] $andStride
    for ($y = $h - 1; $y -ge 0; $y--) {
        [Array]::Clear($row, 0, $andStride)
        $base = $y * $stride
        for ($x = 0; $x -lt $w; $x++) {
            if ($buf[$base + $x * 4 + 3] -lt 128) {
                $byteIndex = $x -shr 3
                $row[$byteIndex] = [byte]($row[$byteIndex] -bor (0x80 -shr ($x -band 7)))
            }
        }
        $bw.Write($row, 0, $andStride)
    }
    $bw.Flush()
    $bytes = $ms.ToArray()
    $bw.Dispose()
    $ms.Dispose()
    return ,$bytes
}

# "-File" passes  -Palette "#A","#B"  as ONE string with quotes and commas, so lists are parsed by hand.
function Split-List([string[]]$values) {
    $out = @()
    foreach ($v in $values) {
        if ($null -eq $v) { continue }
        foreach ($part in ($v -split ',')) {
            $p = $part.Trim()
            if ($p.Length -ge 2 -and $p.StartsWith('"') -and $p.EndsWith('"')) { $p = $p.Substring(1, $p.Length - 2) }
            if ($p.Length -ge 2 -and $p.StartsWith("'") -and $p.EndsWith("'")) { $p = $p.Substring(1, $p.Length - 2) }
            $p = $p.Trim()
            if ($p -ne '') { $out += $p }
        }
    }
    return ,$out
}

# Pixel-art rows: rows may arrive as an array or as one string separated by ',' ';' or newlines.
function Split-ArtRows([string[]]$values) {
    $out = @()
    foreach ($v in $values) {
        if ($null -eq $v) { continue }
        foreach ($part in ($v -split '[;\r\n,]+')) {
            $p = $part.Trim()
            if ($p.Length -ge 2 -and $p.StartsWith('"') -and $p.EndsWith('"')) { $p = $p.Substring(1, $p.Length - 2) }
            if ($p.Length -ge 2 -and $p.StartsWith("'") -and $p.EndsWith("'")) { $p = $p.Substring(1, $p.Length - 2) }
            if ($p -ne '') { $out += $p }
        }
    }
    return ,$out
}

try {
    $outPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
    $hasSource = -not [string]::IsNullOrWhiteSpace($Source)
    $artRows = Split-ArtRows $Art
    $hasArt = $artRows.Count -gt 0
    if ($hasSource -and $hasArt) { throw "Give either -Art (pixel art) or -Source (image), not both." }
    if (-not $hasSource -and -not $hasArt) {
        throw "No built-in icon: supply your own picture with -Source <your_image.png> or -Art <your pixel art rows> -Palette <hex colors>."
    }
    if ($hasArt -and (Split-List $Palette).Count -eq 0) {
        throw "-Art requires -Palette: your own colors as #RRGGBB (up to 9, for digits 1..9)."
    }

    $sizesResolved = @()
    foreach ($tok in (Split-List $Sizes)) {
        $num = 0
        if (-not [int]::TryParse($tok, [ref]$num)) { throw "Bad -Sizes value '$tok' (use e.g. -Sizes 16,24,32,48,64,128,256)." }
        if ($num -lt 8 -or $num -gt 256) { throw "Icon size $num is out of range (8..256)." }
        $sizesResolved += $num
    }
    $sizesResolved = @($sizesResolved | Sort-Object -Unique)
    if ($sizesResolved.Count -eq 0) { throw "No -Sizes given." }
    $paletteList = Split-List $Palette

    $bgColor = $null
    if (-not [string]::IsNullOrWhiteSpace($Background)) { $bgColor = Parse-Color $Background '-Background' }

    $palColors = @()
    $artW = 0
    $artH = 0
    if (-not $hasSource) {
        $artH = $artRows.Count
        $artW = $artRows[0].Length
        if ($artW -lt 1 -or $artW -gt 64 -or $artH -lt 1 -or $artH -gt 64) {
            throw "Pixel art must be 1..64 characters wide and 1..64 rows tall."
        }
        for ($r = 1; $r -lt $artH; $r++) {
            if ($artRows[$r].Length -ne $artW) {
                throw "Art row $($r + 1) has length $($artRows[$r].Length), expected $artW (all rows must be the same length)."
            }
        }
        foreach ($p in $paletteList) { $palColors += Parse-Color $p '-Palette' }
        foreach ($row in $artRows) {
            foreach ($ch in $row.ToCharArray()) {
                $code = [int]$ch
                if ($code -ge 49 -and $code -le 57) {
                    if (($code - 49) -ge $palColors.Count) {
                        throw "Art uses digit '$ch' but -Palette has only $($palColors.Count) color(s)."
                    }
                } elseif ($code -ne 46 -and $code -ne 32) {
                    throw "Unexpected character '$ch' in -Art (use '1'..'9' for colors, '.' or space for transparent)."
                }
            }
        }
    }

    $srcImage = $null
    if ($hasSource) {
        $srcPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Source)
        if (-not (Test-Path -LiteralPath $srcPath)) { throw "Source image not found: $srcPath" }
        $srcImage = [System.Drawing.Image]::FromFile($srcPath)
        Write-Host "  source image: $($srcImage.Width)x$($srcImage.Height) ($(Split-Path -Leaf $srcPath))"
    }

    $interp = [System.Drawing.Drawing2D.InterpolationMode]::NearestNeighbor
    if ($Filter -eq 'Bicubic') { $interp = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic }

    $bitmaps = @{}
    $blobs = @()
    foreach ($s in $sizesResolved) {
        $bmp = New-Object System.Drawing.Bitmap($s, $s, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.InterpolationMode = $interp
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::Half
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::None
        if ($bgColor) { $g.Clear($bgColor) } else { $g.Clear([System.Drawing.Color]::Transparent) }
        if ($hasSource) {
            $ratio = [Math]::Min($s / $srcImage.Width, $s / $srcImage.Height)
            $dw = [int][Math]::Max(1, [Math]::Round($srcImage.Width * $ratio))
            $dh = [int][Math]::Max(1, [Math]::Round($srcImage.Height * $ratio))
            $dx = [int][Math]::Floor(($s - $dw) / 2)
            $dy = [int][Math]::Floor(($s - $dh) / 2)
            $g.DrawImage($srcImage, $dx, $dy, $dw, $dh)
        } else {
            $scale = [Math]::Max(1, [Math]::Min([int][Math]::Floor($s / $artW), [int][Math]::Floor($s / $artH)))
            $ox = [int][Math]::Floor(($s - $artW * $scale) / 2)
            $oy = [int][Math]::Floor(($s - $artH * $scale) / 2)
            $brushes = @{}
            for ($r = 0; $r -lt $artH; $r++) {
                $rowText = $artRows[$r]
                for ($c = 0; $c -lt $artW; $c++) {
                    $code = [int]$rowText[$c]
                    if ($code -lt 49 -or $code -gt 57) { continue }
                    $idx = $code - 49
                    if (-not $brushes.ContainsKey($idx)) { $brushes[$idx] = New-Object System.Drawing.SolidBrush($palColors[$idx]) }
                    $g.FillRectangle($brushes[$idx], [int]($ox + $c * $scale), [int]($oy + $r * $scale), [int]$scale, [int]$scale)
                }
            }
            foreach ($b in $brushes.Values) { $b.Dispose() }
        }
        $g.Dispose()

        $bitmaps[$s] = $bmp
        if ($s -ge 256) { $data = Get-PngBytes $bmp } else { $data = Get-DibBytes $bmp }
        $blobs += [pscustomobject]@{ Size = $s; Data = $data }
    }
    if ($srcImage) { $srcImage.Dispose() }

    # ICO container: ICONDIR + ICONDIRENTRY per image + image data
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$blobs.Count)
    $offset = 6 + 16 * $blobs.Count
    foreach ($b in $blobs) {
        $dim = 0
        if ($b.Size -lt 256) { $dim = $b.Size }
        $bw.Write([byte]$dim); $bw.Write([byte]$dim); $bw.Write([byte]0); $bw.Write([byte]0)
        $bw.Write([uint16]1); $bw.Write([uint16]32)
        $bw.Write([uint32]$b.Data.Length); $bw.Write([uint32]$offset)
        $offset += $b.Data.Length
    }
    foreach ($b in $blobs) { $bw.Write([byte[]]$b.Data) }
    $bw.Flush()
    $icoBytes = $ms.ToArray()
    $bw.Dispose()
    $ms.Dispose()

    $outDir = Split-Path -Parent $outPath
    if ($outDir -and -not (Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
    [System.IO.File]::WriteAllBytes($outPath, $icoBytes)
    Write-Host "==> ICON   : $outPath  ($($icoBytes.Length) bytes; sizes: $($sizesResolved -join ', '))"

    if ($Rc) {
        $rcPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Rc)
        $rcDir = Split-Path -Parent $rcPath
        if ($rcDir) { New-Item -ItemType Directory -Force -Path $rcDir | Out-Null }
        $icoName = Split-Path -Leaf $outPath
        $rcIco = $icoName
        if ($rcDir -and ($rcDir.TrimEnd('\') -ne $outDir.TrimEnd('\'))) { $rcIco = $outPath }
        $utf8 = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($rcPath, "1 ICON `"$rcIco`"`r`n", $utf8)
        Write-Host "==> RC     : $rcPath  (1 ICON `"$rcIco`"; build.ps1 compiles src\*.rc automatically)"
    }

    if ($Preview) {
        $prevPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Preview)
        $prevDir = Split-Path -Parent $prevPath
        if ($prevDir) { New-Item -ItemType Directory -Force -Path $prevDir | Out-Null }
        $cell = 144
        $cols = $sizesResolved.Count
        $sheet = New-Object System.Drawing.Bitmap([int]($cols * $cell), [int]($cell * 2), [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $sg = [System.Drawing.Graphics]::FromImage($sheet)
        $sg.Clear([System.Drawing.Color]::FromArgb(255, 238, 240, 246))
        $dark = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 24, 24, 34))
        $sg.FillRectangle($dark, 0, $cell, [int]($cols * $cell), $cell)
        $dark.Dispose()
        $sg.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::NearestNeighbor
        $sg.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::Half
        for ($i = 0; $i -lt $cols; $i++) {
            $s = $sizesResolved[$i]
            $zoom = [int][Math]::Floor(($cell - 12) / $s)
            if ($zoom -ge 1) {
                $dw = $s * $zoom
                $sg.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::NearestNeighbor
            } else {
                $dw = $cell - 12   # bigger than a cell: shrink it to fit (preview only)
                $sg.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            }
            $x = [int][Math]::Floor($i * $cell + ($cell - $dw) / 2)
            $y1 = [int][Math]::Floor(($cell - $dw) / 2)
            $y2 = [int][Math]::Floor($cell + ($cell - $dw) / 2)
            $sg.DrawImage($bitmaps[$s], $x, $y1, $dw, $dw)
            $sg.DrawImage($bitmaps[$s], $x, $y2, $dw, $dw)
        }
        $sg.Dispose()
        $sheet.Save($prevPath, [System.Drawing.Imaging.ImageFormat]::Png)
        $sheet.Dispose()
        Write-Host "==> PREVIEW: $prevPath  (each size on light and dark background, for README)"
    }

    foreach ($bmp in $bitmaps.Values) { $bmp.Dispose() }
    exit 0
} catch {
    Write-Host ""
    Write-Host "ICON FAILED: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
