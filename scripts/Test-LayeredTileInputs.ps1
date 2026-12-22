[CmdletBinding()]
param([string]$WorldLayerRoot)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. "$PSScriptRoot/LayeredTileInputs.ps1"
foreach ($valid in '/60/-1/-0_0.png','/66/T_MapSubTiles_14_7_BFL01_LAYER1_UI/-1/14_7.png') {
    Assert-LayeredTilePath $valid
}
foreach ($bad in '/66/../-1/14_7.png','/66/..//14_7.png','/66/a\..\b/-1/14_7.png','/66/-1/1_1.jpg','/66/-1/-1_1.png?foo','/66/not-a-tile/-1/14_7.png') {
    try { Assert-LayeredTilePath $bad; throw "Accepted invalid overlay: $bad" }
    catch { if ($_.Exception.Message -notlike 'Unexpected layer tile path:*') { throw } }
}
if (!$WorldLayerRoot) { Write-Host 'Old, new and malformed layer paths checked.'; return }
$groups = Get-Content -LiteralPath "$WorldLayerRoot/layer.json" -Raw -Encoding UTF8 | ConvertFrom-Json
$images = @($groups | ForEach-Object { $_.floors } | ForEach-Object { $_.tiles })
foreach ($image in $images) { Assert-LayeredTilePath $image }
$fragments = @($images | Where-Object { $_ -like '/78/*/-2/14_5.png' } | ForEach-Object { Join-Path $WorldLayerRoot $_.TrimStart('/') })
if ($images.Count -ne 134 -or $fragments.Count -ne 2) { throw 'Expected 134 World images and two -2/78 fragments at 14,5.' }
$temp = Join-Path ([IO.Path]::GetTempPath()) ('imao-layer-' + [guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Path $temp | Out-Null
    $count = Merge-LayeredTileFragments $fragments "$temp/forward.png"
    if ($count -ne 227407) { throw "One part of -2/78 at 14,5 was lost ($count opaque pixels)" }
    $null = Merge-LayeredTileFragments @($fragments[1],$fragments[0]) "$temp/reverse.png"
    if ((Get-FileHash "$temp/forward.png").Hash -ne (Get-FileHash "$temp/reverse.png").Hash) { throw 'Input order changed the merged tile' }
    try {
        Merge-LayeredTileFragments @($fragments[0],$fragments[0]) "$temp/collision.png"
        throw 'Accepted overlapping fragments'
    } catch { if ($_.Exception.Message -notmatch 'Overlapping layer fragments') { throw } }
    Write-Host "Checked $($images.Count) inputs, $count nontransparent pixels, order independence and overlap rejection."
} finally {
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Recurse -Force }
}
