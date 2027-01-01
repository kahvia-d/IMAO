# Reviewed raw snapshot identities. Coordinate corrections can leave counts unchanged.
# The manifest itself is generated from the download and is NOT an independent authority.
function Get-KuroMapSnapshotBaseline([string]$Version, [string]$WorldSha) {
    $snapshots = @{
        '13CCF182D6AF491CA1AC2A02754E5345' = @{
            RegionCount=14; AreaCount=52; WorldPoints=19187; MengshuTypes=20; MengshuPoints=231
            WorldSha='5e0874cbb709a3aa72a97f02017127955a5e7f608dbca1993afea66d4cc28cb8'
            MengshuSha='04bc4121af173bc074b6be41a5693f3e183738ea2d5399fc7a85fc7e3f07338b'
        }
        'C9D8F32B5FC7430A808FFCFCBE0ED9F8' = @{
            RegionCount=14; AreaCount=52; WorldPoints=19187; MengshuTypes=24; MengshuPoints=243
            WorldSha='82b95bf62d82512060eea12a6bc2e85e3533bcecbc10b37402792e3f211ebee4'
            MengshuSha='2eb410907bc0a2570e26132aeaf6bbced5dab842714c754a3e8863c6ca49f011'
        }
        '3196C23C984644BDA0C1D816A0C2855B' = @{
            RegionCount=14; AreaCount=52; WorldPoints=19248; MengshuTypes=32; MengshuPoints=458
            WorldSha='30527612d071f3f26cd9c9a84e4d696a3b0f41367348ee365530ec251a5ab5e2'
            MengshuSha='237a6c178dc4c5770c4ac4ded570f94294ffc4057ea623a3d78888702152d4cc'
        }
        # position.json can change without a new catalog generation.
        '3538E23D9AF44531BB17D2486E8DF487' = @(
            @{
                RegionCount=15; AreaCount=59; WorldPoints=22001; MengshuTypes=34; MengshuPoints=473
                WorldSha='19a7bcb82ca2c4a3082b4a876fbf3ab04745d501c4375fa98da9a32e2b16ba06'
                MengshuSha='fa7e8eabf92f3fbf36b4df750bfde5e3a1efa3f2934cd858a2ece75248de77d2'
            }
            @{
                RegionCount=15; AreaCount=59; WorldPoints=22179; MengshuTypes=34; MengshuPoints=473
                WorldSha='7b658a50d92ad81b443d330be0edf48731a1d498be86b432fde9de8c01a0f759'
                MengshuSha='fa7e8eabf92f3fbf36b4df750bfde5e3a1efa3f2934cd858a2ece75248de77d2'
            }
        )
    }
    if (!$snapshots.ContainsKey($Version)) { throw "Unreviewed Kuro map generation: $Version" }
    $candidates = @($snapshots[$Version])
    # Version-only lookups in historical reports refer to the initial snapshot.
    if (!$WorldSha) { return $candidates[0] }
    foreach ($candidate in $candidates) {
        if ($candidate.WorldSha -eq $WorldSha) { return $candidate }
    }
    throw "Unreviewed state 8 digest $WorldSha for $Version"
}

function Assert-KuroMapSnapshotBaseline([string]$MapRoot) {
    $manifest = Get-Content -LiteralPath (Join-Path $MapRoot 'manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $world = (Get-FileHash -LiteralPath (Join-Path $MapRoot 'states/state-8.json') -Algorithm SHA256 -ErrorAction Stop).Hash
    $baseline = Get-KuroMapSnapshotBaseline $manifest.resourceVersion $world
    $mengshu = (Get-FileHash -LiteralPath (Join-Path $MapRoot 'states/state-912.json') -Algorithm SHA256 -ErrorAction Stop).Hash
    if ($mengshu -ne $baseline.MengshuSha) { throw "Unreviewed state 912 digest $mengshu for $($manifest.resourceVersion)" }
    return $baseline
}
