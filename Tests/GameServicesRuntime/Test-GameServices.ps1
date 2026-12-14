# Compile the actual service without the desktop. Redirect user storage to
# a new private profile and use the private desktop's active window for focus.
param([switch]$WindowOnly, [string]$Output = 'out\game-services-smoke',
      [string]$Build = 'out\build\windows-x64-release')
$ErrorActionPreference = 'Stop'
Set-Location "$PSScriptRoot\..\.."
. .\scripts\Enter-DevEnvironment.ps1
$env:RestoreSources = $env:NUGET_PACKAGES
$root = "$PWD"
$run = Join-Path ([IO.Path]::GetFullPath($Output,"$PWD")) ([guid]::NewGuid().ToString('N'))
$dest = "$run\program"
[void][IO.Directory]::CreateDirectory($run)
New-Item -ItemType File "$run\isolated.flag" | Out-Null
$source = Get-Content IMao-GameServices\IMao-GameServices.csproj -Raw
$source = $source.Replace('../',"$root/").Replace('<OutputType>WinExe</OutputType>',@'
<OutputType>Exe</OutputType>
    <EnableDefaultCompileItems>false</EnableDefaultCompileItems>
    <StartupObject>IMao_WinUI.Services.GameToolsWindow</StartupObject>
'@)
$source = $source.Replace('app.manifest',"$root/IMao-GameServices/app.manifest")
$source = $source.Replace('$(Shared)/Background/*.cs"','$(Shared)/Background/*.cs" Exclude="$(Shared)/Background/GameToolsWindow.Win32.cs"')
$items = '<Compile Include="'+$root+'/IMao-GameServices/Program.cs" />' + '<Compile Include="'+$PSScriptRoot+'/GameProbe.cs" />'
foreach ($name in 'Helpers/UserDataPaths.cs','Helpers/LocalItemFilter.cs','Services/CoreHostService.cs',
    'Services/RouteFilterSnapshot.cs','Services/MapToolsController.cs','Services/GamepadWindowActivation.cs',
    'Services/GamepadWindowReturn.cs','Background/GameToolsWindow.Win32.cs') {
    $leaf = Split-Path $name -Leaf
    $text = Get-Content -LiteralPath "IMao-WinUI/$name" -Raw
    $text = $text.Replace('Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData)',
        'Environment.GetEnvironmentVariable("LOCALAPPDATA")!')
    $text = $text.Replace('ExactSpelling=true)] private static extern nint GetForegroundWindow();',
        'ExactSpelling=true,EntryPoint="GetActiveWindow")] private static extern nint GetForegroundWindow();')
    # A private desktop has no user foreground. Its active window belongs to
    # the probe thread, including the fixture that stands in for the game.
    $text = $text.Replace('[DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();',
        '[DllImport("user32.dll",EntryPoint="GetActiveWindow")] private static extern IntPtr GetForegroundWindow();')
    $text = $text.Replace('[DllImport("user32.dll")] private static extern nint GetForegroundWindow();',
        '[DllImport("user32.dll",EntryPoint="GetActiveWindow")] private static extern nint GetForegroundWindow();')
    $text = $text.Replace('[DllImport("user32.dll")] internal static extern nint GetForegroundWindow();',
        '[DllImport("user32.dll",EntryPoint="GetActiveWindow")] internal static extern nint GetForegroundWindow();')
    $text = $text -replace '\[DllImport\("user32.dll"\)\]\s*(?:\[return: MarshalAs\(UnmanagedType.Bool\)\]\s*)?private static extern bool SetForegroundWindow\((?:IntPtr|nint) window\);',
        '[DllImport("user32.dll")] private static extern nint SetActiveWindow(nint window); private static bool SetForegroundWindow(nint window) { SetActiveWindow(window); return GetForegroundWindow()==window; }'
    if ($text.Contains('extern bool SetForegroundWindow')) { throw 'Unmapped interactive focus call in fixture' }
    $text | Set-Content "$run/$leaf" -Encoding utf8NoBOM
    if ($name.StartsWith('Background')) { $items += '<Compile Include="'+$leaf+'" />' }
    else { $source = $source.Replace(('$(Shared)/'+$name),$leaf) }
}
$source.Replace('</ItemGroup>',"$items</ItemGroup>") | Set-Content "$run/IMao-GameServices.csproj" -Encoding utf8NoBOM
& $env:IMAO_DOTNET publish "$run/IMao-GameServices.csproj" -c Release -r win-x64 --self-contained true -p:Platform=x64 -p:NuGetAudit=false --source $env:NUGET_PACKAGES -o $dest *> "$run/build.log"
if ($LASTEXITCODE) { Get-Content "$run/build.log" -Tail 10; throw 'game service test build failed' }
if (!$WindowOnly) {
$buildPath = (Resolve-Path $Build).Path
$vswhere = "$([Environment]::GetFolderPath('ProgramFilesX86'))\Microsoft Visual Studio\Installer\vswhere.exe"
$vc = & $vswhere -latest -products * -find 'VC\Auxiliary\Build\vcvars64.bat' | Select-Object -First 1
$ninja = ((Get-Content "$buildPath\CMakeCache.txt" | Select-String '^CMAKE_MAKE_PROGRAM:FILEPATH=(.+)').Matches.Groups[1].Value)
$compile = & $ninja -C $buildPath -t commands IMao-CoreHost | Where-Object { $_ -match ' /Fo\S+CoreHostMain.cpp.obj ' }
$manifest = Get-Content "$buildPath\build.ninja"
$rule = $manifest | Select-String '^build .*IMao-CoreHost.exe: CXX_EXECUTABLE_LINKER' -Context 0,4
$objects = ($rule.Line -split 'Release ',2)[1].Split('|')[0] -split ' ' | Where-Object { $_ -and $_ -notmatch 'CoreHostMain.cpp.obj$' }
$libs = ($rule.Context.PostContext | Where-Object { $_ -match '^  LINK_LIBRARIES = ' }) -replace '^  LINK_LIBRARIES = ', ''
if (!$vc -or !$compile -or !$libs -or !($objects -match 'NativeGuide.cpp.obj$')) { throw 'Build Release IMao-CoreHost with Ninja first.' }
$flags = ($compile -split ' /nologo ',2)[1].Split('/showIncludes')[0]
$flags + " /Fo""$dest\host.obj"" /c ""$PSScriptRoot\PipeProbe.cpp""" | Set-Content "$dest\cc.rsp" -Encoding ascii
@('/nologo /subsystem:console',"/out:""$dest\IMao-CoreHost.exe""","""$dest\host.obj""") + $objects + $libs |
    Set-Content "$dest\link.rsp" -Encoding ascii
Push-Location $buildPath
try {
    $command = 'call "'+$vc+'" >nul && cl /nologo @"'+$dest+'\cc.rsp" && link @"'+$dest+'\link.rsp"'
    & $env:ComSpec /d /c $command
    if ($LASTEXITCODE) { throw 'Probe compilation failed' }
} finally { Pop-Location }

}
$old = $env:LOCALAPPDATA
$oldPath = $env:PATH
try {
    $env:LOCALAPPDATA=$run
    Write-Output "Isolated profile $run"
    $env:PATH="$root\x64\Release;$env:PATH"
    if (!$WindowOnly) {
    & "$dest/IMao-CoreHost.exe" "$root/x64/Release/Assets" $run
    $rc=$LASTEXITCODE
    if (Test-Path "$run/pipe.log") { Get-Content "$run/pipe.log" }
    if ($rc) { throw "Core/service regression failed ($rc)" }
    }
    $env:PATH=$oldPath
    & "$dest/IMao-GameServices.exe" "$root/x64/Release/Assets"
    if ($LASTEXITCODE) { throw "Game window test failed ($LASTEXITCODE)" }
} finally { $env:LOCALAPPDATA=$old; $env:PATH=$oldPath }
