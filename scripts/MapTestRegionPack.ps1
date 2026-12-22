# Stage a verified World pack in a private replacement tree. The updater swaps
# the entire FeaturesDatas directory and the snapshot in one rollback scope.
function Add-MapTestRegionPack {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$PackRoot,
        [Parameter(Mandatory)][string]$FeatureRoot,
        [Parameter(Mandatory)][string]$Version,
        [Parameter(Mandatory)][string]$ResourceVersion
    )
    $ErrorActionPreference = 'Stop'
    . (Join-Path $PSScriptRoot 'VisualIndexVocabulary.ps1')
    $manifest = Get-Content -LiteralPath "$PackRoot/manifest.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($manifest.packId -cnotmatch '^([a-z][a-z0-9]*)-kurotiles$' -or $manifest.scene -cne 'World' -or
        $manifest.resourceVersion -ne $ResourceVersion) { throw 'Expected a World region matching the map data.' }
    $id = $Matches[1]
    $registryPath = Join-Path $FeatureRoot 'kuro-tile-packs.json'
    $registry = Get-Content -LiteralPath $registryPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $target = Join-Path $FeatureRoot "KuroTilePacks/$id"
    if ($id -in $registry.packs -or (Test-Path -LiteralPath $target)) { throw "Region already exists: $id" }
    & (Join-Path $PSScriptRoot 'Test-KuroMapFeaturePack.ps1') -PackRoot $PackRoot
    $index = Get-Content -LiteralPath "$PackRoot/visual-index.manifest.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    $identity = Read-VisualIndexIdentity "$PackRoot/visual-index.imx"
    # Pack-only indexes identify the source XML recorded in both manifests.
    if ($index.referenceVerified -ne $true -or $index.sourceSha256 -ne $manifest.features.sha256 -or
        $index.visualIndexSha256 -ne (Get-FileHash -LiteralPath "$PackRoot/visual-index.imx").Hash -or
        $identity.sourceImfSha256 -ne $index.sourceSha256) {
        throw "Visual index does not match the verified feature pack: $id"
    }
    $indexes = @($registry.packs | ForEach-Object { Join-Path $FeatureRoot "KuroTilePacks/$_/visual-index.imx" })
    $null = Assert-VisualIndexVocabulary ($indexes + "$PackRoot/visual-index.imx")

    # Do not distribute raw captures or the large build-time feature XML.
    $files = @('manifest.json','features.imf','features.imf.manifest.json',
        'visual-index.imx','visual-index.manifest.json','report.md')
    if ([int]$manifest.layeredTileCount -gt 0 -or
        (Test-Path -LiteralPath "$PackRoot/layered-floors/floor-index.json")) {
        $floors = Get-Content -LiteralPath "$PackRoot/layered-floors/floor-index.json" -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($floors.formatVersion -ne 2 -or !$floors.floors.Count) { throw 'Expected a linked v2 floor index.' }
        $files += 'layered-floors/floor-index.json'
    }
    foreach ($file in $files) {
        $dest = Join-Path $target $file
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
        Copy-Item -LiteralPath (Join-Path $PackRoot $file) -Destination $dest
    }
    & (Join-Path $PSScriptRoot 'Test-KuroMapFeaturePack.ps1') -PackRoot $target
    $registry.packs = @($registry.packs) + $id
    $registry | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $registryPath -Encoding utf8
    [pscustomobject]@{ id=$manifest.packId; kind='tile'; version=$Version; directory="FeaturesDatas/KuroTilePacks/$id"; sha256=''; files=@() }
}
