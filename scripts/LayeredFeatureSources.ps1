# The sorted tile ledger is a build input, never a runtime asset. The v2 floor
# sidecar stores indices into the exact regional IMF used by visual localization.
function Read-LayeredFeatureSources {
    param([string]$Report, [string]$Pack, [string]$Generation, [int]$Frame,
          [string]$CompositeRoot, [object[]]$Tiles)
    $manifest = Get-Content -LiteralPath (Join-Path $Pack 'manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $src = Get-Content -LiteralPath $Report -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($src.featuresSha256 -ne $manifest.features.sha256 -or $src.selectedKeypoints -ne $manifest.features.keypointCount -or
        $src.resourceVersion -ne $Generation -or $manifest.resourceVersion -ne $Generation -or $manifest.source.state -ne $Frame) {
        throw 'Floor source rows belong to another pack, generation or coordinate frame.'
    }
    foreach ($key in 'originX','originY','scale') {
        if ($src.coordinateTransform.$key -ne $manifest.coordinateTransform.$key) { throw "Pack projection mismatch: $key" }
    }
    if ($src.coordinateTransform.scale -le 0) { throw 'Invalid pack scale.' }
    $imf = [IO.File]::ReadAllBytes((Join-Path $Pack 'features.imf'))
    $count = [int]$src.selectedKeypoints
    $header = [BitConverter]::ToInt32($imf,12)
    $version = [BitConverter]::ToInt32($imf,8)
    if ([Text.Encoding]::ASCII.GetString($imf,0,8) -ne 'IMAOFT01' -or
        !(($version -eq 1 -and $header -eq 116) -or ($version -eq 2 -and $header -eq 136)) -or
        [BitConverter]::ToInt32($imf,20) -ne $count -or $count -lt 1 -or $count -gt 10000000 -or
        [Convert]::ToHexString($imf,$header-64,32) -ne $src.featuresSha256) { throw 'IMF and floor source ledger disagree.' }
    $length = [BitConverter]::ToInt64($imf,36)
    $stream = [IO.MemoryStream]::new($imf,$header,$length,$false)
    if ($version -eq 2) { $stream = [IO.Compression.ZLibStream]::new($stream,[IO.Compression.CompressionMode]::Decompress) }
    $xy = [byte[]]::new(28*$count)
    try {
        $stream.ReadExactly($xy,0,$xy.Length)
        if ($stream.ReadByte() -ne -1) { throw 'Unexpected keypoint data.' }
    } finally { $stream.Dispose() }
    $ledger = @{}
    $seen = [Collections.Generic.HashSet[int]]::new()
    $expected = @{}
    foreach ($spec in $manifest.tiles) {
        if ($spec.file -like 'tiles/layered_*') { $expected.Add($spec.file,$spec) }
    }
    foreach ($source in $src.layerSources) {
        $spec = $expected[$source.file]
        if (!$spec -or $spec.sha256 -ne $source.sha256 -or $spec.x -ne $source.x -or $spec.y -ne $source.y) {
            throw "Invalid tile source $($source.file)"
        }
        if ($source.pixels.Length -ne 2*$source.rows.Length) { throw 'Missing source pixels.' }
        $ledger.Add($source.file,$source)
        foreach ($row in $source.rows) {
            if ($row -isnot [long] -and $row -isnot [int] -or $row -lt 0 -or $row -ge $count -or !$seen.Add($row)) {
                throw "Invalid or duplicate source row $row"
            }
        }
    }
    if ($ledger.Count -ne $expected.Count -or $ledger.Count -ne $Tiles.Count) { throw 'Incomplete layered tile ledger.' }
    foreach ($tile in $Tiles) {
        $name = "tiles/layered_$($tile.file)"
        $source = $ledger[$name]
        if (!$source -or !$expected.ContainsKey($name) -or $source.x -ne $tile.x -or $source.y -ne $tile.y -or
            (Get-FileHash -LiteralPath (Join-Path $CompositeRoot $tile.file) -Algorithm SHA256).Hash -ne $source.sha256) {
            throw "Layer composite does not match the source ledger: $name"
        }
        $expected.Remove($name)
    }
    # Floor composites include a dimmed surface. A detector point found in
    # both sources at the same quarter-pixel is not independent ground evidence.
    # Resolve once in the single pack frame. Retain every descriptor for XY.
    $positions = [Collections.Generic.HashSet[long]]::new()
    $shared = [Collections.Generic.List[int]]::new()
    $round = [MidpointRounding]::AwayFromZero
    $keys = [long[]]::new($count)
    for ($i=0; $i -lt $count; ++$i) {
        $qx = [long][Math]::Round(4.0*[BitConverter]::ToSingle($xy,28*$i),$round)
        $qy = [long][Math]::Round(4.0*[BitConverter]::ToSingle($xy,28*$i+4),$round)
        $keys[$i] = ($qx -shl 32) -bor ($qy -band 0xffffffffL)
        if ($seen.Contains($i)) { [void]$positions.Add($keys[$i]) }
    }
    for ($i=0; $i -lt $count; ++$i) {
        if (!$seen.Contains($i) -and $positions.Contains($keys[$i])) { $shared.Add($i) }
    }
    return @{ Rows=$ledger; Points=$xy; PackTransform=$src.coordinateTransform; Hash=$src.featuresSha256
              Count=$count; Shared=$shared.ToArray() }
}

function Get-LayeredSourceFloor {
    param([hashtable]$Sources, [object[]]$Tiles, [hashtable]$Transform)
    $byRow = [Collections.Generic.SortedDictionary[int,double[]]]::new()
    $pack = $Sources.PackTransform
    foreach ($tile in $Tiles) {
        $source = $Sources.Rows["tiles/layered_$($tile.file)"]
        $i = 0
        foreach ($r in $source.rows) {
            $px = $source.pixels[$i++]
            $py = $source.pixels[$i++]
            if ($px -lt 0 -or $py -lt 0 -or $px -ge 1024 -or $py -ge 1024) { throw "Invalid tile pixel for row $r" }
            $x = (($tile.x - 1)*1024.0 + $px)*850.0/1024.0
            $y = ($py - $tile.y*1024.0)*850.0/1024.0
            $mx = [BitConverter]::ToSingle($Sources.Points,28*$r)
            $my = [BitConverter]::ToSingle($Sources.Points,28*$r+4)
            if ([Math]::Abs($mx-[single]($x*$pack.scale+$pack.originX)) -gt 0.004 -or
                [Math]::Abs($my-[single]($y*$pack.scale+$pack.originY)) -gt 0.004) {
                throw "Source pixel does not project to IMF row $r"
            }
            $byRow.Add($r,@([single]($x*$Transform.scale+$Transform.originX),[single]($y*$Transform.scale+$Transform.originY)))
        }
    }
    if (!$byRow.Count) { throw 'No source descriptors for this floor.' }
    return @{ Rows=[int[]]$byRow.Keys; Points=[double[][]]$byRow.Values }
}
