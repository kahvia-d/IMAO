# From the repository root. All tools in this lab operate on research files only.
param([switch]$Rebuild,[switch]$Paced)
$ErrorActionPreference='Stop'
Push-Location (Resolve-Path "$PSScriptRoot\..\..\..").Path
$oldThreads=$env:OPENBLAS_NUM_THREADS
try {
    . .\scripts\Enter-DevEnvironment.ps1
    $env:OPENBLAS_NUM_THREADS='1'
    function Invoke-DelayedPoseStudy([string]$Program,[string[]]$Options=@()) {
        python -B (Join-Path $PSScriptRoot $Program) @Options
        if ($LASTEXITCODE) { throw "Replay failed for $Program" }
    }
    if ($Rebuild) {
        & "$PSScriptRoot\Build.ps1"
        Invoke-DelayedPoseStudy 'witness.py'
        Invoke-DelayedPoseStudy 'engine.py' @('--control')
        Invoke-DelayedPoseStudy 'engine.py'
        Invoke-DelayedPoseStudy 'raw.py' @('clear','wide','arcs','skip','adapt','gap','holes')
        Invoke-DelayedPoseStudy 'raw.py' @('--keys','M','--stop','164','wide')
    }
    if ($Paced -or $Rebuild) {
        Invoke-DelayedPoseStudy 'paced.py' @('--name','real')
        Invoke-DelayedPoseStudy 'paced.py' @('--name','black','--mask')
        Invoke-DelayedPoseStudy 'paced.py' @('--name','repeat')
        Invoke-DelayedPoseStudy 'paced.py' @('--name','fast','--urgent')
        Invoke-DelayedPoseStudy 'paced.py' @('--name','shade','--urgent','--mask')
        Invoke-DelayedPoseStudy 'paced.py' @('--name','again','--urgent')
        Invoke-DelayedPoseStudy 'paced.py' @('--name','after')
    }
    Invoke-DelayedPoseStudy 'validate.py'
    Invoke-DelayedPoseStudy 'dashboard.py'
} finally {
    $env:OPENBLAS_NUM_THREADS=$oldThreads
    Pop-Location
}
