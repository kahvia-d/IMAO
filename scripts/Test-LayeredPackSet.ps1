# Compare a complete rebuild to a previously validated set of v2 runtime packs.
# Emit evidence only after every region passes. This never stages or edits a pack.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackRoot,
    [Parameter(Mandatory)][string]$ValidatedPackRoot,
    [Parameter(Mandatory)][string]$CompositeRoot,
    [Parameter(Mandatory)][string]$SourceRowsRoot,
    [Parameter(Mandatory)][ValidatePattern('^k[0-9]+$')][string]$Factor
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Read-PackJson([string]$Path) {
    Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json
}
function Get-PackDigest([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Get-LayeredRegions([string]$Root) {
    Get-ChildItem -LiteralPath $Root -Directory | Where-Object {
        Test-Path -LiteralPath (Join-Path $_.FullName 'layered-floors/floor-index.json') -PathType Leaf
    } | Sort-Object Name | Select-Object -ExpandProperty Name
}
$keys = @(Get-LayeredRegions $ValidatedPackRoot)
$rebuilt = @(Get-LayeredRegions $PackRoot)
if (!$keys.Count -or ($keys -join '/') -cne ($rebuilt -join '/')) { throw 'Layered region set mismatch.' }

$regions = foreach ($key in $keys) {
    $pack = Join-Path $PackRoot $key
    $old = Join-Path $ValidatedPackRoot $key
    $ledger = Join-Path $SourceRowsRoot "$key.layer-sources.json"
    $composites = Join-Path $CompositeRoot $key
    $hashes = [ordered]@{}
    foreach ($file in @('manifest.json','features.imf.manifest.json','features.imf',
            'visual-index.imx','visual-index.manifest.json','layered-floors/floor-index.json')) {
        $path = Join-Path $pack $file
        $hashes[$file] = Get-PackDigest $path
        if ($file -notin @('manifest.json','features.imf.manifest.json') -and
            $hashes[$file] -ne (Get-PackDigest (Join-Path $old $file))) {
            throw "Runtime data differs in $key/$file"
        }
    }

    $manifest = Read-PackJson (Join-Path $pack 'manifest.json')
    $prior = Read-PackJson (Join-Path $old 'manifest.json')
    $changes = @()
    if ($manifest.tiles.Count -ne $prior.tiles.Count) { throw "Tile count differs in $key" }
    for ($i = 0; $i -lt $manifest.tiles.Count; ++$i) {
        $tile = $manifest.tiles[$i]
        $reference = $prior.tiles[$i]
        if ($tile.sha256 -cne $reference.sha256) {
            if ($tile.file -cnotlike 'tiles/layered_*') { throw "Surface tile differs in $key/$($tile.file)" }
            $changes += $tile.file
            # Normalize only the reference copy in memory. The rebuilt hashes
            # must still match the actual composite pixels and the row ledger.
            $reference.sha256 = $tile.sha256
        }
    }
    if (($manifest | ConvertTo-Json -Depth 32 -Compress) -cne ($prior | ConvertTo-Json -Depth 32 -Compress)) {
        throw "Unexpected manifest changes in $key"
    }
    $binary = Read-PackJson (Join-Path $pack 'features.imf.manifest.json')
    $priorBinary = Read-PackJson (Join-Path $old 'features.imf.manifest.json')
    foreach ($field in @('descriptorScale','descriptorMinimum','descriptorMaximum','quantizationStep')) {
        if ([single]$binary.$field -ne [single]$priorBinary.$field) { throw "Quantization differs in $key/$field" }
    }
    foreach ($field in @('format','version','deflated','descriptorType','descriptorRows','descriptorColumns',
            'descriptorOffset','keypointCount','payloadSha256','sourceXmlSha256')) {
        if ($binary.$field -cne $priorBinary.$field) { throw "Feature metadata differs in $key/$field" }
    }
    $visual = Read-PackJson (Join-Path $pack 'visual-index.manifest.json')
    if ($binary.fileBytes -ne (Get-Item -LiteralPath (Join-Path $pack 'features.imf')).Length -or
        $binary.uncompressedPayloadBytes -ne 540L * $binary.keypointCount -or
        $visual.sourceSha256 -ne $binary.sourceXmlSha256 -or $visual.sceneId -ne $manifest.sceneId -or
        $visual.featureCount -ne $binary.keypointCount -or $visual.visualIndexSha256 -ne $hashes['visual-index.imx']) {
        throw "Inconsistent feature or visual index metadata in $key"
    }
    $null = & (Join-Path $PSScriptRoot 'Test-KuroMapFeaturePack.ps1') -PackRoot $pack
    $null = & (Join-Path $PSScriptRoot '../Tests/LayeredSources/Test-LayeredFeatureSources.ps1') -PackRoot $pack -CompositeRoot (Join-Path $composites $Factor) -SourceRowsPath $ledger
    $index = Read-PackJson (Join-Path $pack 'layered-floors/floor-index.json')
    [pscustomobject][ordered]@{
        region = $key
        resourceVersion = $manifest.resourceVersion
        floors = $index.floors.Count
        tiles = $manifest.layeredTileCount
        changedSourceTiles = $changes
        referenceManifestSha256 = Get-PackDigest (Join-Path $old 'manifest.json')
        sourceRowsSha256 = Get-PackDigest $ledger
        compositeManifestSha256 = Get-PackDigest (Join-Path $composites 'composite.manifest.json')
        files = $hashes
    }
}
[pscustomobject][ordered]@{ factor = $Factor; regions = @($regions) }
