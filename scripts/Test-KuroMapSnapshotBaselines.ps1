[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'KuroMapSnapshotBaselines.ps1')

# These are observations from 7c2a430, a2dd55c, ff64620 and the 4.0 release, not values
# inferred from the registry under test.
foreach ($case in @(
    @{ version='13CCF182D6AF491CA1AC2A02754E5345'; world=19187; regions=14; areas=52; types=20; points=231 }
    @{ version='C9D8F32B5FC7430A808FFCFCBE0ED9F8'; world=19187; regions=14; areas=52; types=24; points=243 }
    @{ version='3196C23C984644BDA0C1D816A0C2855B'; world=19248; regions=14; areas=52; types=32; points=458 }
    @{ version='3538E23D9AF44531BB17D2486E8DF487'; world=22001; regions=15; areas=59; types=34; points=473 }
)) {
    $b = Get-KuroMapSnapshotBaseline $case.version
    if ($b.WorldPoints -ne $case.world -or $b.RegionCount -ne $case.regions -or $b.AreaCount -ne $case.areas -or
        $b.MengshuTypes -ne $case.types -or $b.MengshuPoints -ne $case.points) {
        throw "Wrong snapshot counts for $($case.version)"
    }
}
try {
    Get-KuroMapSnapshotBaseline ('0' * 32)
    throw 'Unknown generation was accepted'
} catch { if ($_.Exception.Message -notlike 'Unreviewed Kuro map generation*') { throw } }

$map = Join-Path $PSScriptRoot '../Assets/KuroMap'
$verified = Assert-KuroMapSnapshotBaseline $map
$temp = Join-Path ([IO.Path]::GetTempPath()) ('imao-verify-' + [guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Path "$temp/states" | Out-Null
    Copy-Item -LiteralPath "$map/manifest.json" -Destination $temp
    Copy-Item -Path "$map/states/state-*.json" -Destination "$temp/states"
    foreach ($state in '8','912') {
        $file = "$temp/states/state-$state.json"
        [IO.File]::AppendAllText($file, ' ')
        try {
            Assert-KuroMapSnapshotBaseline $temp
            throw "Changed state $state accepted"
        } catch { if ($_.Exception.Message -notlike "Unreviewed state $state digest*") { throw } }
        Copy-Item -LiteralPath "$map/states/state-$state.json" -Destination $file -Force
    }
} finally {
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Recurse -Force }
}
Write-Host "Four historical/current snapshots, unknown generation and modified input checks passed ($($verified.WorldPoints) world points)."
