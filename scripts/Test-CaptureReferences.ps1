#requires -Version 7.2
[CmdletBinding()]
param([string]$SourceRoot = (Split-Path $PSScriptRoot -Parent), [string]$RegistryPath)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (!$RegistryPath) { $RegistryPath = Join-Path $SourceRoot 'map-regions/regions.json' }
$files = @($RegistryPath, (Join-Path $SourceRoot 'Assets/KuroMap/scene-calibrations.json'))
foreach ($folder in 'map-regions/samples', 'map-regions/anchors') {
    $files += (Get-ChildItem -LiteralPath (Join-Path $SourceRoot $folder) -File -Filter '*.json').FullName
}
function Test-ReferenceTree($Node) {
    if ($Node -is [System.Collections.IDictionary]) {
        foreach ($key in $Node.Keys) {
            if ($key -in 'capture','mapCapture') {
                if ($Node[$key] -match '[:\\]|^/|(^|/)\.\.(/|$)') {
                    throw "Non-portable capture reference in $([IO.Path]::GetFileName($file))."
                }
            } else { Test-ReferenceTree $Node[$key] }
        }
    } elseif ($Node -is [array]) {
        foreach ($item in $Node) { Test-ReferenceTree $item }
    }
}
foreach ($file in $files) {
    Test-ReferenceTree (Get-Content -LiteralPath $file -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable)
}

. (Join-Path $PSScriptRoot 'CaptureReference.ps1')
foreach ($path in 'file:///X:/profiles/example/frame 1.png','FileSystem::X:\profiles\example\frame 1.png',
                   'Microsoft.PowerShell.Core\FileSystem::X:\images\frame 1.png') {
    if ((ConvertTo-CaptureReference $path) -cne 'frame 1.png') { throw 'URI or provider path was not stripped.' }
}
$rejected = $false
try { $null = ConvertTo-CaptureReference 'file:private.png' } catch { $rejected = $true }
if (!$rejected) { throw 'Ambiguous capture reference was not rejected.' }
foreach ($path in 'X:\images\frame 1.png','/tmp/frame 1.png','\\host\images\frame 1.png','../images/frame 1.png') {
    if ((ConvertTo-CaptureReference $path) -cne 'frame 1.png') { throw 'Local path was not stripped.' }
}
$relative = 'map-regions/references/buffalo.png'
if ((ConvertTo-CaptureReference $relative) -cne $relative) { throw 'Portable reference changed.' }
Write-Host "Checked $($files.Count) map files and portable capture references."
