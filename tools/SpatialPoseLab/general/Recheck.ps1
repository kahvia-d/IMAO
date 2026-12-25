# Offline only. Reuse the original recordings' feature streams and visual measurements.
param([switch]$Replay)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$previousThreads = $env:OPENBLAS_NUM_THREADS
function Invoke-PoseExperiment {
    param([string]$Script, [string[]]$Parameters = @())
    python -B (Join-Path $PSScriptRoot $Script) @Parameters
    if ($LASTEXITCODE) { throw "Offline experiment failed in $Script" }
}
Push-Location -LiteralPath $root
try {
    . .\scripts\Enter-DevEnvironment.ps1
    $env:OPENBLAS_NUM_THREADS = '1'
    $variant = 'coast-stable-glide-burst'
    if ($Replay) {
        & "$PSScriptRoot\Build.ps1" -Fusion
        Invoke-PoseExperiment 'belief.py' @('--keys','NQCBMA','coast',$variant)
        Invoke-PoseExperiment 'belief.py' @('--keys','NQCBMA','--mask',$variant)
        Invoke-PoseExperiment 'belief.py' @('--keys','NQCBM','coast-stable-yaw','coast-stable-yaw-burst','coast-stable-yaw-lever')
        Invoke-PoseExperiment 'orbit.py'
        Invoke-PoseExperiment 'orbit.py' @('--apply','pool-coast')
        Invoke-PoseExperiment 'vertical.py'
    }
    Invoke-PoseExperiment 'settle.py' @('--keys','QCBNMA')
    Invoke-PoseExperiment 'verify_fusion.py'
    Invoke-PoseExperiment 'audit.py'
    Invoke-PoseExperiment 'measure.py' @("pool-$variant","mask-pool-$variant",'pool-coast','ease-pivot','ease-pivot-compass')
    Invoke-PoseExperiment 'continuous.py'
} finally {
    $env:OPENBLAS_NUM_THREADS = $previousThreads
    Pop-Location
}
