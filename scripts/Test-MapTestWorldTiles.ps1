# Isolated regression for test trees with one legacy all-scene junction.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('imao-world-' + [guid]::NewGuid().ToString('N'))
$run = Join-Path $root 'out/map-test'
$tiles = Join-Path $root 'map-regions/tiles'
$legacy = Join-Path $tiles ('B' * 32)
$version = 'A' * 32
$world = Join-Path $tiles "$version/8"
$dest = Join-Path $run 'MapTiles'
. (Join-Path $PSScriptRoot 'MapTestWorldTiles.ps1')
$pack = Join-Path $run 'Assets/FeaturesDatas/KuroTilePacks/world'
try {
    foreach ($dir in "$run/Assets/KuroMap","$legacy/8","$legacy/900",$world,$pack) {
        [void][IO.Directory]::CreateDirectory($dir)
    }
    'old' | Set-Content "$legacy/8/8_12_4.png"
    'other' | Set-Content "$legacy/900/900_0_0.png"
    New-Item -ItemType Junction -Path $dest -Target $legacy | Out-Null
    $hashes = @{}
    foreach ($x in 12,13,14) {
        $file = "8_$($x)_4.png"
        "tile $x" | Set-Content "$world/$file"
        $hashes[$file] = (Get-FileHash "$world/$file").Hash
    }
    @{resourceVersion=$version} | ConvertTo-Json | Set-Content "$run/Assets/KuroMap/manifest.json"
    @{frame=8;resourceVersion=$version;tiles=$hashes} | ConvertTo-Json | Set-Content "$tiles/world.manifest.json"
    @{source=@{state=8};tiles=@(@{file='tiles/8_14_4.png';sha256=$hashes['8_14_4.png']})} |
        ConvertTo-Json -Depth 5 | Set-Content "$pack/manifest.json"
    Sync-MapTestWorldTiles -SourceRoot $root -RunRoot $run -DryRun
    if ((Get-Item $dest).Target -ne $legacy) { throw 'Dry run changed the junction' }
    foreach ($bad in 'version','corrupt','missing','partial') {
        if ($bad -eq 'version') {
            @{resourceVersion='B' * 32} | ConvertTo-Json | Set-Content "$run/Assets/KuroMap/manifest.json"
        } elseif ($bad -eq 'corrupt') {
            'corrupt' | Set-Content "$world/8_14_4.png"
        } else {
            Remove-Item -LiteralPath "$world/8_14_4.png"
            if ($bad -eq 'partial') {
                $partial = $hashes.Clone()
                $partial.Remove('8_14_4.png')
                @{frame=8;resourceVersion=$version;tiles=$partial} | ConvertTo-Json | Set-Content "$tiles/world.manifest.json"
            }
        }
        try {
            Sync-MapTestWorldTiles -SourceRoot $root -RunRoot $run
            throw "Accepted invalid input $bad"
        } catch { if ($_.Exception.Message -notmatch 'World (tile|archive)') { throw } }
        if ((Get-Item $dest).Target -ne $legacy) { throw "Invalid input $bad changed the junction" }
        @{resourceVersion=$version} | ConvertTo-Json | Set-Content "$run/Assets/KuroMap/manifest.json"
        @{frame=8;resourceVersion=$version;tiles=$hashes} | ConvertTo-Json | Set-Content "$tiles/world.manifest.json"
        'tile 14' | Set-Content "$world/8_14_4.png"
    }
    Sync-MapTestWorldTiles -SourceRoot $root -RunRoot $run
    Sync-MapTestWorldTiles -SourceRoot $root -RunRoot $run
    foreach ($name in '8_13_4.png','8_14_4.png','8_12_4.png') {
        if (!(Test-Path "$dest/8/$name") -or (Get-FileHash "$dest/8/$name").Hash -ne $hashes[$name]) {
            throw "Missing or changed runtime World tile $name"
        }
    }
    if ((Get-Content "$dest/900/900_0_0.png") -ne 'other' -or (Get-Content "$legacy/8/8_12_4.png") -ne 'old' -or
        (Test-Path "$legacy/8/8_14_4.png")) { throw 'Legacy archive or other scene changed' }
    $next = 'C' * 32
    [void][IO.Directory]::CreateDirectory("$tiles/$next")
    Copy-Item -LiteralPath $world -Destination "$tiles/$next/8" -Recurse
    @{frame=8;resourceVersion=$next;tiles=$hashes} | ConvertTo-Json | Set-Content "$tiles/world.manifest.json"
    @{resourceVersion=$next} | ConvertTo-Json | Set-Content "$run/Assets/KuroMap/manifest.json"
    Sync-MapTestWorldTiles -SourceRoot $root -RunRoot $run
    if ((Get-Item "$dest/8").Target -ne [IO.Path]::GetFullPath("$tiles/$next/8") -or
        (Get-Content "$dest/900/900_0_0.png") -ne 'other') { throw 'Next generation did not switch in isolation' }
    Write-Host 'PASS: World switch, dry run, wrong version, corrupt/missing tiles, other scenes, unchanged archive, repeat sync'
} finally {
    # Only unlink junction entries. Never recursively remove a tree with live directory links.
    foreach ($entry in @($dest,"$dest/8","$dest/900")) {
        if ((Test-Path -LiteralPath $entry) -and (Get-Item -LiteralPath $entry).LinkType -eq 'Junction') {
            [IO.Directory]::Delete($entry,$false)
        }
    }
    if ((Test-Path -LiteralPath $root) -and !(Get-ChildItem -LiteralPath $root -Recurse -Force -Attributes ReparsePoint)) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
