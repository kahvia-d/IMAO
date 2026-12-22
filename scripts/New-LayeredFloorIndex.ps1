# Build the layered index. A region build supplies its sorted source ledger,
# producing v2 row references and masks without another SURF extraction.
# Standalone legacy builds without a ledger retain the v1 per-floor IMF path.
# For a full rebuild use Invoke-MapRegionRebuild.ps1 -RebuildLayers -Apply.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$RegionId,
    [string]$SourceRoot,
    [string]$CompositeRoot,
    [string]$LayerArchiveRoot,
    [string]$TileArchiveRoot,
    [string]$OutputRoot,
    [string]$SourceRowsPath,
    # Empty means "use the generation the composite was built from" - a hardcoded default silently
    # read the wrong generation for anything archived after the map data was republished.
    [string]$Version = '',
    [ValidateSet('k100', 'k035')]
    [string]$Factor = 'k035'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $SourceRoot) { $SourceRoot = Split-Path -Parent $PSScriptRoot }
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
if (-not $CompositeRoot) { $CompositeRoot = Join-Path $SourceRoot "out/map-regions/composite/$RegionId/$Factor" }
if (-not $LayerArchiveRoot) { $LayerArchiveRoot = Join-Path $SourceRoot 'map-regions/layers' }
if (-not $TileArchiveRoot) { $TileArchiveRoot = Join-Path $SourceRoot 'map-regions/tiles' }
if (-not $OutputRoot) { $OutputRoot = Join-Path $SourceRoot "out/map-regions/packs/$RegionId/layered-floors" }

# The surface tiles are read next to the overlays: a layered map can reuse a piece of the surface
# as its own ground (下层金库's 贵金属与艺术品藏区 draws the plaza in front of the building by
# copying the surface pixels there), and standing on that shared piece puts the player on the
# surface, not inside the layer. Nothing downstream can tell those apart by shape, so the
# comparison is made here, once per tile, and shipped as a second grid.
$tileManifestPath = Join-Path $TileArchiveRoot 'tiles.manifest.json'
if (-not (Test-Path -LiteralPath $tileManifestPath)) { throw "Tile archive manifest is missing: $tileManifestPath" }
$tileManifest = Get-Content -LiteralPath $tileManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json

# The composite manifest names the generation it was built from, and that is the one this step must
# read the overlays and the surface tiles from: both live under <root>/<generation>/<frame>/, and a
# frame archived later sits at a newer generation than the tile manifest's default (梦枢天罗 at
# 13CCF… vs B50F…). -Version still overrides, and has to agree.
$compositeManifestPath = Join-Path (Split-Path -Parent $CompositeRoot) 'composite.manifest.json'
if (-not (Test-Path -LiteralPath $compositeManifestPath)) {
    throw "Composite manifest is missing: $compositeManifestPath (run scripts/New-LayeredTileComposite.ps1 first)."
}
$compositeManifest = Get-Content -LiteralPath $compositeManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
$compositeVersion = [string]$compositeManifest.tileResourceVersion
if ($compositeVersion -notmatch '^[A-Fa-f0-9]{32}$') { throw "Composite manifest records an invalid generation: $compositeVersion" }
$tileVersion = if ($Version) { $Version.ToUpperInvariant() } else { $compositeVersion }
if ($tileVersion -notmatch '^[A-Fa-f0-9]{32}$') { throw "Tile generation is invalid: $tileVersion" }
if ($tileVersion -ne $compositeVersion) {
    throw "The composite for $RegionId was built from $compositeVersion, not from the requested $tileVersion; rebuild the composite instead of mixing generations."
}
$tileRoot = Join-Path $TileArchiveRoot $tileVersion

$packRoot = Split-Path -Parent $OutputRoot
if (!$SourceRowsPath -and (Test-Path -LiteralPath "$packRoot.layer-sources.json")) {
    $SourceRowsPath = "$packRoot.layer-sources.json"
}
if (!$SourceRowsPath) {
    $builder = Join-Path $SourceRoot 'x64/RelWithDebInfo/KuroMapFeatureBuilder.exe'
    $converter = Join-Path $SourceRoot 'x64/Release/IMaoFeatureConverter.exe'
    foreach ($tool in $builder, $converter) {
        if (-not (Test-Path -LiteralPath $tool)) { throw "Missing tool: $tool (build it first)." }
    }
    $env:PATH = (Join-Path $SourceRoot 'x64/Release') + ';' + $env:PATH
}

$factorNode = $compositeManifest.factors.PSObject.Properties[$Factor]
if ($null -eq $factorNode) {
    throw "The composite manifest has no '$Factor' factor. Available: $(($compositeManifest.factors.PSObject.Properties.Name) -join ', ')"
}
$tiles = @($factorNode.Value.tiles)
if ($tiles.Count -eq 0) { throw "The composite manifest has no tiles for $Factor." }

$state = [int]$compositeManifest.frame
if ($SourceRowsPath) {
    . (Join-Path $PSScriptRoot 'LayeredFeatureSources.ps1')
    $sources = Read-LayeredFeatureSources $SourceRowsPath $packRoot $tileVersion $state $CompositeRoot $tiles
}

# Scene name and runtime scene id come from the region registry and its shipped pack: the
# builder refuses a frame that does not belong to the scene it is told to build.
$registry = Get-Content -LiteralPath (Join-Path $SourceRoot 'map-regions/regions.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$regionRecord = @($registry.regions | Where-Object { $_.id -eq $RegionId })
if ($regionRecord.Count -ne 1) { throw "Region '$RegionId' is not in the registry exactly once." }
$scene = [string]$regionRecord[0].scene
# The footprint grid and the scope centre are both expressed as map coordinates, and each frame has
# its own origin: World is (2474,1957) @1.205 while 下层金库 is (-3.5,-2.5) @1.2053 and 隐海试验场 is
# (7437,13783). Hardcoding World's numbers made every non-World index test containment against a
# point belonging to another map entirely, so no floor ever contained the player there. The resolver
# (and the guard that refuses that build) lives in scripts/SceneCoordinateTransform.ps1.
. (Join-Path $PSScriptRoot 'SceneCoordinateTransform.ps1')
$sceneTransform = Get-SceneCoordinateTransform -SourceRoot $SourceRoot -Frame $state -Scene $scene
$originX = $sceneTransform.OriginX; $originY = $sceneTransform.OriginY; $scale = $sceneTransform.Scale
$transform = @{ originX = $originX; originY = $originY; scale = $scale;
    virtualMapSize = 850.0; tileSize = 1024 }
Write-Host ("  scene transform: origin=({0},{1}) scale={2} source={3}" -f `
        [math]::Round($originX, 3), [math]::Round($originY, 3), [math]::Round($scale, 5), $sceneTransform.Source)
$sceneId = 1
foreach ($candidate in (Join-Path $SourceRoot 'Assets/FeaturesDatas/KuroTilePacks'), (Join-Path $SourceRoot "out/map-regions/packs/$RegionId")) {
    $manifestPath = Join-Path $candidate "$RegionId/manifest.json"
    if ($RegionId -eq (Split-Path -Leaf $candidate)) { $manifestPath = Join-Path $candidate 'manifest.json' }
    if (Test-Path -LiteralPath $manifestPath) {
        $sceneId = [int](Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json).sceneId
        break
    }
}
Write-Host "Region $RegionId builds in scene '$scene' (sceneId=$sceneId), frame $state"

# Coarse "is the player standing inside this floor's cave" mask: the overlay's alpha
# downsampled to a 64x64 grid per tile (16 px cells), written as hex. The classifier's vote
# count alone is not enough - on a real 眠龙庭·上层 position it scored 4-11 against a
# threshold of 10 while surface frames reach 6 - but the floors' footprints barely overlap
# (IoU 13.7% between 上层 and 下层 on the same tile), so containment separates them.
$gridSize = 64
$cell = 1024 / $gridSize

Add-Type -AssemblyName System.Drawing

# Which of each floor's descriptors came from the layer's own art rather than the surface base plate
# the composite carries underneath it. Shipped alongside the descriptors so the runtime can decide a
# floor on the part of the vote that says anything about the floor's identity.
. (Join-Path $PSScriptRoot 'LayeredOwnArtMask.ps1')

# A cell counts as shared when most of its opaque pixels are the surface tile's own pixels: the
# layered map copied that piece instead of drawing its own. Measured across all 161 layered tiles
# of the game the population is bimodal - 86.9% of opaque cells are clearly the layer's own art
# (<=30% match) and 8.5% clearly shared (>=70%), with only 4.7% in between - so one threshold
# works for every region, including maps released later, and no per-region tuning is involved.
function Get-SharedHex([string]$overlayPath, [string]$surfacePath) {
    $bytes = New-Object byte[] ($gridSize * $gridSize)
    if (Test-Path -LiteralPath $surfacePath) {
        $overlay = [System.Drawing.Bitmap]::FromFile($overlayPath)
        $surface = [System.Drawing.Bitmap]::FromFile($surfacePath)
        try {
            for ($gy = 0; $gy -lt $gridSize; ++$gy) {
                for ($gx = 0; $gx -lt $gridSize; ++$gx) {
                    $opaque = 0; $same = 0
                    foreach ($dy in 4, 12) {
                        foreach ($dx in 4, 12) {
                            $x = [int]($gx * $cell + $dx); $y = [int]($gy * $cell + $dy)
                            if ($x -ge $overlay.Width -or $y -ge $overlay.Height) { continue }
                            $o = $overlay.GetPixel($x, $y)
                            if ($o.A -le 8) { continue }
                            $opaque++
                            $s = $surface.GetPixel($x, $y)
                            if ([Math]::Abs($o.R - $s.R) + [Math]::Abs($o.G - $s.G) + [Math]::Abs($o.B - $s.B) -le 30) { $same++ }
                        }
                    }
                    $bytes[$gy * $gridSize + $gx] = if ($opaque -gt 0 -and $same * 10 -ge $opaque * 7) { 1 } else { 0 }
                }
            }
        }
        finally { $overlay.Dispose(); $surface.Dispose() }
    }
    $hex = New-Object System.Text.StringBuilder ($gridSize * $gridSize / 4)
    for ($i = 0; $i -lt $bytes.Length; $i += 4) {
        $nibble = $bytes[$i] -bor ($bytes[$i + 1] -shl 1) -bor ($bytes[$i + 2] -shl 2) -bor ($bytes[$i + 3] -shl 3)
        [void]$hex.Append('0123456789abcdef'[$nibble])
    }
    return $hex.ToString()
}

function Get-OccupancyHex([string]$overlayPath) {    $bitmap = [System.Drawing.Bitmap]::FromFile($overlayPath)
    $bytes = New-Object byte[] ($gridSize * $gridSize)
    for ($gy = 0; $gy -lt $gridSize; ++$gy) {
        for ($gx = 0; $gx -lt $gridSize; ++$gx) {
            $opaque = 0
            for ($y = [int]($gy * $cell); $y -lt [int](($gy + 1) * $cell) -and $opaque -eq 0; $y += 4) {
                for ($x = [int]($gx * $cell); $x -lt [int](($gx + 1) * $cell); $x += 4) {
                    if ($bitmap.GetPixel($x, $y).A -gt 8) { $opaque = 1; break }
                }
            }
            $bytes[$gy * $gridSize + $gx] = $opaque
        }
    }
    $bitmap.Dispose()
    $hex = New-Object System.Text.StringBuilder ($gridSize * $gridSize / 4)
    for ($i = 0; $i -lt $bytes.Length; $i += 4) {
        $nibble = $bytes[$i] -bor ($bytes[$i + 1] -shl 1) -bor ($bytes[$i + 2] -shl 2) -bor ($bytes[$i + 3] -shl 3)
        [void]$hex.Append('0123456789abcdef'[$nibble])
    }
    return $hex.ToString()
}

$groups = $tiles | Group-Object { "L$($_.layerId)|$($_.floorId)" }
Write-Host ("Region {0}: {1} floor groups over {2} composite tiles ({3})" -f $RegionId, $groups.Count, $tiles.Count, $Factor)

New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null
$work = Join-Path $SourceRoot 'out/map-regions/floor-index-work'
if (!$SourceRowsPath) { New-Item -ItemType Directory -Force -Path $work | Out-Null }

$entries = New-Object System.Collections.ArrayList
$alphaCache = @{}
foreach ($group in $groups | Sort-Object Name) {
    $first = $group.Group[0]
    $layerId = [int]$first.layerId
    $floorId = [string]$first.floorId
    $tag = "L${layerId}_F$($floorId -replace '/','-')"
    if ($SourceRowsPath) {
        $sourceFloor = Get-LayeredSourceFloor $sources $group.Group $transform
        $keypoints = $sourceFloor.Rows.Length
        $maskPoints = $sourceFloor.Points
    } else {
        $floorDir = Join-Path $work $tag
        $tileDir = Join-Path $floorDir 'tiles'
        New-Item -ItemType Directory -Force -Path $tileDir | Out-Null
        $specs = foreach ($tile in $group.Group) {
            $source = Join-Path $CompositeRoot $tile.file
            if (-not (Test-Path -LiteralPath $source)) { throw "Composite tile is missing: $source" }
            $link = Join-Path $tileDir $tile.file
            if (Test-Path -LiteralPath $link) { Remove-Item -LiteralPath $link -Force }
            try { New-Item -ItemType HardLink -Path $link -Target $source -ErrorAction Stop | Out-Null }
            catch { Copy-Item -LiteralPath $source -Destination $link -Force }
            [ordered]@{ x = [int]$tile.x; y = [int]$tile.y; file = "tiles/$($tile.file)"
                sha256 = (Get-FileHash -LiteralPath $link -Algorithm SHA256).Hash.ToLowerInvariant() }
        }
        # The builder validates the frame against the scene, so a layered map in 泰缇斯之底 (frame
        # 900) cannot be built as 'World' any more than 今州's can be built as 'Tethys'. The region
        # registry names the scene; the shipped pack for the region is the authority on its runtime
        # scene id.
        $manifest = [ordered]@{
            formatVersion = 1; packId = "$RegionId-floor-$tag"; resourceVersion = $tileVersion
            scene = $scene; sceneId = $sceneId
            source = [ordered]@{ static = 'https://web-static.kurobbs.com'; state = $state; tileSize = 1024; virtualMapSize = 850.0 }
            coordinateTransform = [ordered]@{ originX = $originX; originY = $originY; scale = $scale }
            tiles = @($specs)
        }
        $manifestPath = Join-Path $floorDir 'manifest.json'
        [IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
        $features = Join-Path $floorDir 'features.yml'
        $report = Join-Path $floorDir 'report.json'
        $stdout = & $builder --input $manifestPath --output $features --report $report 2>&1
        if ($LASTEXITCODE -ne 0) { throw "Floor index build failed for $tag`: $($stdout -join ' ')" }
        $keypoints = [int](Get-Content -LiteralPath $report -Raw | ConvertFrom-Json).extractedKeypoints
        $imf = Join-Path $OutputRoot "$tag.imf"
        $imfManifest = Join-Path $OutputRoot "$tag.imf.manifest.json"
        & $converter $features $imf $imfManifest | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Floor index conversion failed for $tag." }
        # Read the keypoints back out of the .imf rather than out of features.yml: the mask is indexed by
        # descriptor position, so it has to be built from the same file, in the same order, that the
        # runtime loads. (The two agree today - verified element-wise for jinzhou on 2026-09-26 - but that
        # is the converter's behaviour to keep, not something this script should depend on.)
        $maskPoints = Read-ImfKeypoints -Path $imf
    }
    # The occupancy and shared grids are computed here rather than further down because the own-art
    # mask needs `shared`: ground the layer copied from the surface is not art the layer drew, and
    # counting it as such put the whole-game false-positive rate at 68% for 下层金库 and 19% for
    # 拉海洛 (measured 2026-09-26, out/sweep-report.txt).
    $tileOverlays = @{}
    $tileOccupancy = @{}
    $tileShared = @{}
    foreach ($tile in $group.Group) {
        $key = "$([int]$tile.x),$([int]$tile.y)"
        if ($tileOverlays.ContainsKey($key)) { throw "Duplicate composite cell $tag $key" }
        $overlayPath = if ($tile.overlay -like 'merged/*') {
            Join-Path (Split-Path -Parent $CompositeRoot) $tile.overlay
        } else {
            Join-Path $LayerArchiveRoot "$tileVersion/$state/$($tile.overlay)"
        }
        if (-not (Test-Path -LiteralPath $overlayPath)) { throw "Missing overlay for $tag $key at $overlayPath" }
        $surfacePath = Join-Path $tileRoot "$state/${state}_$([int]$tile.x)_$([int]$tile.y).png"
        $tileOverlays[$key] = $overlayPath
        $tileOccupancy[$key] = Get-OccupancyHex $overlayPath
        $tileShared[$key] = Get-SharedHex $overlayPath $surfacePath
    }
    $ownMask = $null
    if ($tileOverlays.Count -gt 0) {
        $ownMask = Get-OwnArtMask -Points $maskPoints -Transform $transform `
            -TileOverlays $tileOverlays -AlphaCache $alphaCache -TileSharedGrids $tileShared -GridSize $gridSize
    }
    if ($SourceRowsPath -and ($null -eq $ownMask -or $ownMask.Total -ne $keypoints -or $tileOverlays.Count -ne $group.Count)) {
        throw "Incomplete layered mask for $tag"
    }
    $entry = [ordered]@{
        layerId = $layerId; floorId = $floorId
        layerName = [string]$first.layerName; floorName = [string]$first.floorName
        keypointCount = $keypoints
        ownMask = $(if ($null -ne $ownMask) { $ownMask.Hex } else { '' })
        ownMaskKeypoints = $(if ($null -ne $ownMask) { $ownMask.Total } else { 0 })
        tiles = @($group.Group | ForEach-Object {
            $key = "$([int]$_.x),$([int]$_.y)"
            [ordered]@{ x = [int]$_.x; y = [int]$_.y
                occupancy = $(if ($tileOccupancy.ContainsKey($key)) { $tileOccupancy[$key] } else { '' })
                shared = $(if ($tileShared.ContainsKey($key)) { $tileShared[$key] } else { '' }) }
        })
    }
    if ($SourceRowsPath) { $entry.sourceRows = $sourceFloor.Rows }
    else { $entry.file = "$tag.imf" }
    [void]$entries.Add($entry)
    $ownShare = if ($null -ne $ownMask -and $ownMask.Total -gt 0) { 100.0 * $ownMask.Own / $ownMask.Total } else { 0 }
    Write-Host ("  {0,-16} {1,-22} keypoints={2,6}  ownArt={3,6} ({4,5:N1}%)  copiedDropped={5,5}  tiles={6}" -f `
            $tag, $first.floorName, $keypoints, $(if ($null -ne $ownMask) { $ownMask.Own } else { 0 }), $ownShare,
        $(if ($null -ne $ownMask) { $ownMask.Copied } else { 0 }), $group.Count)
}

# Whether each floor's map is open to the surface ("开放分层地图": 星炬学院 - the player walks in from
# the surface and the ground floor IS that surface) or enclosed (a cave / underground ruin / building
# interior). It is what decides whether the runtime hides the surface's collectibles while the player
# stands on the floor, so it is written here, at build time, next to the footprint grids it is derived
# from. See scripts/LayeredSurfaceAccess.ps1 for the rule and the evidence.
. (Join-Path $PSScriptRoot 'LayeredSurfaceAccess.ps1')
$entranceLayers = @(Get-LayeredMapEntranceLayers -SourceRoot $SourceRoot -Frame $state)
$groundCopied = @{}
foreach ($entry in $entries) {
    if ([int]("$($entry.floorId)".Split('/')[0]) -ne -1) { continue }
    $groundCopied[[int]$entry.layerId] = Get-LayeredFloorCopiedFraction -Floor $entry -GridSize $gridSize
}
foreach ($entry in $entries) {
    $layerId = [int]$entry.layerId
    $ground = if ($groundCopied.ContainsKey($layerId)) { [double]$groundCopied[$layerId] } else { 0.0 }
    $resolved = Resolve-LayeredSurfaceAccess -Region $RegionId -LayerId $layerId -FloorId ([string]$entry.floorId) `
        -LayerGroundCopiedFraction $ground -HasEntrance ($entranceLayers -contains $layerId)
    $entry.surfaceAccess = $resolved.Access
    $entry.surfaceAccessReason = $resolved.Reason
    if ($resolved.Access -eq 'open') {
        Write-Host ("  open to the surface: {0} {1} ({2})" -f $entry.floorId, $entry.floorName, $resolved.Reason)
    }
}

$index = [ordered]@{
    formatVersion = 1
    regionId = $RegionId
    frame = $state
    baseFactor = [double]$factorNode.Value.baseFactor
    tileResourceVersion = $tileVersion
    # Needed to turn a runtime map coordinate into a tile pixel when testing the footprints.
    coordinateTransform = [ordered]@{ originX = $originX; originY = $originY; scale = $scale; virtualMapSize = 850.0; tileSize = 1024 }
    gridSize = $gridSize
    generatedAtUtc = [DateTime]::UtcNow.ToString('o')
    floors = @($entries)
}
if ($SourceRowsPath) {
    $index.formatVersion = 2
    $index.sourceSha256 = $sources.Hash
    $index.sourceCount = $sources.Count
    $index.sharedSurfaceRows = $sources.Shared
    $index.sourceTransform = $sources.PackTransform
}
$indexPath = Join-Path $OutputRoot 'floor-index.json'
[IO.File]::WriteAllText($indexPath, (($index | ConvertTo-Json -Depth 8 -Compress:([bool]$SourceRowsPath)) + [Environment]::NewLine), [Text.UTF8Encoding]::new($false))
Write-Host "Floor index: $indexPath" -ForegroundColor Green
