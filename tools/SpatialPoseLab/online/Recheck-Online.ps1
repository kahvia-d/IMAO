# Replay lab only. All binaries and frames stay under out/.
param([switch]$Replay, [switch]$Timing, [switch]$Prefixes)
$ErrorActionPreference='Stop'
Push-Location (Resolve-Path "$PSScriptRoot\..\..\..").Path
$oldThreads=$env:OPENBLAS_NUM_THREADS
try {
    . .\scripts\Enter-DevEnvironment.ps1
    $env:OPENBLAS_NUM_THREADS='1'
    function Invoke-OnlinePoseExperiment([string]$File,[string[]]$Options=@()) {
        python -B (Join-Path $PSScriptRoot $File) @Options
        if ($LASTEXITCODE) { throw "Pose lab failed in $File" }
    }
    if ($Replay) {
        & "$PSScriptRoot\Build.ps1"
        Invoke-OnlinePoseExperiment 'camera.py' @('--mode','full','--name','first')
        Invoke-OnlinePoseExperiment 'camera.py' @('--mode','restore','--name','restore')
        Invoke-OnlinePoseExperiment 'spots.py' @('lean','balanced','restore','parallel','occluded','arcs')
        Invoke-OnlinePoseExperiment 'geometry.py' @('--replay')
    }
    if ($Replay -or $Prefixes) {
        Invoke-OnlinePoseExperiment 'check.py'
    } else {
        Invoke-OnlinePoseExperiment 'check.py' @('--quick')
    }
    if ($Replay -or $Timing) { Invoke-OnlinePoseExperiment 'paired.py' }
    Invoke-OnlinePoseExperiment 'results.py'
} finally {
    $env:OPENBLAS_NUM_THREADS=$oldThreads
    Pop-Location
}
