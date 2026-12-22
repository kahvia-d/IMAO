# Old archives put the floor directly under the group. Starting with World 4.0 an
# extra asset directory distinguishes multiple transparent fragments of one cell.
function Assert-LayeredTilePath([string]$Path) {
    if ($Path -cnotmatch '\A/[0-9]+/(?:T_MapSubTiles_[A-Za-z0-9_-]+/)?-?[0-9]+/-?[0-9]+_-?[0-9]+\.png\z') {
        throw "Unexpected layer tile path: $Path"
    }
}

function Merge-LayeredTileFragments([string[]]$Paths, [string]$Destination) {
    Add-Type -AssemblyName System.Drawing
    if ($Paths.Count -lt 2) { throw 'Expected multiple fragments of a single floor tile.' }
    $result = [Drawing.Bitmap]::new(1024, 1024, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $pixels = 0
    try {
        foreach ($path in ($Paths | Sort-Object -CaseSensitive)) {
            $part = [Drawing.Bitmap]::new($path)
            try {
                if ($part.Width -ne 1024 -or $part.Height -ne 1024) { throw "Invalid overlay size: $path" }
                for ($y = 0; $y -lt 1024; $y++) {
                    for ($x = 0; $x -lt 1024; $x++) {
                        $color = $part.GetPixel($x,$y)
                        if (!$color.A) { continue }
                        if ($result.GetPixel($x,$y).A) { throw "Overlapping layer fragments at ($x,$y): $path" }
                        $result.SetPixel($x,$y,$color)
                        ++$pixels
                    }
                }
            } finally { $part.Dispose() }
        }
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $Destination))
        $result.Save("$Destination.tmp", [Drawing.Imaging.ImageFormat]::Png)
        Move-Item -LiteralPath "$Destination.tmp" -Destination $Destination -Force
    } finally { $result.Dispose() }
    return $pixels
}
