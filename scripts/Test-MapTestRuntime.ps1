[CmdletBinding()]
param([string]$LegacyBinaryRoot)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'MapTestRuntime.ps1')
$root = Join-Path ([IO.Path]::GetTempPath()) ("IMao-test-runtime-" + [Guid]::NewGuid().ToString('N'))
$legacy = 'paddle_inference.dll','common.dll','mklml.dll','libiomp5md.dll','mkldnn.dll'
$fixtures = @($legacy) + @('resources.pri','IMao-CoreHost.exe','IMao-WinUI.runtimeconfig.json')
New-Item -ItemType Directory -Path $root | Out-Null
try {
    foreach ($name in $fixtures) {
        [IO.File]::WriteAllText((Join-Path $root $name), "unrelated fixture $name")
    }
    New-Item -ItemType Directory -Path (Join-Path $root 'Styles') | Out-Null
    $names = @(Get-MapTestProgramEntries -BinaryRoot $root | ForEach-Object Name)
    if (Compare-Object -ReferenceObject ($fixtures + 'Styles') -DifferenceObject $names) {
        throw 'A non-retired binary or directory was filtered out'
    }
} finally {
    foreach ($name in ($fixtures + 'Styles')) {
        $path = Join-Path $root $name
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path }
    }
    Remove-Item -LiteralPath $root
}
if ($LegacyBinaryRoot) {
    $before = @(Get-ChildItem -LiteralPath $LegacyBinaryRoot -Force)
    $after = @(Get-MapTestProgramEntries -BinaryRoot $LegacyBinaryRoot | ForEach-Object Name)
    $excluded = @($before | Where-Object { $_.Name -notin $after })
    if ($excluded.Count -ne 5 -or (Compare-Object $legacy $excluded.Name) -or
        ($excluded | Measure-Object -Property Length -Sum).Sum -ne 263544064) {
        throw 'Expected exactly the five legacy Paddle files in this control'
    }
    Write-Host 'Legacy control omitted 263544064 bytes, no files removed'
}
Write-Host 'Map test runtime selection passed'

# A test tree can carry experimental layers in the same regions as the default assets.
# Exercise both directions, including equal-length replacements that timestamps miss.
$fixture = Join-Path ([IO.Path]::GetTempPath()) ("IMao-layer-check-" + [Guid]::NewGuid().ToString('N'))
$run = Join-Path $fixture 'run'
$shared = Join-Path $fixture 'source'
$relative = 'example/layered-floors/floor-index.json'
$current = Join-Path $run $relative
$source = Join-Path $shared $relative
$snapshot = Join-Path $fixture 'bundled-snapshot.json'
try {
    foreach ($file in $current, $source) {
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($file))
    }
    [IO.File]::WriteAllText($current, 'test')
    [IO.File]::WriteAllText($source, 'default')
    $entry = @{ path = 'layered-floors/floor-index.json'; size = 4; sha256 = (Get-FileHash $current).Hash.ToLowerInvariant() }
    @{ packages = @(@{ kind = 'tile'; directory = 'FeaturesDatas/KuroTilePacks/example'; files = @($entry) }) } |
        ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $snapshot -Encoding UTF8

    $plan = Get-MapTestLayerPlan $snapshot $run $shared
    if ($plan[$relative] -ne 'Keep') { throw 'Would replace a valid experimental layer with the default index.' }
    [IO.File]::WriteAllText($source, 'test')
    [IO.File]::WriteAllText($current, 'bad!')
    $plan = Get-MapTestLayerPlan $snapshot $run $shared
    if ($plan[$relative] -ne 'Repair') { throw 'Equal-sized corrupt layer was not scheduled for repair.' }
    [IO.File]::WriteAllText($source, 'oops')
    $rejected = $false
    try { Get-MapTestLayerPlan $snapshot $run $shared | Out-Null }
    catch { if ($_.Exception.Message -notlike '*example/layered-floors/floor-index.json*') { throw }; $rejected = $true }
    if (-not $rejected) { throw 'No valid source, but the refresh was allowed.' }
    if ([IO.File]::ReadAllText($current) -ne 'bad!') { throw 'Layer preflight wrote into the test tree.' }
} finally {
    foreach ($file in $current, $source, $snapshot) { [IO.File]::Delete($file) }
    foreach ($dir in $run, $shared) {
        foreach ($path in (Join-Path $dir 'example/layered-floors'), (Join-Path $dir 'example'), $dir) {
            if ([IO.Directory]::Exists($path)) { [IO.Directory]::Delete($path) }
        }
    }
    if ([IO.Directory]::Exists($fixture)) { [IO.Directory]::Delete($fixture) }
}
Write-Host 'Map test layer inventory checks passed'
