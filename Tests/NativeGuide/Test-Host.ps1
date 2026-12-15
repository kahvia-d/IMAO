# Link the actual Release core (same compiler options and object files, replacing only wmain).
# The only data copied from the public guide cache are the two photos and text of one chest.
param(
    [string]$Output = 'out\native-guide-smoke',
    [string]$Cache = "$env:LOCALAPPDATA\IMao-WinUI\GuideCache",
    [string]$Build = 'out\build\windows-x64-release',
    [switch]$CheckOnline
)
$ErrorActionPreference = 'Stop'
Set-Location "$PSScriptRoot\..\.."
. .\scripts\Enter-DevEnvironment.ps1
$buildPath = (Resolve-Path $Build).Path
$dest = [IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($Output, "$PWD")).FullName
$vswhere = "$([Environment]::GetFolderPath('ProgramFilesX86'))\Microsoft Visual Studio\Installer\vswhere.exe"
$vc = & $vswhere -latest -products * -find 'VC\Auxiliary\Build\vcvars64.bat' | Select-Object -First 1
$ninja = ((Get-Content "$buildPath\CMakeCache.txt" | Select-String '^CMAKE_MAKE_PROGRAM:FILEPATH=(.+)').Matches.Groups[1].Value)
$compile = & $ninja -C $buildPath -t commands IMao-CoreHost | Where-Object { $_ -match ' /Fo\S+CoreHostMain.cpp.obj ' }
$manifest = Get-Content "$buildPath\build.ninja"
$rule = $manifest | Select-String '^build .*IMao-CoreHost.exe: CXX_EXECUTABLE_LINKER' -Context 0,4
$objects = ($rule.Line -split 'Release ',2)[1].Split('|')[0] -split ' ' | Where-Object { $_ -and $_ -notmatch '(CoreHostMain|DrawMarkerInteraction).cpp.obj$' }
$libs = ($rule.Context.PostContext | Where-Object { $_ -match '^  LINK_LIBRARIES = ' }) -replace '^  LINK_LIBRARIES = ', ''
if (!$vc -or !$compile -or !$libs -or !($objects -match 'NativeGuide.cpp.obj$')) { throw 'Build Release IMao-CoreHost with Ninja first.' }
$flags = ($compile -split ' /nologo ',2)[1].Split('/showIncludes')[0]
$flags + " /Fo""$dest\host.obj"" /c ""$PSScriptRoot\HostProbe.cpp""" | Set-Content "$dest\cc.rsp" -Encoding ascii
$flags + " /Fo""$dest\input.obj"" /c ""$PSScriptRoot\InputProbe.cpp""" | Set-Content "$dest\input.rsp" -Encoding ascii
@('/nologo /subsystem:console',"/out:""$dest\HostProbe.exe""","""$dest\host.obj""","""$dest\input.obj""") + $objects + $libs |
    Set-Content "$dest\link.rsp" -Encoding ascii
Push-Location $buildPath
try {
    $command = 'call "'+$vc+'" >nul && cl /nologo @"'+$dest+'\cc.rsp" && cl /nologo @"'+$dest+'\input.rsp" && link @"'+$dest+'\link.rsp"'
    & $env:ComSpec /d /c $command
    if ($LASTEXITCODE) { throw 'Probe compilation failed' }
} finally { Pop-Location }

$run = Join-Path $dest ([guid]::NewGuid().ToString('N'))
$isolated = "$run\IMao-WinUI\GuideCache"
[void][IO.Directory]::CreateDirectory("$isolated\details")
[void][IO.Directory]::CreateDirectory("$isolated\images")
$detail = '912-1554458354592505856.json'
$entry = Get-Content -LiteralPath "$Cache\details\$detail" -Raw | ConvertFrom-Json
$entry.savedAt = [datetimeoffset]::UtcNow.ToString('o')
$entry | ConvertTo-Json -Depth 32 -Compress | Set-Content "$isolated\details\$detail" -Encoding utf8NoBOM
$photos = $entry.response.data.content.picturesUrl
if ($photos.Count -ne 2) { throw 'Two cached gallery images required' }
foreach ($url in $photos) {
    $name = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($url))) + '.image'
    Copy-Item -LiteralPath "$Cache\images\$name" -Destination "$isolated\images\$name"
    [IO.File]::SetLastWriteTimeUtc("$isolated\images\$name", [datetime]::UtcNow)
}
$previous = $env:LOCALAPPDATA
$oldLanguage = $env:IMAO_UI_LANGUAGE
$oldPath = $env:PATH
try {
    $env:LOCALAPPDATA = $run
    $env:IMAO_UI_LANGUAGE = 'zh-CN'
    $env:PATH = "$PWD\x64\Release;$oldPath"
    if ($CheckOnline) {
        & "$dest\HostProbe.exe" "$PWD\x64\Release\Assets" "$run" '--check-online'
    } else {
        & "$dest\HostProbe.exe" "$PWD\x64\Release\Assets" "$run"
    }
    if ($LASTEXITCODE) { throw "Host guide regression failed ($LASTEXITCODE)" }
    # Keep the English fixture and its executable-local language files isolated.
    $english = Join-Path $run 'english'
    [void][IO.Directory]::CreateDirectory("$english\Languages\en-US")
    Copy-Item -LiteralPath "$dest\HostProbe.exe" -Destination $english
    $env:LOCALAPPDATA = $english
    $env:IMAO_UI_LANGUAGE = 'en-US'
    & "$english\HostProbe.exe" "$PWD\x64\Release\Assets" $english
    if ($LASTEXITCODE) { throw "English guide regression failed ($LASTEXITCODE)" }
} finally { $env:LOCALAPPDATA = $previous; $env:PATH = $oldPath; $env:IMAO_UI_LANGUAGE = $oldLanguage }
Add-Type -AssemblyName System.Drawing
Get-ChildItem $run -Filter '*.bmp' | ForEach-Object {
    $image = [Drawing.Image]::FromFile($_.FullName)
    try { $image.Save("$dest\$($_.BaseName).png", [Drawing.Imaging.ImageFormat]::Png) }
    finally { $image.Dispose() }
}
