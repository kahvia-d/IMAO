# Small offline companion for the filter UI. Run after updating the Kuro map
# catalog. Older installed map snapshots still use the packaged labels/icons.
[CmdletBinding()]
param([string]$TagFile, [switch]$Apply)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$version = (Get-Content -LiteralPath "$root/Assets/KuroMap/manifest.json" -Raw -Encoding UTF8 | ConvertFrom-Json).resourceVersion
if ($version -notmatch '^[a-fA-F0-9]+$') { throw 'Invalid resource version' }
$dest = Join-Path $root 'IMao-WinUI/Views/EnemyFilters'
$stage = Join-Path $root "out/enemy-filter/$version"
[void][IO.Directory]::CreateDirectory($stage)
if (!$TagFile) {
    $TagFile = Join-Path $stage 'tagRelation.json'
    & curl.exe --fail --silent --show-error --max-time 30 --max-filesize 1000000 "https://web-static.kurobbs.com/mcmap/catalog/$version/8/tagRelation.json" --output $TagFile
    if ($LASTEXITCODE) { throw 'Could not retrieve enemy tags' }
}
$tags = Get-Content -LiteralPath $TagFile -Raw -Encoding UTF8 | ConvertFrom-Json
$index = [ordered]@{}
foreach ($group in 'groupTag','growUpTag') {
    $labels = [ordered]@{}
    foreach ($tag in $tags.$group.tagList) {
        $id = [string]$tag.value
        if ($id -notmatch '^[0-9]+$' -or !$tag.name -or $tag.icon -notmatch '^adminConfig/[0-9]+/[a-z_]+/[0-9]+\.png$') { throw "Invalid tag $group/$id" }
        $labels.Add($id, [string]$tag.name)
        $path = Join-Path $stage "$group-$id.png"
        $url = "https://web-static.kurobbs.com/$($tag.icon)"
        for ($attempt = 1; $attempt -le 5; $attempt++) {
            & curl.exe --fail --silent --show-error --retry 2 --max-time 25 --max-filesize 1000000 $url --output $path
            if ($LASTEXITCODE -ne 35 -or $attempt -eq 5) { break }
            Start-Sleep -Seconds 1
        }
        if ($LASTEXITCODE) { throw "Enemy tag icon $id download failed (curl $LASTEXITCODE)" }
        if ([BitConverter]::ToString([IO.File]::ReadAllBytes($path),0,8) -ne '89-50-4E-47-0D-0A-1A-0A') { throw "Invalid icon $id" }
    }
    if (!$labels.Count) { throw "Missing $group" }
    $index[$group] = $labels
}
$dictionary = Join-Path $stage 'labels.json'
[IO.File]::WriteAllText($dictionary, ($index | ConvertTo-Json -Depth 4), [Text.UTF8Encoding]::new($false))
if ($Apply) {
    [void][IO.Directory]::CreateDirectory($dest)
    foreach ($group in $index.Keys) {
        foreach ($id in $index[$group].Keys) {
            Copy-Item -LiteralPath (Join-Path $stage "$group-$id.png") -Destination $dest -Force
        }
    }
    Copy-Item -LiteralPath $dictionary -Destination $dest -Force
}
Write-Host "Validated enemy tag dictionary for $version. Applied: $Apply"
