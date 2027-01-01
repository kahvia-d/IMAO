# Main window runtime tests

The [test app](App.xaml.cs) opens the production WinUI shell and navigates through its six pages. It links the application pages, view models, navigation, services, helpers and theme. The game and its native host stay outside the test. Use the fixture on an interactive Windows desktop without another test competing for focus.

## Build and run

From the repository root in PowerShell, build the fixture and run it after the build succeeds.

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\Tests\MainWindowRuntime\Build.ps1
.\out\main-window-runtime\MainWindowRuntime.exe
```

Check `out/main-window-runtime/ui-tests.log` and the page screenshots alongside it. Compare both the 1120 × 780 and 800 × 500 layouts. A control can exist in the visual tree but still be clipped or inaccessible.

## Coverage

| Page or interaction | Checks |
|---|---|
| Shell and navigation | All destinations including footer navigation, bounded viewports and no horizontal page scrolling |
| Filters and logs | Large lists, virtualization, search and actions at minimum width |
| Routes and overview | Published route rows, active route indicator, current target and changes from the core fixture |
| Settings | Restored runtime choices, direction modes, shortcut controls and the shared planning option |
| Window bounds | Geometry and physical pixel bounds on a monitor with negative coordinates |

For the focused [filter sharing checks](FilterSharingTests.cs), run `.\out\main-window-runtime\MainWindowRuntime.exe --test-filter-sharing`. These cover search, shared selection, the compact layout, local write failures, offline editing and synchronization feedback using an isolated catalog.

Run the [route page](../RoutePageRuntime/README.md) and [window placement](../WindowPlacementRuntime/README.md) fixtures for interactions specific to those windows. Verify changes to C# or XAML with a [full WinUI build](../../Docs/guides/Build_zh-Hans.md) as well. Actual game input, persistence across real sessions and controller behavior require a separate runtime check.
