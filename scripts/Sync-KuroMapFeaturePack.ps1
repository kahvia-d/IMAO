[CmdletBinding(DefaultParameterSetName = 'Check')]
param(
    [Parameter(ParameterSetName = 'Check')]
    [switch]$Check,
    [Parameter(Mandatory = $true, ParameterSetName = 'Apply')]
    [switch]$Apply,
    [string]$PackId = 'Dreamzhou',
    [ValidateSet('World', 'Tethys', 'Fabricatorium', 'Avinoleum', 'Lahai', 'LowerVault', 'Darkplain', 'TimeRiftRuins', 'MengshuTianluo')]
    [string]$Scene = 'World',
    [int]$State = 8,
    [double]$AnchorWorldX = -6725,
    [double]$AnchorWorldY = -919,
    [double]$TransformOriginX = 2474,
    [double]$TransformOriginY = 1957,
    [double]$TransformScale = 1.205,
    [string]$ReferencePath = '',
    # Treat ReferencePath as a complete game screenshot and crop the minimap
    # with the same geometry used by the runtime before field verification.
    [switch]$ReferenceFullSnapshot,
    # Generates a hash-checked tile/feature package without a real minimap
    # reference. This is useful for broad coverage before field collection,
    # but manifests stay explicitly unverified and the normal test script
    # rejects them unless -AllowUnverified is specified.
    [switch]$SkipReferenceVerification,
    # Public map bounds are irregular. When enabled, only a confirmed HTTP 404
    # is treated as an absent tile; transport failures and other HTTP errors
    # still fail the build.
    [switch]$AllowMissingTiles,
    [ValidateRange(1, 4)]
    [int]$TileRadius = 2,
    [Nullable[int]]$TileMinX = $null,
    [Nullable[int]]$TileMaxX = $null,
    [Nullable[int]]$TileMinY = $null,
    [Nullable[int]]$TileMaxY = $null,
    # 可选的精确瓦片坐标清单（JSON 数组，每项含 x、y）。指定后仅打包清单内的瓦片，
    # 用于大世界（state=8）各区域全量互斥切分，避免外接矩形把相邻区域瓦片重复包进来。
    [string]$TileListPath = '',
    # Explicit tile bounds may cover more than the 5x5 radius default. Regions derived
    # from point extents need up to a few hundred tiles, so the ceiling is a parameter
    # instead of the previous hardcoded 256.
    [ValidateRange(1, 4096)]
    [int]$MaxTiles = 256,
    # A tile archive directory in the layout scripts/Get-MapTileArchive.ps1 writes:
    # <archive>/<state>/<state>_<x>_<y>.png. When set, no network access happens and the
    # build is reproducible from archived bytes alone.
    [string]$TileArchive,
    # A directory of per-floor layered composites written by
    # scripts/New-LayeredTileComposite.ps1 (L<layer>_F<floor>_<state>_<x>_<y>.png). Each
    # file is added as an EXTRA tile at its own coordinate, so one coordinate carries the
    # surface appearance and every floor's layered appearance. Stacking the floors into a
    # single image instead measured 5 near-anchor matches against a real minimap where the
    # per-floor files scored 21, so they must stay separate; see
    # Docs/architecture/LayeredMapFeaturePackPlan.md section 0.
    [string]$LayeredCompositeDir = '',
    # Generation recorded in the manifest. With -TileArchive it defaults to the archive
    # directory name; without it, the value is compared against the live upstream value
    # and a mismatch aborts instead of silently building from another generation.
    [string]$ResourceVersion,
    # Redirect the applied pack out of the repository. Regenerated features are build
    # products: they are published as resource packages, never committed. With an output
    # root, an existing pack in that root is the only inheritance source, so a fresh
    # directory is a clean-slate build.
    [string]$OutputRoot,
    [string]$PaddleLib = $env:IMAO_PADDLE_LIB,
    [string]$OpenCvDir = $env:IMAO_OPENCV_DIR
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$kuroApiHost = 'api.kurobbs.com'
$kuroStaticHost = 'web-static.kurobbs.com'
$tileSize = 1024
$kuroVirtualMapSize = 850.0
$sceneIds = @{ World = 1; Tethys = 2; Fabricatorium = 3; Avinoleum = 4; Lahai = 5; LowerVault = 6; Darkplain = 7; TimeRiftRuins = 8; MengshuTianluo = 9 }
$expectedStates = @{ World = 8; Tethys = 900; Fabricatorium = 905; Avinoleum = 903; Lahai = 906; LowerVault = 902; Darkplain = 909; TimeRiftRuins = 910; MengshuTianluo = 912 }
if (-not $PSBoundParameters.ContainsKey('State')) { $State = $expectedStates[$Scene] }
if ($Scene -ne 'World') {
    if (-not $PSBoundParameters.ContainsKey('PackId')) { $PackId = $Scene }
    if (-not $PSBoundParameters.ContainsKey('AnchorWorldX') -or -not $PSBoundParameters.ContainsKey('AnchorWorldY')) {
        throw 'Independent scenes require explicit anchor coordinates; the World anchor cannot be reused.'
    }
    # Read the runtime definition rather than maintain a second origin table.
    $definitions = Get-Content -LiteralPath (Join-Path $repoRoot 'IMao-Core/src/Coordinate/CoordinateStruct.h') -Raw
    $pattern = '\{\s*' + $sceneIds[$Scene] + '\s*,\s*"' + $Scene + '"\s*,\s*' + $State + '\s*,\s*([-\d.]+)\s*,\s*([-\d.]+)\s*,\s*([-\d.]+)\s*,\s*(true|false)\s*\}'
    $definition = [regex]::Match($definitions, $pattern)
    if (-not $definition.Success) { throw "Cannot resolve runtime transform for $Scene." }
    $invariant = [Globalization.CultureInfo]::InvariantCulture
    $transform = @{
        originX = [double]::Parse($definition.Groups[1].Value, $invariant)
        originY = [double]::Parse($definition.Groups[2].Value, $invariant)
        scale = [double]::Parse($definition.Groups[3].Value, $invariant)
    }
    $calibrations = Get-Content -LiteralPath (Join-Path $repoRoot 'Assets/KuroMap/scene-calibrations.json') -Raw | ConvertFrom-Json
    $calibration = $calibrations.scenes.PSObject.Properties[$Scene]
    # Tile coordinates define a fixed feature frame. A game calibration maps
    # game coordinates into that frame; feeding it back into tile generation
    # would recreate the measured offset on every rebuild.
    $existingManifestPath = if ($OutputRoot) {
        Join-Path ([IO.Path]::GetFullPath($OutputRoot)) "$PackId/manifest.json"
    }
    else { Join-Path $repoRoot "Assets/FeaturesDatas/KuroTilePacks/$PackId/manifest.json" }
    if (Test-Path -LiteralPath $existingManifestPath) {
        $existingManifest = Get-Content -LiteralPath $existingManifestPath -Raw | ConvertFrom-Json
        foreach ($key in @('originX', 'originY', 'scale')) { $transform[$key] = [double]$existingManifest.coordinateTransform.$key }
    }
    if ($definition.Groups[4].Value -eq 'true' -and -not $SkipReferenceVerification -and
        ($null -eq $calibration -or -not $calibration.Value.passed -or $calibration.Value.maxErrorPixels -gt 8)) {
        throw "$Scene requires four-point calibration before building a verified pack."
    }
    if (-not $PSBoundParameters.ContainsKey('TransformOriginX')) { $TransformOriginX = $transform.originX }
    if (-not $PSBoundParameters.ContainsKey('TransformOriginY')) { $TransformOriginY = $transform.originY }
    if (-not $PSBoundParameters.ContainsKey('TransformScale')) { $TransformScale = $transform.scale }
}
if ($State -ne $expectedStates[$Scene]) { throw "State $State does not belong to scene $Scene." }
if ([string]::IsNullOrWhiteSpace($PackId) -or $PackId -notmatch '^[A-Za-z0-9_-]+$') { throw 'PackId must be an ASCII directory name.' }
# Resolve the tile generation before any download. A pinned generation that the public
# host no longer serves must fail here rather than silently building from a different one.
if ($TileArchive) {
    $TileArchive = [IO.Path]::GetFullPath($TileArchive)
    if (-not [IO.Directory]::Exists($TileArchive)) { throw "Tile archive directory does not exist: $TileArchive" }
    if (-not $ResourceVersion) { $ResourceVersion = Split-Path -Leaf $TileArchive }
}
if ($ResourceVersion -and $ResourceVersion -notmatch '^[A-Fa-f0-9]{32}$') {
    throw "ResourceVersion must be a 32-character hex value: $ResourceVersion"
}
if ($ResourceVersion) { $ResourceVersion = $ResourceVersion.ToUpperInvariant() }
if ($TransformScale -le 0 -or [double]::IsNaN($TransformScale) -or [double]::IsInfinity($TransformScale)) { throw 'TransformScale must be finite and positive.' }
foreach ($value in @($AnchorWorldX, $AnchorWorldY, $TransformOriginX, $TransformOriginY)) {
    if ([double]::IsNaN($value) -or [double]::IsInfinity($value)) { throw 'Anchor and origin coordinates must be finite.' }
}

function Assert-KuroUri([string]$Url, [string[]]$AllowedHosts) {
    $uri = [Uri]$Url
    if ($uri.Scheme -ne 'https' -or $AllowedHosts -notcontains $uri.Host) {
        throw "Refusing non-public Kuro map URI: $Url"
    }
}

function Invoke-KuroDownload([string]$Url, [string]$Destination) {
    Assert-KuroUri $Url @($kuroStaticHost)
    $curlOutput = & curl.exe --fail --silent --show-error --location --proto '=https' --tlsv1.2 --connect-timeout 15 --max-time 60 $Url --output $Destination 2>&1
    $exitCode = $LASTEXITCODE
    if ($exitCode -eq 0 -and (Test-Path -LiteralPath $Destination)) { return $true }
    if ($AllowMissingTiles -and $exitCode -eq 22 -and ($curlOutput -match '(?i)\b404\b')) {
        if (Test-Path -LiteralPath $Destination) { [IO.File]::Delete($Destination) }
        Write-Verbose "Kuro map tile is absent (404): $Url"
        return $false
    }
    throw "Download failed: $Url $curlOutput"
}

function Get-KuroResourceVersion([string]$Destination) {
    $url = "https://$kuroApiHost/map/core/config/getMapResource"
    Assert-KuroUri $url @($kuroApiHost)
    & curl.exe --fail --silent --show-error --location --proto '=https' --tlsv1.2 --connect-timeout 15 --max-time 60 -X POST $url -H 'content-type: application/json' -d '{}' --output $Destination
    if ($LASTEXITCODE -ne 0) { throw 'Kuro map resource request failed.' }
    $response = Get-Content -LiteralPath $Destination -Raw | ConvertFrom-Json
    if ($response.code -ne 200 -or [string]::IsNullOrWhiteSpace([string]$response.data)) { throw 'Kuro map resource response was invalid.' }
    $value = [string]$response.data
    if ($value -notmatch '^[A-Fa-f0-9]{32}$') { throw 'Kuro map resource version was invalid.' }
    return $value.ToUpperInvariant()
}

function Assert-MapTilePng([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 24 -or $bytes[0] -ne 0x89 -or $bytes[1] -ne 0x50 -or $bytes[2] -ne 0x4E -or $bytes[3] -ne 0x47 -or $bytes[4] -ne 0x0D -or $bytes[5] -ne 0x0A -or $bytes[6] -ne 0x1A -or $bytes[7] -ne 0x0A) {
        throw "Tile is not a PNG: $Path"
    }
    $width = (([int]$bytes[16] -shl 24) -bor ([int]$bytes[17] -shl 16) -bor ([int]$bytes[18] -shl 8) -bor [int]$bytes[19])
    $height = (([int]$bytes[20] -shl 24) -bor ([int]$bytes[21] -shl 16) -bor ([int]$bytes[22] -shl 8) -bor [int]$bytes[23])
    if ($width -ne $tileSize -or $height -ne $tileSize) { throw "Tile dimensions are not 1024x1024: $Path" }
}

function Write-Utf8Json([object]$Value, [string]$Path) {
    $parent = Split-Path -Parent $Path
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    [IO.File]::WriteAllText($Path, (($Value | ConvertTo-Json -Depth 16) + [Environment]::NewLine), [Text.UTF8Encoding]::new($false))
}

function Get-LocalTileY([double]$KuroY) {
    # The raw URL Y axis is the inverse of Leaflet's screen Y axis. A tile covers
    # y*1024 - pixelY, so the correct tile index uses ceiling instead of floor.
    return [int][Math]::Ceiling(($KuroY / $tileSize) - 0.0000001)
}

$tempRoot = Join-Path ([IO.Path]::GetTempPath()) ('imao-kuro-feature-pack-' + [guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null
    $rawDir = Join-Path $tempRoot 'raw'
    $tileDir = Join-Path $rawDir 'tiles'
    $generatedDir = Join-Path $tempRoot 'generated'
    New-Item -ItemType Directory -Force -Path $tileDir, $generatedDir | Out-Null

    if ($TileArchive) {
        # Reproducible, offline: the archived generation is the source of truth.
        if (-not $ResourceVersion) { throw 'A tile archive requires a resource version.' }
        $resourceVersion = $ResourceVersion
    }
    else {
        $resourceVersion = Get-KuroResourceVersion (Join-Path $rawDir 'resource.json')
        if ($ResourceVersion -and $ResourceVersion -ne $resourceVersion) {
            throw "Pinned resource version $ResourceVersion differs from the live upstream version $resourceVersion. The tile generation changed; re-verify the region registry and recalibrate before building, then archive the new generation with scripts/Get-MapTileArchive.ps1."
        }
    }
    $kuroX = $AnchorWorldX * $tileSize / $kuroVirtualMapSize + $tileSize
    $kuroY = -$AnchorWorldY * $tileSize / $kuroVirtualMapSize
    $centerTileX = [int][Math]::Floor($kuroX / $tileSize)
    $centerTileY = Get-LocalTileY $kuroY
    $explicitTileList = $null
    if (-not [string]::IsNullOrWhiteSpace($TileListPath)) {
        if (-not (Test-Path -LiteralPath $TileListPath -PathType Leaf)) {
            throw "Tile list file does not exist: $TileListPath"
        }
        $rawList = @(Get-Content -LiteralPath $TileListPath -Raw -Encoding UTF8 | ConvertFrom-Json)
        if ($rawList.Count -eq 0) { throw "Tile list file is empty: $TileListPath" }
        $explicitTileList = [Collections.Generic.List[object]]::new()
        $seenCoords = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($entry in $rawList) {
            $tx = [int]$entry.x; $ty = [int]$entry.y
            if ($seenCoords.Add("$tx,$ty")) {
                $explicitTileList.Add([pscustomobject]@{ X = $tx; Y = $ty })
            }
        }
        $explicitTileList = [Collections.Generic.List[object]]::new([object[]]@($explicitTileList | Sort-Object X, Y))
        if (-not $seenCoords.Contains("$centerTileX,$centerTileY")) {
            throw "Explicit tile list must contain the reference anchor tile ($centerTileX, $centerTileY)."
        }
        $minimumTileX = ($explicitTileList | ForEach-Object { $_.X } | Measure-Object -Minimum).Minimum
        $maximumTileX = ($explicitTileList | ForEach-Object { $_.X } | Measure-Object -Maximum).Maximum
        $minimumTileY = ($explicitTileList | ForEach-Object { $_.Y } | Measure-Object -Minimum).Minimum
        $maximumTileY = ($explicitTileList | ForEach-Object { $_.Y } | Measure-Object -Maximum).Maximum
        $usesExplicitBounds = $true
        $requestedTileCount = $explicitTileList.Count
    }
    else {
        $specifiedBounds = @(@($TileMinX, $TileMaxX, $TileMinY, $TileMaxY) |
            Where-Object { $null -ne $_ }).Count
        if ($specifiedBounds -ne 0 -and $specifiedBounds -ne 4) {
            throw 'TileMinX, TileMaxX, TileMinY, and TileMaxY must be specified together.'
        }
        $usesExplicitBounds = $specifiedBounds -eq 4
        $minimumTileX = if ($usesExplicitBounds) { [int]$TileMinX } else { $centerTileX - $TileRadius }
        $maximumTileX = if ($usesExplicitBounds) { [int]$TileMaxX } else { $centerTileX + $TileRadius }
        $minimumTileY = if ($usesExplicitBounds) { [int]$TileMinY } else { $centerTileY - $TileRadius }
        $maximumTileY = if ($usesExplicitBounds) { [int]$TileMaxY } else { $centerTileY + $TileRadius }
        if ($minimumTileX -gt $maximumTileX -or $minimumTileY -gt $maximumTileY) {
            throw 'Explicit tile bounds are inverted.'
        }
        if ($centerTileX -lt $minimumTileX -or $centerTileX -gt $maximumTileX -or
            $centerTileY -lt $minimumTileY -or $centerTileY -gt $maximumTileY) {
            throw 'Explicit tile bounds must contain the reference anchor tile.'
        }
        $requestedTileCount = ($maximumTileX - $minimumTileX + 1) * ($maximumTileY - $minimumTileY + 1)
    }
    if ($requestedTileCount -lt 1 -or $requestedTileCount -gt $MaxTiles) {
        throw "Requested tile bounds contain an unsupported number of tiles: $requestedTileCount (limit $MaxTiles). Raise -MaxTiles or split the region into smaller packs."
    }
    $tiles = [Collections.Generic.List[object]]::new()
    $missingTileCount = 0

    # 根据是否提供精确瓦片清单，生成待打包的瓦片坐标序列
    $requestedCoords = [Collections.Generic.List[object]]::new()
    if ($null -ne $explicitTileList) {
        foreach ($coord in $explicitTileList) { $requestedCoords.Add($coord) }
    }
    else {
        for ($tileX = $minimumTileX; $tileX -le $maximumTileX; ++$tileX) {
            for ($tileY = $minimumTileY; $tileY -le $maximumTileY; ++$tileY) {
                $requestedCoords.Add([pscustomobject]@{ X = $tileX; Y = $tileY })
            }
        }
    }

    foreach ($coord in $requestedCoords) {
        $tileX = $coord.X; $tileY = $coord.Y
        $fileName = "${State}_${tileX}_${tileY}.png"
        $destination = Join-Path $tileDir $fileName
        if ($TileArchive) {
            # A tile the archive records as absent is treated exactly like an
            # upstream 404 so missingTileCount keeps its meaning.
            $archived = Join-Path (Join-Path $TileArchive "$State") $fileName
            if (-not [IO.File]::Exists($archived)) { ++$missingTileCount; continue }
            Copy-Item -LiteralPath $archived -Destination $destination -Force
            Assert-MapTilePng $destination
        }
        else {
            $url = "https://$kuroStaticHost/mcmap/tiles/$resourceVersion/$State/$fileName"
            if (-not (Invoke-KuroDownload $url $destination)) {
                ++$missingTileCount
                continue
            }
            Assert-MapTilePng $destination
        }
        $tiles.Add([ordered]@{
            x = $tileX; y = $tileY; file = "tiles/$fileName"
            sha256 = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
        })
    }
    if ($tiles.Count -eq 0) { throw 'No source tiles were available in the requested bounds.' }

    # Layered appearances: same coordinate, one entry per floor. The builder maps every
    # listed tile into the pack, so duplicates are how one coordinate ends up holding all
    # of them (the runtime only reads features and the reference gate, not this list).
    $layeredTileCount = 0
    if ($LayeredCompositeDir) {
        if (-not (Test-Path -LiteralPath $LayeredCompositeDir -PathType Container)) {
            throw "Layered composite directory does not exist: $LayeredCompositeDir"
        }
        foreach ($file in Get-ChildItem -LiteralPath $LayeredCompositeDir -File -Filter '*.png') {
            $parts = $file.BaseName.Split('_')
            if ($parts.Count -ne 5 -or -not $parts[0].StartsWith('L')) {
                throw "Layered composite file name is not L<layer>_F<floor>_<state>_<x>_<y>.png: $($file.Name)"
            }
            if ([int]$parts[2] -ne $State) { continue }
            $destination = Join-Path $tileDir "layered_$($file.Name)"
            Copy-Item -LiteralPath $file.FullName -Destination $destination -Force
            Assert-MapTilePng $destination
            $tiles.Add([ordered]@{
                x = [int]$parts[3]; y = [int]$parts[4]; file = "tiles/layered_$($file.Name)"
                sha256 = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
            })
            ++$layeredTileCount
        }
        if ($layeredTileCount -eq 0) {
            throw "No layered composite tile for state $State was found in $LayeredCompositeDir."
        }
        Write-Host "Layered appearances added: $layeredTileCount extra tiles at existing coordinates"
    }

    $tileManifest = [ordered]@{
        formatVersion = 1; packId = $PackId; scene = $Scene; sceneId = $sceneIds[$Scene]; resourceVersion = $resourceVersion
        source = [ordered]@{ static = "https://$kuroStaticHost"; state = $State; tileSize = $tileSize; virtualMapSize = $kuroVirtualMapSize }
        coordinateTransform = [ordered]@{ originX = $TransformOriginX; originY = $TransformOriginY; scale = $TransformScale }
        anchorWorldCoordinate = [ordered]@{ x = $AnchorWorldX; y = $AnchorWorldY }
        tileRadius = if ($usesExplicitBounds) { $null } else { $TileRadius }
        tileBounds = [ordered]@{ minX = $minimumTileX; maxX = $maximumTileX; minY = $minimumTileY; maxY = $maximumTileY }
        tiles = @($tiles); missingTileCount = $missingTileCount; layeredTileCount = $layeredTileCount
    }
    if ($Scene -ne 'World' -and $null -ne $calibration -and $calibration.Value.passed) {
        $tileManifest['referenceCoordinateTransform'] = $calibration.Value.coordinateTransform
        if ($null -ne $calibration.Value.PSObject.Properties['minimapScale']) {
            $tileManifest['minimapScale'] = [double]$calibration.Value.minimapScale
        }
    }
    $tileManifestPath = Join-Path $rawDir 'tiles.json'
    Write-Utf8Json $tileManifest $tileManifestPath
    $featurePath = Join-Path $generatedDir 'features.yml'
    $builderReportPath = Join-Path $generatedDir 'builder-report.json'
    # A caller that verifies its reference must pass -ReferencePath explicitly. The old implicit
    # default pointed at the retired DreamzhouCandidate pack; regions now build with
    # -UseShippedReference, which reads each region pack's own reference-minimap.png.
    $referencePath = if ($SkipReferenceVerification) { '' } else { $ReferencePath }
    if (-not $SkipReferenceVerification -and -not (Test-Path -LiteralPath $referencePath)) {
        throw "Missing reference minimap: $referencePath"
    }
    $builderArguments = @{
        TileManifest = $tileManifestPath; Output = $featurePath; Report = $builderReportPath
        PaddleLib = $PaddleLib; OpenCvDir = $OpenCvDir
    }
    if (-not $SkipReferenceVerification) {
        $builderArguments.VerifyReference = $referencePath
        $builderArguments.AnchorWorldX = $AnchorWorldX
        $builderArguments.AnchorWorldY = $AnchorWorldY
        $builderArguments.ReferenceFullSnapshot = $ReferenceFullSnapshot
    }
    & (Join-Path $PSScriptRoot 'Build-KuroMapFeaturePack.ps1') @builderArguments
    if ($LASTEXITCODE -ne 0) { throw "Feature-pack builder failed with exit code $LASTEXITCODE." }

    $builderReport = Get-Content -LiteralPath $builderReportPath -Raw | ConvertFrom-Json
    if ($builderReport.selectedKeypoints -lt 12 -or [string]::IsNullOrWhiteSpace([string]$builderReport.featuresSha256) -or
        (-not $SkipReferenceVerification -and ($null -eq $builderReport.referenceVerification -or -not [bool]$builderReport.referenceVerification.passed))) {
        throw 'Feature-pack builder report did not satisfy minimum validation.'
    }
    if ($layeredTileCount -gt 0 -and (!$builderReport.PSObject.Properties['layerSources'] -or
        @($builderReport.layerSources).Count -ne $layeredTileCount)) {
        throw 'Incomplete layered feature sources. Rebuild KuroMapFeatureBuilder before generating this pack.'
    }
    $referenceVerification = if ($SkipReferenceVerification) {
        [ordered]@{
            skipped = $true; passed = $false; errorPixels = $null
            reason = 'No game minimap reference was supplied; coverage package is not field-verified.'
        }
    }
    else {
        $builderReport.referenceVerification
    }
    if (-not $SkipReferenceVerification) {
        Write-Host "Reference verification: mapKeypoints=$($referenceVerification.mapKeypoints) minimapKeypoints=$($referenceVerification.minimapKeypoints) goodMatches=$($referenceVerification.goodMatches) nearAnchorMatches=$($referenceVerification.nearAnchorMatches) errorPixels=$($referenceVerification.errorPixels)"
    }
    $packManifest = [ordered]@{
        formatVersion = 1; packId = "$($PackId.ToLowerInvariant())-kurotiles"; scene = $Scene; sceneId = $sceneIds[$Scene]; resourceVersion = $resourceVersion
        generatedAtUtc = [DateTime]::UtcNow.ToString('o')
        source = $tileManifest.source; coordinateTransform = $tileManifest.coordinateTransform; anchorWorldCoordinate = $tileManifest.anchorWorldCoordinate
        tileRadius = $tileManifest.tileRadius; tileBounds = $tileManifest.tileBounds
        tiles = @($tiles); missingTileCount = $missingTileCount; layeredTileCount = $layeredTileCount; coordinateBounds = $builderReport.coordinateBounds
        referenceVerification = $referenceVerification
        features = [ordered]@{ file = 'features.yml'; sha256 = [string]$builderReport.featuresSha256; keypointCount = [int]$builderReport.selectedKeypoints; extractedKeypointCount = [int]$builderReport.extractedKeypoints }
    }
    if ($tileManifest.Contains('minimapScale')) { $packManifest['minimapScale'] = $tileManifest.minimapScale }
    if ($Scene -ne 'World' -and (Test-Path -LiteralPath $existingManifestPath) -and
        $null -ne $existingManifest.PSObject.Properties['legacyBaseExclusions']) {
        if ($packManifest.features.sha256 -ne $existingManifest.features.sha256) {
            throw 'Replacement features changed; regenerate and validate legacy feature exclusions before publishing.'
        }
        $packManifest['legacyBaseExclusions'] = $existingManifest.legacyBaseExclusions
    }
    $generatedManifestPath = Join-Path $generatedDir 'manifest.json'
    Write-Utf8Json $packManifest $generatedManifestPath
    # $referenceVerification is an [ordered] dictionary on the skipped path and a
    # PSCustomObject from the builder report otherwise. PSObject.Properties does not
    # expose dictionary keys, so asking it about 'skipped' answered "no" for every
    # unverified pack and the report claimed skipped=False while the manifest said true.
    # A verified report has no 'skipped' key at all, and Set-StrictMode makes reading a
    # missing property an error, so both shapes need their own branch.
    $referenceSkipped = if ($referenceVerification -is [Collections.IDictionary]) {
        [bool]$referenceVerification['skipped']
    }
    elseif ($null -ne $referenceVerification.PSObject.Properties['skipped']) {
        [bool]$referenceVerification.skipped
    }
    else { $false }
    $reportLines = @(
        '# Kuro map feature-pack report', '',
        "- Pack: $($packManifest.packId)",
        "- Kuro resource version: $resourceVersion",
        "- Scene: $Scene (state $State)",
        "- Anchor game coordinate: $AnchorWorldX, $AnchorWorldY",
        "- Tile center: $centerTileX, $centerTileY; bounds: x=$minimumTileX..$maximumTileX, y=$minimumTileY..$maximumTileY",
        "- Tiles validated: $($tiles.Count)",
        "- Tiles absent from the public source: $missingTileCount",
        "- SURF keypoints extracted: $($builderReport.extractedKeypoints)",
        "- SURF keypoints retained: $($builderReport.selectedKeypoints)",
        "- Reference-map verification: passed=$($referenceVerification.passed); skipped=$referenceSkipped; error=$($referenceVerification.errorPixels) pixels",
        "- Feature SHA-256: $($builderReport.featuresSha256)", '',
        'The tiles were downloaded from Kuro public static assets. An unverified coverage pack must be checked against a real minimap before accuracy is claimed.'
    )
    [IO.File]::WriteAllLines((Join-Path $generatedDir 'report.md'), $reportLines, [Text.UTF8Encoding]::new($false))

    $target = if ($OutputRoot) {
        Join-Path ([IO.Path]::GetFullPath($OutputRoot)) $PackId
    }
    else { Join-Path $repoRoot "Assets\FeaturesDatas\KuroTilePacks\$PackId" }
    $existingHash = if (Test-Path -LiteralPath (Join-Path $target 'features.yml')) { (Get-FileHash -LiteralPath (Join-Path $target 'features.yml') -Algorithm SHA256).Hash.ToLowerInvariant() } else { '' }
    $status = if ($existingHash -eq $packManifest.features.sha256) { 'unchanged' } elseif ([string]::IsNullOrWhiteSpace($existingHash)) { 'new' } else { 'changed' }
    Write-Host "Kuro tile feature pack $($PSCmdlet.ParameterSetName): pack=$PackId resource=$resourceVersion tiles=$($tiles.Count) selected=$($builderReport.selectedKeypoints) status=$status"
    Write-Host "Anchor=$AnchorWorldX,$AnchorWorldY -> raw tile center=$centerTileX,$centerTileY bounds=x:$minimumTileX..$maximumTileX y:$minimumTileY..$maximumTileY"

    if ($Apply) {
        New-Item -ItemType Directory -Force -Path $target | Out-Null
        Copy-Item -LiteralPath $featurePath, $generatedManifestPath, (Join-Path $generatedDir 'report.md') -Destination $target -Force
        if ($layeredTileCount -gt 0) {
            # Keep the temporary ledger beside the pack, outside the delivery inventory.
            Copy-Item -LiteralPath $builderReportPath -Destination "$target.layer-sources.json" -Force
        }
        Write-Host "Applied feature pack: $target" -ForegroundColor Green
    }
}
finally {
    if (Test-Path -LiteralPath $tempRoot) { Remove-Item -LiteralPath $tempRoot -Recurse -Force }
}
