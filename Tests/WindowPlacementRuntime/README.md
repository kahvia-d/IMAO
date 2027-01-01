# Main window placement and restart

This fixture opens the production WinUI window with an isolated placement store. It exercises the real close and restore lifecycle, including the atomic write used for window bounds. Other application services are replaced by fixtures.

## Run

From the repository root in PowerShell on an interactive Windows desktop, run the build first. Start the executable after the build succeeds.

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\Tests\WindowPlacementRuntime\Build.ps1
.\out\window-placement-runtime\WindowPlacementRuntime.exe
```

The log is `%TEMP%/IMao-window-placement-runtime.log`. The [fixture](App.xaml.cs) checks the following transitions.

| Action | Result to check |
|---|---|
| Open the window for the first time | The normal bounds are centered in the working area before activation |
| Move, resize and close | The next instance restores the saved normal bounds |
| Close while maximized or minimized | The next instance has usable normal bounds |
| Cancel a close | The window remains open and the pending close does not commit a new placement |

The fixture also checks that the executable directory has the same file inventory at the end. [WindowPlacement](../WindowPlacement) covers removed monitors, negative coordinates and DPI changes with synthetic displays. Test physical monitor transitions separately. See [test coverage](../../Docs/guides/Testing.md).
