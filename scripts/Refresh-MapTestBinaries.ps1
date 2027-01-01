# Refreshes the maptest run root's binaries from the build output, WITHOUT rebuilding the tree.
#
# Why this exists instead of just re-running New-MapTestTree.ps1
# -------------------------------------------------------------
# New-MapTestTree.ps1 rebuilds `Assets/` from scratch: it links the shared tree and then REPLACES
# every pack named in -PackRegionId with the one under `out/map-regions/packs/<region>`. Those
# rebuilt packs are older than the layered-floor indices that live in the shared Assets tree, so
# re-running it installs a `floor-index.json` with no own-art mask over the good one - which silently
# turns the layered-floor fix off in exactly the tree you are testing it in. (It also cannot be run
# without -PackRegionId, because that parameter is mandatory.)
#
# This script copies only binaries, and only the ones that actually differ, so `Assets/` - including
# the deliberately absent Assets/Updates/baseline-files.json of the no-base test tree - is left as it
# is. Model/runtime payloads are materialized and hash-checked so diagnostic-directory cleanup
# cannot disable OCR. Layer files listed in the test snapshot must match its
# inventory. Other layer data is synced from the shared tree as before.
#
#   pwsh -File scripts\Refresh-MapTestBinaries.ps1              # copy, then report
#   pwsh -File scripts\Refresh-MapTestBinaries.ps1 -DryRun      # report only
#
# Launch the result with (administrator, game running; any client aspect ratio, the HUD crops follow
# the game's own scale and anchors):
#   out\map-test\IMao-WinUI.exe

[CmdletBinding()]
param(
    [string]$SourceRoot,
    [string]$RunRoot,
    [string]$BinaryRoot,
    [switch]$DryRun,
    # An independently staged pack set can have a different floor-index format.
    [string]$LayerSourceRoot
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $SourceRoot) { $SourceRoot = Split-Path -Parent $PSScriptRoot }
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
if (-not $RunRoot) { $RunRoot = Join-Path $SourceRoot 'out/map-test' }
if (-not $BinaryRoot) { $BinaryRoot = Join-Path $SourceRoot 'x64/Release' }
$BinaryRoot = [IO.Path]::GetFullPath($BinaryRoot)
$packsRoot = Join-Path $RunRoot 'Assets/FeaturesDatas/KuroTilePacks'
if (-not $LayerSourceRoot) { $LayerSourceRoot = $SourceRoot }
$LayerSourceRoot = [IO.Path]::GetFullPath($LayerSourceRoot)
$sharedPacksRoot = Join-Path $LayerSourceRoot 'Assets/FeaturesDatas/KuroTilePacks'
if ($LayerSourceRoot -ne $SourceRoot -and -not (Test-Path -LiteralPath $sharedPacksRoot -PathType Container)) {
    throw "Missing staged layer source: $sharedPacksRoot"
}

if (-not (Test-Path -LiteralPath $RunRoot)) { throw "run root does not exist: $RunRoot" }
if (-not (Test-Path -LiteralPath $binaryRoot)) { throw "build output does not exist: $binaryRoot" }

# A framework-dependent build must never reach this tree. `IMao-WinUI.csproj` sets neither
# <SelfContained> nor <RuntimeIdentifier>, so a plain `dotnet build -r win-x64` - the command you reach
# for just to check that a change compiles - writes a runtimeconfig.json whose only framework entry is
# Microsoft.NETCore.App. Copying it (plus the trimmed deps.json) over the run root replaces the
# self-contained pair and the client dies at startup with "You must install or update .NET". That has
# happened four times, each time because a throwaway compile-check build landed in x64/Release - the
# fourth on 2026-09-26 came from a build run only to verify a one-line change, which then got copied
# into the run root by this very script. So refuse the source outright instead of trusting the copies.
$runtimeConfigPath = Join-Path $binaryRoot 'IMao-WinUI.runtimeconfig.json'
if (-not (Test-Path -LiteralPath $runtimeConfigPath)) { throw "no runtimeconfig.json in $binaryRoot; build IMao-WinUI first" }
$runtimeOptions = (Get-Content -LiteralPath $runtimeConfigPath -Raw -Encoding UTF8 | ConvertFrom-Json).runtimeOptions
if (-not ($runtimeOptions.PSObject.Properties.Name -contains 'includedFrameworks')) {
    throw ("$runtimeConfigPath is framework-dependent (it names the Microsoft.NETCore.App framework and not " +
        "includedFrameworks), so the build output cannot start on a machine without .NET installed - and copying it " +
        "here would break the run root. Rebuild the shell self-contained first: " +
        "dotnet build IMao-WinUI\IMao-WinUI.csproj -c Release -r win-x64 --self-contained true -p:Platform=x64 -t:Rebuild")
}

$requiredRootFiles = @('IMao-GameServices.exe','IMao-GameServices.dll','IMao-GameServices.deps.json','IMao-GameServices.runtimeconfig.json','resources.pri')
foreach ($file in $requiredRootFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $binaryRoot $file) -PathType Leaf)) { throw "missing $file in $binaryRoot" }
}
$serviceRuntime = (Get-Content -LiteralPath (Join-Path $binaryRoot 'IMao-GameServices.runtimeconfig.json') -Raw -Encoding UTF8 | ConvertFrom-Json).runtimeOptions
if (-not ($serviceRuntime.PSObject.Properties.Name -contains 'includedFrameworks')) { throw 'Game services must be self-contained' }

$runPrefix = [IO.Path]::GetFullPath($RunRoot).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
$running = @(Get-Process -Name 'IMao-CoreHost', 'IMao-GameServices', 'IMao-WinUI' -ErrorAction SilentlyContinue | Where-Object {
    # An inaccessible process might own this tree. An independently installed player client does not.
    -not $_.Path -or $_.Path.StartsWith($runPrefix, [StringComparison]::OrdinalIgnoreCase)
})
if ($running.Count -gt 0 -and -not $DryRun) {
    throw ("the test tree is running (pid {0}); close it first, its binaries are locked" -f ($running.Id -join ', '))
}

. (Join-Path $PSScriptRoot 'MapTestRuntime.ps1')
$runSnapshotPath = Join-Path $RunRoot 'Assets/Updates/bundled-snapshot.json'
$layerPlan = Get-MapTestLayerPlan $runSnapshotPath $packsRoot $sharedPacksRoot
if ($layerPlan.Count) {
    $repairCount = @($layerPlan.Values | Where-Object { $_ -eq 'Repair' }).Count
    Write-Host "Bundled layer inventory: checked=$($layerPlan.Count) keep=$($layerPlan.Count - $repairCount) repair=$repairCount"
}

# Only trees already configured for dense map confirmation carry MapTiles.
. (Join-Path $PSScriptRoot 'MapTestWorldTiles.ps1')
Sync-MapTestWorldTiles -SourceRoot $SourceRoot -RunRoot $RunRoot -DryRun:$DryRun

. (Join-Path $PSScriptRoot 'MapTestModelPayload.ps1')
# Models are executable runtime dependencies too. Old test trees linked them into
# disposable diagnostic payloads; cleaning those silently disabled OCR.
$modelSource = Join-Path $SourceRoot 'x64/Release/Assets/models'
Sync-MapTestModels -ModelsRoot $modelSource -RunRoot $RunRoot -DryRun:$DryRun

# 同步顶层程序二进制、resources.pri 以及 Styles/Views 下的编译期 XBF 界面二进制与 .kuro-bridge 子目录
$copied = New-Object System.Collections.ArrayList
$syncCandidates = New-Object System.Collections.Generic.List[System.IO.FileInfo]
foreach ($f in @(Get-MapTestProgramEntries -BinaryRoot $binaryRoot)) {
    if (-not $f.PSIsContainer) { $syncCandidates.Add($f) }
}
foreach ($sub in @('Styles', 'Views', 'Languages', '.kuro-bridge')) {
    $subPath = Join-Path $binaryRoot $sub
    if (Test-Path -LiteralPath $subPath) {
        foreach ($f in @(Get-ChildItem -LiteralPath $subPath -Recurse -Force -File)) { $syncCandidates.Add($f) }
    }
}
foreach ($entry in $syncCandidates) {
    $relPath = $entry.FullName.Substring($binaryRoot.Length).TrimStart('\', '/')
    $destination = Join-Path $RunRoot $relPath
    if (-not (Test-Path -LiteralPath $destination)) {
        # Upgrading a tree created before the service split needs new files.
        # Keep optional tools from incremental build directories out of the tree.
        $uiResource = $relPath -match '^Views[\\/]EnemyFilters[\\/](labels\.json|(?:groupTag|growUpTag)-[0-9]+\.png)$' -or
            $relPath -match '^Languages[\\/]en-US[\\/](terms|guides)\.json$'
        if ($relPath -notin $requiredRootFiles -and -not $uiResource) { continue }
        if (-not $DryRun) {
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
            Copy-Item -LiteralPath $entry.FullName -Destination $destination -ErrorAction Stop
        }
        [void]$copied.Add([pscustomobject]@{
                Name = $relPath
                From = 'new'
                To = $entry.LastWriteTime.ToString('MM-dd HH:mm:ss')
                Size = ('0 -> {0}' -f $entry.Length)
            })
        continue
    }
    $existing = Get-Item -LiteralPath $destination -Force
    if ($entry.Length -eq $existing.Length -and
        (Get-FileHash -LiteralPath $entry.FullName -Algorithm SHA256).Hash -eq
        (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash) { continue }
    if (-not $DryRun) { Copy-Item -LiteralPath $entry.FullName -Destination $destination -Force }
    [void]$copied.Add([pscustomobject]@{
            Name = $relPath
            From = $existing.LastWriteTime.ToString('MM-dd HH:mm:ss')
            To = $entry.LastWriteTime.ToString('MM-dd HH:mm:ss')
            Size = ('{0} -> {1}' -f $existing.Length, $entry.Length)
        })
}

if ($copied.Count -eq 0) { Write-Host 'Nothing to refresh: the run root already matches the build output.' }
else {
    Write-Host ('{0} {1} file(s):' -f $(if ($DryRun) { 'would refresh' } else { 'refreshed' }), $copied.Count)
    $copied | Format-Table -AutoSize
}

# The region shards name one shared vocabulary by hash instead of each carrying their own 2.00 MB
# copy. That file lives under Assets/, which the loop above deliberately never touches, so a run
# root built before it existed holds shards it cannot read - and refreshing only the binaries would
# leave it that way, with the new CoreHost reporting "carries no vocabulary". Place it whenever a
# shard in this root actually needs it, then confirm it is the same one the build produced.
function Test-ShardNamesSharedVocabulary([string]$ShardPath) {
    if (-not (Test-Path -LiteralPath $ShardPath -PathType Leaf)) { return $false }
    $stream = [IO.File]::OpenRead($ShardPath)
    try {
        if ($stream.Length -lt 192) { return $false }
        $header = New-Object byte[] 192
        if ($stream.Read($header, 0, 192) -ne 192) { return $false }
    }
    finally { $stream.Dispose() }
    # vocabularyPayloadLength is the first uint64 after magic(8) + twelve uint32 header fields.
    return ([BitConverter]::ToUInt64($header, 56) -eq 0)
}
$vocabularyName = 'Map_visual_vocabulary.imx'
# BinaryRoot may be a managed publish directory; resource staging still belongs to the build tree.
$resourceBuildRoot = Join-Path $SourceRoot 'x64/Release'
$stagedVocabulary = Join-Path $resourceBuildRoot "Assets/FeaturesDatas/$vocabularyName"
$runVocabulary = Join-Path $RunRoot "Assets/FeaturesDatas/$vocabularyName"
$needsVocabulary = $false
foreach ($region in @(Get-ChildItem -LiteralPath $packsRoot -Directory -ErrorAction SilentlyContinue)) {
    if (Test-ShardNamesSharedVocabulary (Join-Path $region.FullName 'visual-index.imx')) {
        $needsVocabulary = $true
        break
    }
}
if ($needsVocabulary) {
    if (-not (Test-Path -LiteralPath $stagedVocabulary -PathType Leaf)) {
        throw ("Shards in this run root name a shared vocabulary but the build output has none: " +
            "$stagedVocabulary. Build IMao-WinUI first, or the packs cannot be read at all.")
    }
    $current = Test-Path -LiteralPath $runVocabulary -PathType Leaf
    $matches = $current -and (Get-Item -LiteralPath $runVocabulary).Length -eq (Get-Item -LiteralPath $stagedVocabulary).Length -and
        (Get-FileHash -LiteralPath $runVocabulary -Algorithm SHA256).Hash -eq (Get-FileHash -LiteralPath $stagedVocabulary -Algorithm SHA256).Hash
    if ($matches) {
        Write-Host 'Shared visual vocabulary already matches the build output.'
    }
    else {
        if (-not $DryRun) { Copy-Item -LiteralPath $stagedVocabulary -Destination $runVocabulary -Force }
        Write-Host ('Shared visual vocabulary {0} the run root.' -f
            $(if ($DryRun) { 'would be placed into' } else { 'placed into' }))
    }
}

# Only unlisted layer files use the original timestamp policy. The shared tree
# can legitimately carry a different version of the same region's floor index.
$synced = New-Object System.Collections.ArrayList
foreach ($region in @(Get-ChildItem -LiteralPath $packsRoot -Directory -ErrorAction SilentlyContinue | Sort-Object Name)) {
    $sharedRegion = Join-Path $sharedPacksRoot $region.Name
    $layerFolder = Join-Path $sharedRegion 'layered-floors'
    if (-not (Test-Path -LiteralPath $layerFolder -PathType Container)) { continue }
    foreach ($file in @(Get-ChildItem -LiteralPath $layerFolder -Recurse -File -ErrorAction Stop)) {
        $relative = $file.FullName.Substring($sharedRegion.Length).TrimStart('\', '/')
        $action = $layerPlan[$region.Name + '/' + $relative.Replace('\','/')]
        if ($action -eq 'Keep') { continue }
        $destination = Join-Path $region.FullName $relative
        $previousLength = 0
        if (Test-Path -LiteralPath $destination) {
            $existing = Get-Item -LiteralPath $destination -Force
            if ($action -ne 'Repair' -and $file.LastWriteTimeUtc -le $existing.LastWriteTimeUtc -and $file.Length -eq $existing.Length) { continue }
            $previousLength = $existing.Length
        }
        $parent = Split-Path -Parent $destination
        if (-not (Test-Path -LiteralPath $parent)) { if (-not $DryRun) { New-Item -ItemType Directory -Force -Path $parent | Out-Null } }
        if (-not $DryRun) { Copy-Item -LiteralPath $file.FullName -Destination $destination -Force }
        [void]$synced.Add([pscustomobject]@{
                Region = $region.Name
                File = $relative
                Size = ('{0} -> {1}' -f $previousLength, $file.Length)
            })
    }
}
if (!$DryRun -and $layerPlan.Count) {
    # Verify the installed files independently, with no fallback to the source.
    Get-MapTestLayerPlan $runSnapshotPath $packsRoot $packsRoot | Out-Null
}
if ($synced.Count -eq 0) { Write-Host 'No layered-floor sidecar changes required.' }
else {
    Write-Host ('{0} layered-floor data file(s) from the shared Assets tree:' -f $(if ($DryRun) { 'would sync' } else { 'synced' }), $synced.Count)
    $synced | Format-Table -AutoSize
}

# The runtime reaches the layered indices through <run root>/Assets/FeaturesDatas/KuroTilePacks, so
# resolve them from there and confirm every floor carries a mask of exactly the length Load demands.
# A mask that has drifted is dropped by DecodeOwnMask, which quietly returns the tree to the old
# behaviour - worth eyeballing before a test run rather than after. The frame column is the other
# silent one: an index whose transform is in the wrong frame identifies floors perfectly and can
# never adopt one, because nothing the player stands on is ever inside its footprint.
. (Join-Path $PSScriptRoot 'SceneCoordinateTransform.ps1')
Write-Host ''
Write-Host 'layered-floor indices reachable from the run root:'
$totalFloors = 0
$totalMasked = 0
$totalExact = 0
$totalIndexes = 0
$totalFramed = 0
foreach ($region in @(Get-ChildItem -LiteralPath $packsRoot -Directory -ErrorAction SilentlyContinue | Sort-Object Name)) {
    $indexPath = Join-Path $region.FullName 'layered-floors/floor-index.json'
    if (-not (Test-Path -LiteralPath $indexPath)) { continue }
    $index = Get-Content -LiteralPath $indexPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $floors = @($index.floors)
    $masked = 0
    $exact = 0
    foreach ($floor in $floors) {
        if (-not ($floor.PSObject.Properties.Name -contains 'ownMask') -or -not $floor.ownMask) { continue }
        ++$masked
        if ($floor.ownMask.Length -eq [Math]::Ceiling([int]$floor.ownMaskKeypoints / 4.0)) { ++$exact }
    }
    $frameNote = ''
    try {
        $expected = Get-SceneCoordinateTransform -SourceRoot $SourceRoot -Frame ([int]$index.frame)
        $matchesFrame = ([Math]::Abs([double]$index.coordinateTransform.originX - $expected.OriginX) -le 0.001) -and
            ([Math]::Abs([double]$index.coordinateTransform.originY - $expected.OriginY) -le 0.001) -and
            ([Math]::Abs([double]$index.coordinateTransform.scale - $expected.Scale) -le 0.001)
        if ($matchesFrame) { ++$totalFramed; $frameNote = 'ok' }
        else {
            $frameNote = ('WRONG FRAME -> want ({0},{1})' -f $expected.OriginX, $expected.OriginY)
        }
    }
    catch { $frameNote = "UNRESOLVED: $($_.Exception.Message)" }
    $totalFloors += $floors.Count
    $totalMasked += $masked
    $totalExact += $exact
    ++$totalIndexes
    Write-Host ('  {0,-14} frame={1,-4} floors={2,2}  with mask={3,2}  exact length={4,2}  transform={5}{6}' -f `
            $region.Name, $index.frame, $floors.Count, $masked, $exact, $frameNote,
        $(if ($exact -eq $floors.Count) { '' } else { '   <-- CHECK' }))
}
Write-Host ('  {0,-14} {1,11} floors={2,2}  with mask={3,2}  exact length={4,2}  transforms={5}/{6}' -f `
        'TOTAL', '', $totalFloors, $totalMasked, $totalExact, $totalFramed, $totalIndexes)
if ($totalExact -ne $totalFloors) {
    Write-Warning 'some floors have no usable own-art mask; those floors will behave as they did before the fix.'
}
if ($totalFramed -ne $totalIndexes) {
    Write-Warning 'a layered-floor index is in the wrong coordinate frame; no player position can ever be inside its footprint.'
}
Write-Host ''
# The pair that decides whether the tree starts at all: the run root must hold a self-contained
# runtimeconfig plus the managed runtime it names. Checked here so a bad refresh is reported by this
# script instead of by the Windows event log after somebody double-clicks the client.
$runConfigPath = Join-Path $RunRoot 'IMao-WinUI.runtimeconfig.json'
$runOptions = (Get-Content -LiteralPath $runConfigPath -Raw -Encoding UTF8 | ConvertFrom-Json).runtimeOptions
$runSelfContained = $runOptions.PSObject.Properties.Name -contains 'includedFrameworks'
$runtimeFiles = @('hostpolicy.dll', 'coreclr.dll', 'System.Private.CoreLib.dll')
$missingRuntime = @($runtimeFiles | Where-Object { -not (Test-Path -LiteralPath (Join-Path $RunRoot $_)) })
if (-not $runSelfContained -or $missingRuntime.Count -gt 0) {
    Write-Warning ('the run root will not start: self-contained={0}, missing runtime files: {1}' -f `
            $runSelfContained, $(if ($missingRuntime.Count -gt 0) { $missingRuntime -join ', ' } else { 'none' }))
}
else {
    Write-Host ('run root runtime: self-contained ({0} frameworks), hostpolicy/coreclr/CoreLib present' -f `
            $runOptions.includedFrameworks.Count)
}

# A pack that is installed but not named by the snapshot is a pack the runtime will never load,
# because KuroTileFeaturePack::LoadRegistered walks snapshot.packages and never reads
# kuro-tile-packs.json. That is invisible from every other angle - the directory is there, the
# registry names it, the layered indices resolve - so it is checked here, where it is cheap.
# 2026-09-30: a staging run rewrote the shared Assets/Updates/bundled-snapshot.json through the
# junction out/map-test/Assets/Updates, 梦枢天罗's pack fell out of the snapshot, and the client
# localized nothing at all while looking perfectly healthy.
$snapshotTileDirs = @()
if (Test-Path -LiteralPath $runSnapshotPath) {
    $snapshot = Get-Content -LiteralPath $runSnapshotPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $snapshotTileDirs = @($snapshot.packages | Where-Object { [string]$_.kind -eq 'tile' } |
        ForEach-Object { ($_.directory -split '/')[-1] } | Sort-Object -Unique)
    $installedDirs = @(Get-ChildItem -LiteralPath $packsRoot -Directory -ErrorAction SilentlyContinue |
        ForEach-Object { $_.Name } | Sort-Object -Unique)
    $notLoaded = @($installedDirs | Where-Object { $snapshotTileDirs -notcontains $_ })
    Write-Host ''
    Write-Host ('snapshot tile packs ({0}): {1}' -f $snapshotTileDirs.Count, ($snapshotTileDirs -join ', '))
    if ($notLoaded.Count -gt 0) {
        Write-Warning ('installed but NOT in the snapshot, so the runtime will never load: {0}' -f ($notLoaded -join ', '))
        Write-Warning ('  fix: pwsh -File scripts\New-MapTestTree.ps1 -PackRegionId {0} -IsolateTrialState -ApproveScene <scene>' -f ($notLoaded -join ','))
    }
    $updates = Get-Item -LiteralPath (Join-Path $RunRoot 'Assets/Updates') -Force
    # A link is only a problem when THIS tree loads something staging would not keep: then the next
    # staging run replaces the snapshot through the link and the pack disappears. A tree whose packs
    # all come from the published registry is fine either way - after 2026-09-30's release the trial
    # no longer needs isolation, and warning about the link there was pure noise.
    $stagedRegistry = Join-Path $resourceBuildRoot 'Assets/FeaturesDatas/kuro-tile-packs.json'
    $stagedPacks = if (Test-Path -LiteralPath $stagedRegistry) {
        @((Get-Content -LiteralPath $stagedRegistry -Raw -Encoding UTF8 | ConvertFrom-Json).packs)
    } else { @() }
    $keptByStaging = @($snapshotTileDirs | Where-Object { $stagedPacks -contains $_ })
    if ($updates.LinkType -and $keptByStaging.Count -lt $snapshotTileDirs.Count) {
        $dropped = @($snapshotTileDirs | Where-Object { $stagedPacks -notcontains $_ })
        Write-Warning ('Assets/Updates is a {0} to the build output, and this tree loads packs the staged registry does not name ({1}): the next staging run replaces the snapshot through that link and they stop loading. Re-run New-MapTestTree.ps1 -IsolateTrialState to make this tree own it.' -f $updates.LinkType, ($dropped -join ', '))
    }
}
else { Write-Warning "the run root has no bundled snapshot: $runSnapshotPath" }
Write-Host 'Launch with: out\map-test\IMao-WinUI.exe   (administrator, game running; any client aspect ratio)'
