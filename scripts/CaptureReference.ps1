# Preserve repository-relative evidence. Machine-specific captures need only a file name.
function ConvertTo-CaptureReference([string]$Capture) {
    $path = $Capture.Replace('\','/')
    if ($path -match '^/|:|(^|/)\.\.(/|$)') {
        $path = ($path -split '/')[-1] -replace '^[A-Za-z]:',''
        if ($path -in '', '.', '..' -or $path.Contains(':')) { throw 'Expected a capture file name.' }
    }
    return $path
}

# Also called by Windows PowerShell 5.1 during resource staging.
function Assert-PortableSceneCaptures([string]$MapRoot) {
    if (Test-Path -LiteralPath (Join-Path $MapRoot 'captures')) {
        throw 'Non-portable capture directory in KuroMap. Keep original images outside the asset tree.'
    }
    $file = Join-Path $MapRoot 'scene-calibrations.json'
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { return }
    $data = Get-Content -LiteralPath $file -Raw -Encoding UTF8 | ConvertFrom-Json
    foreach ($scene in $data.scenes.PSObject.Properties) {
        foreach ($sample in $scene.Value.samples) {
            foreach ($entry in $sample.PSObject.Properties) {
                if ($entry.Name -in 'capture','mapCapture' -and $entry.Value -match '[:\\]|^/|(^|/)\.\.(/|$)') {
                    throw 'Non-portable capture reference in scene-calibrations.json. Regenerate the calibration.'
                }
            }
        }
    }
}
