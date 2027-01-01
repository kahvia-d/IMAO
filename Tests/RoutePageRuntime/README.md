# Route page runtime tests

This executable opens the production [FunctionPage](../../IMao-WinUI/Views/FunctionPage.xaml) with controlled service responses, file dialogs and route data. It runs in its own window. It does not start the game or the native core, or modify the player's settings.

## Build and run

Use a separate PowerShell session at the repository root. The following block sets the build profile for that session and locates MSBuild through the Visual Studio installer. It requires the repository SDK and Visual Studio Build Tools.

```powershell
. .\scripts\Enter-DevEnvironment.ps1
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = & $vswhere -latest -products * -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild was not found' }
$sdkVersion = & $env:IMAO_DOTNET --version
$env:MSBuildSDKsPath = Join-Path $env:DOTNET_ROOT "sdk\$sdkVersion\Sdks"
$env:DOTNET_MSBUILD_SDK_RESOLVER_CLI_DIR = $env:DOTNET_ROOT
$env:MSBuildEnableWorkloadResolver = 'false'
$env:USERPROFILE = Join-Path $PWD 'third_party\dotnet-user-profile'
$env:APPDATA = Join-Path $env:USERPROFILE 'AppData\Roaming'
$env:LOCALAPPDATA = Join-Path $env:USERPROFILE 'AppData\Local'
& $msbuild Tests\RoutePageRuntime\RoutePageRuntime.csproj `
    /restore /t:Build /p:Configuration=Release /p:Platform=x64 /p:NuGetAudit=false /m
if ($LASTEXITCODE) { throw 'Route page build failed' }
.\out\route-page-runtime\RoutePageRuntime.exe
```

Read `out/route-page-runtime/route-page-tests.log` and inspect the screenshots in that directory. The [test driver](App.xaml.cs) supplies empty, active and reordered snapshots. Keep the test window in the foreground for pointer and motion checks.

## What to check

| Interaction | Expected behavior |
|---|---|
| Open the desktop page | The page shows instructions and the route list. In-game selection and starting guidance stay in the game window |
| Receive a snapshot | The active row follows the route being navigated, even if another route is selected. Icons must decode to pixels |
| Drag a row | An in-window gesture marks the source and insertion position. Buttons and disabled rows cannot start a drag. Releasing preserves the order of the remaining rows |
| Receive updates during a move | Equivalent snapshots preserve the list and the transition. Metadata changes eventually appear, and switching profiles refreshes the list |
| Change collections | A specific collection narrows the list and sends `collectionCurrent`. The All view widens the list without selecting a save target. Rename and delete are unavailable there |
| Export a batch | Only valid routes contribute to the proposed filename and count. Names must be safe on Windows. A canceled dialog preserves the selection and the chosen path takes precedence over the suggestion |
| Import a file | The confirmation depends on the package type. Importing a collection offers the applicable create or overwrite choices |
| Reduce the window to 800 × 500 | Check the last visible row, its icons, insertion markers and access to the controls |

## Visual evidence

- `route-empty.png`, `route-active.png` and `route-800.png` show the empty, populated and minimum-size layouts.
- The `route-drag-*.png` images show the gesture and insertion feedback.
- Run the executable with `--animation-frames` for `route-motion-before.png`, `route-motion-middle.png` and `route-motion-after.png`. This mode captures the foreground window to include compositor motion.

The dialogs in this fixture use predetermined responses. Test actual Windows dialogs, saved files and in-game navigation separately. The [route model](../../Docs/architecture/Routes.md) describes shared behavior, and the [main window tests](../MainWindowRuntime/README.md) cover integration with the rest of the desktop app.
