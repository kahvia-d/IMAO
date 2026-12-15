# Run elevated for a single local game session. Keep the trace independent
# of exploration, shell handoff and the optional performance recorder.
[CmdletBinding()]
param(
    [ValidateRange(5,3600)][int]$Seconds = 1800,
    [switch]$LaunchClient
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path -Parent $PSScriptRoot
$run = Join-Path $repo 'out/map-test'
$id = [guid]::NewGuid().ToString('N')
$output = Join-Path $repo ('out/perf-monitor/game-frames-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + $id.Substring(0,8))
[void][IO.Directory]::CreateDirectory($output)
$csv = Join-Path $output 'frames.csv'
$sessionName = 'IMao_MapTest_' + $id
$clock = [Diagnostics.Stopwatch]
$info = [ordered]@{
    session = $sessionName
    seconds = $Seconds
    frequency = $clock::Frequency
    requestedQpc = $clock::GetTimestamp()
    requestedAt = [DateTimeOffset]::Now.ToString('o')
    state = 'starting'
}
function Write-TraceMetadata {
    $info | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'trace.json') -Encoding UTF8
}
Write-TraceMetadata
try {
    . (Join-Path $PSScriptRoot 'OverlayTrace.Common.ps1')
    Assert-FrameTraceElevated
    if ($LaunchClient) {
        if (-not (Test-Path -LiteralPath (Join-Path $run 'maptest-build-receipt.json') -PathType Leaf)) {
            throw 'The developer test tree is missing.'
        }
        $client = Start-Process -FilePath (Join-Path $run 'IMao-WinUI.exe') -WorkingDirectory $run -PassThru
        $info.clientPid = $client.Id
    }
    $games = @(Get-Process -Name 'Client-Win64-Shipping' -ErrorAction SilentlyContinue)
    if ($games.Count -ne 1) { throw "Expected one local game, found $($games.Count)." }
    $info.gamePid = $games[0].Id
    $tool = Join-Path $env:LOCALAPPDATA 'IMao-WinUI/Performance/Components/PresentMon-2.5.1.exe'
    if (-not (Test-Path -LiteralPath $tool)) { $tool = Join-Path $repo 'out/perf/PresentMon-2.5.1.exe' }
    # The same pinned component as PerformanceTrace. Hold it read-only through launch.
    $file = [IO.File]::OpenRead($tool)
    try {
        if ((Get-FileHash -InputStream $file -Algorithm SHA256).Hash -ne '9BEC3083069F58F911E6A512F4806DB51A27BD096103087BC1D05EF54C80A191') {
            throw 'PresentMon verification failed.'
        }
        $arguments = @('--session_name', $sessionName, '--process_id', $info.gamePid,
            '--output_file', ('"' + $csv + '"'), '--v1_metrics', '--qpc_time',
            '--no_console_stats', '--timed', $Seconds, '--terminate_after_timed', '--terminate_on_proc_exit')
        $trace = Start-Process -FilePath $tool -WorkingDirectory $output -WindowStyle Hidden -PassThru -ArgumentList $arguments `
            -RedirectStandardError (Join-Path $output 'stderr.log') -RedirectStandardOutput (Join-Path $output 'stdout.log')
    } finally {
        $file.Dispose()
    }
    $info.recorderPid = $trace.Id
    $info.state = 'running'
    Write-TraceMetadata
    Write-Output $output
    $trace.WaitForExit()
    $info.exitCode = $trace.ExitCode
    if ($trace.ExitCode -ne 0) { throw "PresentMon failed with exit code $($trace.ExitCode). See stderr.log." }
    $lines = @(Get-Content -LiteralPath $csv -TotalCount 2)
    if ($lines.Count -lt 2 -or $lines[0] -notmatch 'QPC' -or $lines[0] -notmatch 'msBetweenDisplayChange') {
        throw 'No usable frame trace. Check the game window and PresentMon output.'
    }
    $info.state = 'complete'
} catch {
    $info.state = 'failed'
    $info.error = $_.Exception.Message
    throw
} finally {
    $info.endedQpc = $clock::GetTimestamp()
    $info.endedAt = [DateTimeOffset]::Now.ToString('o')
    Write-TraceMetadata
}
