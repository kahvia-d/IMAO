# Build a separate replay executable, using the same OpenCV and compiler flags as the preview.
param([switch]$Fusion)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$build = Join-Path $root 'out\build\direction-release'
$work = Join-Path $root 'out\pose-general-1225'
Push-Location $root
try {
    . .\scripts\Enter-DevEnvironment.ps1
    python -B "$PSScriptRoot\assemble.py"
    if ($LASTEXITCODE) { throw 'Cannot assemble the offline replay' }
    $rules = Get-Content (Join-Path $build 'build.ninja')
    $vision = ($rules | Select-String '^build CMakeFiles.IMaoAnchorVision.dir.IMao-Core.tools.MouseCamera.WindowTracker.cpp.obj:').LineNumber
    $replay = ($rules | Select-String '^build CMakeFiles.IMaoWindowReplay.dir.tools.SpatialPoseLab.field.replay.cpp.obj:').LineNumber
    if (!$vision -or !$replay) { throw 'Missing vision and replay rules in the preview build' }
    $libs = (($rules | Select-String '^build IMaoWindowReplay.exe:' -Context 0,4).Context.PostContext |
        Where-Object { $_ -match 'LINK_LIBRARIES = ' }) -replace '^.*LINK_LIBRARIES = ',''
    $libs = $libs.Replace('IMaoAnchorVision.lib',"""$build\IMaoAnchorVision.lib""").Replace('IMaoAnchorLK.lib',"""$build\IMaoAnchorLK.lib""")
    if (!(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $compiler = ((Get-Content "$build\CMakeCache.txt" | Select-String '^CMAKE_CXX_COMPILER:FILEPATH=').Line -split '=',2)[1]
        $vs = ($compiler -split '/VC/Tools/')[0]
        & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
    }
    Set-Location -LiteralPath $work
    foreach ($target in 'vision','replay') {
        $line = if ($target -eq 'vision') { $vision } else { $replay }
        $flags = ($rules[$line..($line+2)] | ForEach-Object { ($_ -split ' = ',2)[1] }) -join ' '
        Set-Content "$target.rsp" "$flags /nologo /c $target.cpp" -Encoding ascii
        cl.exe "@$target.rsp"
        if ($LASTEXITCODE) { throw "Failed to compile $target" }
    }
    $binary = if ($Fusion) { 'lab-fusion.exe' } else { 'lab.exe' }
    Set-Content 'link.rsp' "/nologo /OUT:$binary vision.obj replay.obj /INCREMENTAL:NO /SUBSYSTEM:CONSOLE $libs" -Encoding ascii
    link.exe '@link.rsp'
    if ($LASTEXITCODE) { throw "Failed to link $binary" }
} finally {
    Pop-Location
}
