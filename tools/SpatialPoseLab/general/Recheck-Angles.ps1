# Offline experiment. Requires the six cached input streams from the previous replay.
param([switch]$Replay, [switch]$Extract, [switch]$Timing)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$previousThreads = $env:OPENBLAS_NUM_THREADS
function Invoke-AngleExperiment {
    param([string]$Name, [string[]]$Parameters = @())
    python -B (Join-Path $PSScriptRoot $Name) @Parameters
    if ($LASTEXITCODE) { throw "Angle experiment failed in $Name" }
}
Push-Location -LiteralPath $root
try {
    . .\scripts\Enter-DevEnvironment.ps1
    $env:OPENBLAS_NUM_THREADS = '1'
    if ($Extract) {
        Invoke-AngleExperiment 'peripheral.py'
        Invoke-AngleExperiment 'elevation.py'
        Invoke-AngleExperiment 'drift.py'
    }
    if ($Replay -or $Extract) {
        & "$PSScriptRoot\Build.ps1" -Fusion
        Invoke-AngleExperiment 'rays.py' @('control','both','consensus','all','chain','parallax','shear')
        Invoke-AngleExperiment 'rays.py' @('--mask','parallax','chain','shear')
        Invoke-AngleExperiment 'rays.py' @('--keys','N','turn','lift','center')
        Invoke-AngleExperiment 'rays.py' @('--keys','MN','lateral')
    }
    if ($Timing) { Invoke-AngleExperiment 'bench_rays.py' }
    Invoke-AngleExperiment 'verify_rays.py'
    Invoke-AngleExperiment 'rays_audit.py'
    if ($Extract) { Invoke-AngleExperiment 'angles.py' @('--capture') }
    else { Invoke-AngleExperiment 'angles.py' }
} finally {
    $env:OPENBLAS_NUM_THREADS = $previousThreads
    Pop-Location
}
