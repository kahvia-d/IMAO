[CmdletBinding()]
param(
    [string] $Cache = (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'IMao-WinUI\GuideCache'),
    [ValidateRange(1,10)][int] $Pairs = 3,
    [switch] $Preview
)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
. (Join-Path $repo 'scripts\Enter-DevEnvironment.ps1')
$lab = Join-Path $repo ('out\perf-monitor\native-guide-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$fixture = Join-Path $lab 'fixture'
$native = Join-Path $lab 'build\Release\NativeGuide.exe'
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$cmake = & $vswhere -latest -products * -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' | Select-Object -First 1
if (!$cmake) { throw 'Missing Visual Studio CMake' }
Write-Host "Guide comparison directory $lab"
Push-Location $repo
try {
    & python "$PSScriptRoot\fixtures.py" $Cache $fixture
    if ($LASTEXITCODE) { throw 'Cannot prepare local samples' }
    & $cmake -S $PSScriptRoot -B "$lab\build" -A x64
    if ($LASTEXITCODE) { throw 'CMake configuration failed' }
    & $cmake --build "$lab\build" --config Release --parallel 4
    if ($LASTEXITCODE) { throw 'Native guide build failed' }
    $test = Start-Process -FilePath $native -ArgumentList @('--self-test',('"' + $fixture + '"')) -WindowStyle Hidden -Wait -PassThru
    if ($test.ExitCode) { throw "Self-test failed. Check $fixture\native-error.log" }
    Add-Type -AssemblyName System.Drawing
    foreach ($file in Get-ChildItem -LiteralPath $fixture -Filter '*.bmp' -File) {
        $render = [Drawing.Image]::FromFile($file.FullName)
        try { $render.Save((Join-Path $lab ($file.BaseName + '.png')), [Drawing.Imaging.ImageFormat]::Png) }
        finally { $render.Dispose() }
    }
    if ($Preview) {
        & $native --preview $fixture
        return
    }
    # 局内攻略/助手已完全统一为原生 NativeGuide，默认直接基准测 NativeGuide。
    & python "$PSScriptRoot\compare.py" $lab --pairs $Pairs --output final
    if ($LASTEXITCODE) { throw 'Benchmark failed' }
    Import-Csv "$lab\final\summary.csv" | Format-Table pair,ui,launch_to_first_ms,next_p95_ms,photos_avg_working,peak_working,idle2_working
}
finally { Pop-Location }
