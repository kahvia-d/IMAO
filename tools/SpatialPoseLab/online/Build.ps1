# Build a separate replay DLL, using the same OpenCV and compiler flags as the preview.
param([ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Name='profile')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$build = Join-Path $root 'out\build\direction-release'
$work = Join-Path $root 'out\pose-online-1225'
Push-Location $root
try {
    . .\scripts\Enter-DevEnvironment.ps1
    python -B "$PSScriptRoot\generate.py"
    if ($LASTEXITCODE) { throw 'Cannot assemble the offline replay' }
    $rules = Get-Content (Join-Path $build 'build.ninja')
    $vision = ($rules | Select-String '^build CMakeFiles.IMaoAnchorVision.dir.IMao-Core.tools.MouseCamera.WindowTracker.cpp.obj:').LineNumber
    if (!$vision) { throw 'Missing vision build rule' }
    $libs = (($rules | Select-String '^build IMaoWindowReplay.exe:' -Context 0,4).Context.PostContext |
        Where-Object { $_ -match 'LINK_LIBRARIES = ' }) -replace '^.*LINK_LIBRARIES = ',''
    $libs = $libs.Replace('IMaoAnchorVision.lib',"""$build\IMaoAnchorVision.lib""").Replace('IMaoAnchorLK.lib',"""$build\IMaoAnchorLK.lib""")
    if (!(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $compiler = ((Get-Content "$build\CMakeCache.txt" | Select-String '^CMAKE_CXX_COMPILER:FILEPATH=').Line -split '=',2)[1]
        $vs = ($compiler -split '/VC/Tools/')[0]
        & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
    }
    Set-Location -LiteralPath $work
    $flags = ($rules[$vision..($vision+2)] | ForEach-Object { ($_ -split ' = ',2)[1] }) -join ' '
    Set-Content 'vision.rsp' "$flags /nologo /c vision.cpp" -Encoding ascii
    cl.exe '@vision.rsp'
    if ($LASTEXITCODE) { throw "Failed to compile vision.cpp" }
    $binary = $Name+'.dll'
    Set-Content 'link.rsp' "/nologo /DLL /OUT:$binary vision.obj /INCREMENTAL:NO $libs" -Encoding ascii
    link.exe '@link.rsp'
    if ($LASTEXITCODE) { throw "Failed to link $binary" }
} finally {
    Pop-Location
}
