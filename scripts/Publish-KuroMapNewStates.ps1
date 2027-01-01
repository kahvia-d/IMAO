[CmdletBinding(DefaultParameterSetName = 'Check')]
param(
    [Parameter(ParameterSetName = 'Check')]
    [switch]$Check,
    [Parameter(Mandatory = $true, ParameterSetName = 'Apply')]
    [switch]$Apply,
    [switch]$ReplacePublished
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# This intentionally publishes only files that did not exist before this feature:
# the external runtime lists and one additive filter list.  It never overwrites
# the global Kuro snapshot, icon manifest, or existing scene resources.  It is how
# every scene the full sync stages (supported = $false) reaches the runtime.
$repoRoot = Split-Path -Parent $PSScriptRoot
$mapRoot = Join-Path $repoRoot 'Assets\KuroMap'
. (Join-Path $PSScriptRoot 'KuroMapSnapshotBaselines.ps1')
$snapshot = Assert-KuroMapSnapshotBaseline $mapRoot
# The expected counts are the review gate: this script refuses to publish when an
# upstream resync changes a state's shape, so the new snapshot is looked at first.
$routes = [ordered]@{
    '902' = [ordered]@{ scene = 'LowerVault';     itemTypes = 37; points = 238 }
    '909' = [ordered]@{ scene = 'Darkplain';      itemTypes = 48; points = 706 }
    '910' = [ordered]@{ scene = 'TimeRiftRuins';  itemTypes = 9;  points = 59 }
    '912' = [ordered]@{ scene = 'MengshuTianluo'; itemTypes = $snapshot.MengshuTypes; points = $snapshot.MengshuPoints }
}
. (Join-Path $PSScriptRoot 'KuroMapPointCatalog.ps1')

function Write-Utf8Json([object]$Value, [string]$Path) {
    $text = $Value | ConvertTo-Json -Depth 100
    [IO.File]::WriteAllText($Path, $text + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
}

$runtimeData = [ordered]@{}
$catalogEntries = Get-KuroPointCatalog (Join-Path $mapRoot 'catalogs')
$allRuntimeIds = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
$itemScenes = [ordered]@{}
foreach ($stateId in $routes.Keys) {
    $statePath = Join-Path $mapRoot "states\state-$stateId.json"
    $catalogPath = Join-Path $mapRoot "catalogs\catalog-$stateId.json"
    if (-not (Test-Path -LiteralPath $statePath) -or -not (Test-Path -LiteralPath $catalogPath)) {
        throw "State $stateId is not archived locally; run the full synchronized snapshot before publishing it."
    }
    $normalized = Convert-PositionsForRuntime @((Get-Content -LiteralPath $statePath -Raw -Encoding UTF8 | ConvertFrom-Json)) $stateId $catalogEntries
    $pointCount = @($normalized | ForEach-Object { @($_.location).Count } | Measure-Object -Sum).Sum
    if ($normalized.Count -ne $routes[$stateId].itemTypes -or [int]$pointCount -ne $routes[$stateId].points) {
        throw "State $stateId count changed: expected $($routes[$stateId].itemTypes)/$($routes[$stateId].points), got $($normalized.Count)/$pointCount. Refresh and review the snapshot first."
    }
    foreach ($item in $normalized) {
        $itemId = [string]$item.id
        $null = $allRuntimeIds.Add($itemId)
        if (-not $itemScenes.Contains($itemId)) { $itemScenes[$itemId] = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal) }
        $null = $itemScenes[$itemId].Add([string]$routes[$stateId].scene)
    }
    $runtimeData[$routes[$stateId].scene] = $normalized
    Write-Host "Validated state $stateId ($($routes[$stateId].scene)): $($normalized.Count) item types, $pointCount points."
}

$filterItems = [ordered]@{}
foreach ($id in @($allRuntimeIds | Sort-Object)) {
    $entry = $catalogEntries[$id]
    $category = "Kuro Map New States - $($entry.category)"
    $name = $entry.name
    if (-not $filterItems.Contains($category)) { $filterItems[$category] = [ordered]@{} }
    $filterItems[$category][$id] = [ordered]@{ 'zh-CN' = $name; 'en-US' = $id }
}

$runtimeDirectory = Join-Path $mapRoot 'runtime'
$filterPath = Join-Path $mapRoot 'new-state-filter-items.json'
$sceneMapPath = Join-Path $mapRoot 'new-state-item-scenes.json'
$sceneMap = [ordered]@{ formatVersion = 1; items = [ordered]@{} }
foreach ($itemId in @($itemScenes.Keys | Sort-Object)) { $sceneMap.items[$itemId] = @($itemScenes[$itemId] | Sort-Object) }
$targets = @($filterPath, $sceneMapPath)
foreach ($scene in $runtimeData.Keys) { $targets += Join-Path $runtimeDirectory "itemsData_$scene.json" }
foreach ($target in $targets) {
    if ($Apply -and (Test-Path -LiteralPath $target) -and -not $ReplacePublished) {
        throw "Refusing to overwrite existing publication file: $target"
    }
}

Write-Host "New-state publication $($PSCmdlet.ParameterSetName): files=$($targets.Count) filters=$($allRuntimeIds.Count)"
if ($Apply) {
    New-Item -ItemType Directory -Force -Path $runtimeDirectory | Out-Null
    foreach ($scene in $runtimeData.Keys) {
        Write-Utf8Json $runtimeData[$scene] (Join-Path $runtimeDirectory "itemsData_$scene.json")
    }
    Write-Utf8Json $filterItems $filterPath
    Write-Utf8Json $sceneMap $sceneMapPath
    Write-Host "Published $($runtimeData.Count) additive runtime lists, one filter list, and one scene mapping." -ForegroundColor Green
}
