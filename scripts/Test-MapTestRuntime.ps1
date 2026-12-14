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
