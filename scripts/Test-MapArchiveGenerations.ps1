# Offline regression. Simulate two frames with distinct generations and a partial World cache.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('imao-archive-' + [guid]::NewGuid().ToString('N'))
$tiles = Join-Path $root 'map-regions/tiles'
$worldId = 'A' * 32
$legacyId = 'B' * 32
$problems = [Collections.Generic.List[string]]::new()
function curl.exe {
    # Mock the upstream layer manifest without using any network connection.
    $output = $args[[array]::IndexOf($args, '-o') + 1]
    if ($args[-1] -notmatch '/layer/[A-F0-9]{32}/(8|900)/layer.json$') { throw "Unexpected URL $($args[-1])" }
    '[{"id":"1","name":"test","floors":[{"id":"-1/1","name":"test","sort":1,"tiles":[]}]}]' |
        Set-Content -LiteralPath $output -Encoding utf8
    $global:LASTEXITCODE = 0
    '200'
}
try {
    New-Item -ItemType Directory -Path "$tiles/$worldId/8" -Force | Out-Null
    $one = "$tiles/$worldId/8/8_14_5.png"
    $two = "$tiles/$worldId/8/8_14_6.png"
    'first' | Set-Content -LiteralPath $one
    'second' | Set-Content -LiteralPath $two
    @{ tileResourceVersion=$legacyId; archiveRoot="map-regions/tiles/$legacyId"; substituted=$false } |
        ConvertTo-Json | Set-Content -LiteralPath "$tiles/tiles.manifest.json"
    @{ frame=8; resourceVersion=$worldId; tiles=@{'8_14_5.png'=(Get-FileHash $one).Hash; '8_14_6.png'=(Get-FileHash $two).Hash} } |
        ConvertTo-Json | Set-Content -LiteralPath "$tiles/world.manifest.json"
    @{ formatVersion=1; generatedFrom=@{kuroResourceVersion=$worldId}; regions=@(
        @{id='fixture'; frame=8; scene='World'; buildable=$true; tileBounds=@{
            count=2; minX=14; maxX=14; minY=5; maxY=6; ownedTiles=@(@{x=14;y=5},@{x=14;y=6})}}
    ) } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$root/map-regions/regions.json"
    & "$PSScriptRoot/Get-MapLayerArchive.ps1" -SourceRoot $root -State '8,900' *> $null
    $layers = Get-Content -LiteralPath "$root/map-regions/layers/layers.manifest.json" -Raw | ConvertFrom-Json
    if ($layers.states.'8'.resourceVersion -ne $worldId -or $layers.states.'900'.resourceVersion -ne $legacyId) {
        $problems.Add('Mixed frame defaults did not follow their surface generations')
    }
    & "$PSScriptRoot/Invoke-MapRegionRebuild.ps1" -SourceRoot $root -RegionId fixture *> $null
    foreach ($case in 'changed','missing') {
        if ($case -eq 'changed') { 'corrupt' | Set-Content -LiteralPath $two }
        else { Remove-Item -LiteralPath $two }
        try {
            & "$PSScriptRoot/Invoke-MapRegionRebuild.ps1" -SourceRoot $root -RegionId fixture *> $null
            $problems.Add("Accepted $case World tile")
        } catch { if ($_.Exception.Message -notlike '*World tile*8_14_6.png*') { throw } }
    }
    if ($problems.Count) { throw ($problems -join ', ') }
    Write-Host 'Frame-specific layer generations and valid, changed and missing World tiles verified.'
} finally {
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
