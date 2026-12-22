# DenseMapConfirmer opens MapTiles/<state> beside the executable. A new World
# archive contains only state 8. Keep every other scene on its original archive.
function Sync-MapTestWorldTiles([string]$SourceRoot, [string]$RunRoot, [switch]$DryRun) {
    $RunRoot = [IO.Path]::GetFullPath($RunRoot)
    $dest = Join-Path $RunRoot 'MapTiles'
    $archives = Join-Path ([IO.Path]::GetFullPath($SourceRoot)) 'map-regions/tiles'
    $manifest = Join-Path $archives 'world.manifest.json'
    if (!(Test-Path -LiteralPath $dest -PathType Container)) {
        Write-Host 'MapTiles not staged in this test tree. Dense reference sync skipped.'
        return
    }
    if (!(Test-Path -LiteralPath $manifest -PathType Leaf)) {
        Write-Warning 'No local World tile manifest. Existing MapTiles references could not be verified.'
        return
    }
    if ((Get-Item -LiteralPath $RunRoot -Force).LinkType) { throw 'Map test root must be a physical directory.' }
    $map = Get-Content -LiteralPath "$RunRoot/Assets/KuroMap/manifest.json" -Raw | ConvertFrom-Json
    $world = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json -AsHashtable
    $version = [string]$world.resourceVersion
    if ($world.frame -ne 8 -or $version -notmatch '^[0-9a-f]{32}$' -or $version -ne $map.resourceVersion) {
        throw 'World archive generation does not match test map data.'
    }
    $source = [IO.Path]::GetFullPath((Join-Path $archives "$version/8"))
    $expected = $world.tiles
    if (!$expected.Count -or !(Test-Path -LiteralPath $source -PathType Container)) {
        throw "World archive missing or empty: $source"
    }
    # A partial download and its own manifest may agree. Check the installed
    # surface entries too, excluding the layered composites on the same frame.
    $packs = Join-Path $RunRoot 'Assets/FeaturesDatas/KuroTilePacks'
    foreach ($pack in Get-ChildItem -LiteralPath $packs -Directory) {
        $data = Get-Content -LiteralPath "$($pack.FullName)/manifest.json" -Raw | ConvertFrom-Json
        if ($data.source.state -ne 8) { continue }
        foreach ($tile in $data.tiles) {
            if ($tile.file -match '^tiles/(8_-?\d+_-?\d+\.png)$' -and $expected[$Matches[1]] -ne $tile.sha256) {
                throw "World tile does not match installed pack $($pack.Name): $($tile.file)"
            }
        }
    }
    foreach ($name in $expected.Keys) {
        if ($name -notmatch '^8_-?\d+_-?\d+\.png$') { throw "Invalid World tile name: $name" }
        $path = Join-Path $source $name
        if (!(Test-Path -LiteralPath $path -PathType Leaf) -or (Get-FileHash -LiteralPath $path).Hash -ne $expected[$name]) {
            throw "World tile missing or changed: $name"
        }
    }
    if (@(Get-ChildItem -LiteralPath $source -File -Filter '*.png').Count -ne $expected.Count) {
        throw 'World archive tile list is incomplete.'
    }

    $rootEntry = Get-Item -LiteralPath $dest -Force
    $split = $rootEntry.LinkType -eq 'Junction'
    if ($rootEntry.LinkType -and !$split) { throw 'Unsupported MapTiles link type.' }
    if ($split) {
        $old = [IO.Path]::GetFullPath($rootEntry.Target)
        $frames = @(Get-ChildItem -LiteralPath $old -Force)
        foreach ($frame in $frames) {
            if (!$frame.PSIsContainer -or $frame.LinkType -or $frame.Name -notmatch '^\d+$') {
                throw "Unexpected archive entry, retaining existing MapTiles: $($frame.Name)"
            }
        }
        $link = $dest
    } else {
        $link = Join-Path $dest '8'
        $entry = Get-Item -LiteralPath $link -Force
        if ($entry.LinkType -ne 'Junction') { throw 'Refusing to replace a non-junction MapTiles/8.' }
        if ($entry.Target -eq $source) {
            Write-Host "World references already current: checked=$($expected.Count) generation=$version"
            return
        }
    }
    Write-Host "World references: checked=$($expected.Count) generation=$version splitLegacyJunction=$split dryRun=$DryRun"
    if ($DryRun) { return }

    # Stage adjacent to the link, then rename directory entries only.
    # Never create a child through the old all-scenes junction.
    $stage = "$link.new-$([guid]::NewGuid().ToString('N'))"
    $backup = "$link.old-$([guid]::NewGuid().ToString('N'))"
    try {
        if ($split) {
            [void][IO.Directory]::CreateDirectory($stage)
            foreach ($frame in $frames) {
                if ($frame.Name -ne '8') {
                    New-Item -ItemType Junction -Path (Join-Path $stage $frame.Name) -Target $frame.FullName | Out-Null
                }
            }
            New-Item -ItemType Junction -Path "$stage/8" -Target $source | Out-Null
        } else {
            New-Item -ItemType Junction -Path $stage -Target $source | Out-Null
        }
        $stagedWorld = if ($split) { Join-Path $stage '8' } else { $stage }
        if ((Get-Item -LiteralPath $stagedWorld).Target -ne $source) { throw 'Staged World link is invalid.' }
        [IO.Directory]::Move($link, $backup)
        try {
            [IO.Directory]::Move($stage, $link)
            if ((Get-Item -LiteralPath "$dest/8").Target -ne $source) { throw 'Unexpected World reference target.' }
        } catch {
            if (Test-Path -LiteralPath $link) { [IO.Directory]::Move($link, $stage) }
            [IO.Directory]::Move($backup, $link)
            throw
        }
        [IO.Directory]::Delete($backup, $false)
    } finally {
        if (Test-Path -LiteralPath $stage) {
            if ($split) {
                foreach ($child in Get-ChildItem -LiteralPath $stage -Directory -Force) {
                    if ($child.LinkType -eq 'Junction') { [IO.Directory]::Delete($child.FullName, $false) }
                }
            }
            [IO.Directory]::Delete($stage, $false)
        }
    }
}
