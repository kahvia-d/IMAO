#Requires -RunAsAdministrator
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$testRoot = Join-Path (Split-Path -Parent $PSScriptRoot) 'out\map-test'
$client = Join-Path $testRoot 'IMao-WinUI.exe'
if (-not (Test-Path -LiteralPath $client -PathType Leaf)) {
    throw 'Missing out\map-test\IMao-WinUI.exe. Refresh the test tree first.'
}
$running = Get-Process -Name IMao-WinUI,IMao-CoreHost,IMao-Launcher -ErrorAction SilentlyContinue
foreach ($candidate in $running) {
    if (-not $candidate.Path -or $candidate.Path.StartsWith($testRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Exit the test client completely, including the tray icon, before starting a capture.'
    }
}

# The flag lives in this child only. No persistent environment or settings changes.
$launcher = Join-Path $testRoot 'IMao-Launcher.exe'
if (Test-Path -LiteralPath $launcher -PathType Leaf) { $client = $launcher }
$start = [System.Diagnostics.ProcessStartInfo]::new()
$start.FileName = $client
$start.WorkingDirectory = $testRoot
$start.UseShellExecute = $false
$start.EnvironmentVariables['IMAO_MEMORY_DIAGNOSTICS'] = '1'
$process = [System.Diagnostics.Process]::Start($start)
Write-Output "Started the test client with memory diagnostics requested (PID $($process.Id))."
Write-Output "Reports are written on exit under $env:LOCALAPPDATA\IMao-WinUI\Diagnostics\Memory"
$process.Dispose()
