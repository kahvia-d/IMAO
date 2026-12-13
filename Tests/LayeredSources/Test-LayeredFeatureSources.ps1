# Exercise the real converter output and a few deliberately damaged ledgers.
# Pass a freshly rebuilt layered pack, its composite directory, and the builder report.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackRoot,
    [Parameter(Mandatory)][string]$CompositeRoot,
    [string]$SourceRowsPath = "$PackRoot.layer-sources.json"
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../../scripts/LayeredFeatureSources.ps1')
$index = Get-Content -LiteralPath (Join-Path $PackRoot 'layered-floors/floor-index.json') -Raw | ConvertFrom-Json
$meta = Get-Content -LiteralPath (Join-Path (Split-Path -Parent $CompositeRoot) 'composite.manifest.json') -Raw | ConvertFrom-Json
$tiles = $meta.factors.(Split-Path -Leaf $CompositeRoot).tiles
$report = Get-Content -LiteralPath $SourceRowsPath -Raw | ConvertFrom-Json
$source = Read-LayeredFeatureSources $SourceRowsPath $PackRoot $index.tileResourceVersion $index.frame $CompositeRoot $tiles
if ($index.formatVersion -ne 2 -or $source.Hash -ne $index.sourceSha256 -or
    ($source.Shared -join ',') -ne ($index.sharedSurfaceRows -join ',')) { throw 'Invalid source binding.' }
foreach ($f in $index.floors) {
    $group = @($tiles | Where-Object { $_.floorId -eq $f.floorId -and $_.layerId -eq $f.layerId })
    if (!$group.Count) { throw "Missing floor $($f.floorId)" }
    $calibration = @{}
    foreach ($key in 'originX','originY','scale') { $calibration[$key] = $index.coordinateTransform.$key }
    $actual = Get-LayeredSourceFloor $source $group $calibration
    if (($f.sourceRows -join ',') -ne ($actual.Rows -join ',') -or $f.keypointCount -ne $actual.Points.Length) {
        throw "Source order differs on $($f.floorId)"
    }
}
$temporary = [IO.Path]::GetTempFileName()
function Assert-SourceRejection([string]$pattern) {
    $report | ConvertTo-Json -Depth 10 -Compress | Set-Content -LiteralPath $temporary -Encoding utf8
    try {
        $unexpected = Read-LayeredFeatureSources $temporary $PackRoot $index.tileResourceVersion $index.frame $CompositeRoot $tiles
    } catch {
        if ($_.Exception.Message -match $pattern) { return }
        throw
    }
    throw "Invalid ledger was accepted. Expected $pattern"
}
try {
    $report.featuresSha256 = 'x' * 64
    Assert-SourceRejection 'another pack'
    $report.featuresSha256 = $source.Hash
    $oldScale = $report.coordinateTransform.scale
    $report.coordinateTransform.scale = $oldScale + 0.01
    Assert-SourceRejection 'projection mismatch'
    $report.coordinateTransform.scale = $oldScale
    $tile = $report.layerSources | Where-Object { $_.rows.Count -gt 1 } | Select-Object -First 1
    $tile.rows[1] = $tile.rows[0]
    Assert-SourceRejection 'duplicate source row'
    $tile.rows[1] = $index.sourceCount
    Assert-SourceRejection 'invalid or duplicate source row'
} finally { Remove-Item -LiteralPath $temporary -Force }
Write-Host "Verified $($index.floors.Length) linked floors and rejection of four damaged inputs."
