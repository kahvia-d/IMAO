// Built only by Test-GameServices.ps1. The test process has no WinUI runtime,
// no game and no interactive desktop. Only user-data paths and the getter
// for the current foreground on that private desktop are substituted.
using System.Diagnostics;
using System.Runtime.InteropServices;
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;

namespace IMao_WinUI.Services;
internal sealed partial class GameToolsWindow
{
    [DllImport("imm32.dll")] private static extern bool ImmDisableIME(uint thread);
    [DllImport("user32.dll",CharSet=CharSet.Unicode,ExactSpelling=true,SetLastError=true)] private static extern nint CreateDesktopW(
        string name,nint device,nint mode,uint flags,uint access,nint security);
    [DllImport("user32.dll",SetLastError=true)] private static extern bool SetThreadDesktop(nint desk);
    [DllImport("user32.dll")] private static extern nint SetActiveWindow(nint h);
    [DllImport("user32.dll")] private static extern int GetGuiResources(nint process,int kind);
    [DllImport("user32.dll")] private static extern nint GetDC(nint h);
    [DllImport("user32.dll")] private static extern int ReleaseDC(nint h,nint dc);
    [DllImport("gdi32.dll")] private static extern int GetBitmapBits(nint bitmap,int count,byte[] pixels);

    [StructLayout(LayoutKind.Sequential)] private struct Queued { public nint H; public uint Id; public nint W,L; public uint At; public int X,Y; public uint Extra; }
    [DllImport("user32.dll")] private static extern bool PeekMessageW(out Queued message,nint h,uint a,uint b,uint mask);
    [DllImport("user32.dll")] private static extern nint DispatchMessageW(ref Queued message);
    private void Capture(string destination)
    {
        nint dc=GetDC(Handle), target=CreateCompatibleDC(dc);
        nint image=CreateCompatibleBitmap(dc,width,height);
        var old=SelectObject(target,image);
        Paint(target);
        SelectObject(target,old);
        byte[] pixels=new byte[width*height*4];
        Check(GetBitmapBits(image,pixels.Length,pixels)==pixels.Length,"window capture");
        using var file=new BinaryWriter(File.Create(destination));
        file.Write((ushort)0x4d42);file.Write(pixels.Length+54);file.Write(0);file.Write(54);
        file.Write(40);file.Write(width);file.Write(-height);file.Write((ushort)1);file.Write((ushort)32);
        file.Write(0);file.Write(pixels.Length);file.Write(new byte[16]);file.Write(pixels);
        DeleteObject(image);DeleteDC(target);ReleaseDC(Handle,dc);
    }
    private static void Check(bool ok,string name)
    {
        if (!ok) throw new InvalidOperationException(name);
        Console.WriteLine("PASS "+name);
    }
    [STAThread]
    public static int Main(string[] args)
    {
        if (args[0].StartsWith("--") && Environment.GetEnvironmentVariable("IMAO_PROBE_DESKTOP")==null) return Run(args);
        // STA initialization creates a hidden COM window before Main. Use a
        // fresh thread to bind the private desktop before creating any HWND.
        int result=-1;
        var thread=new Thread(()=>result=Run(args));
        thread.Start(); if(!thread.Join(35000)){Console.Error.WriteLine("Desktop thread timed out");Environment.Exit(4);}
        Console.WriteLine("Private desktop closed");
        return result;
    }
    private static int Run(string[] args)
    {
        try
        {
            var temp=Environment.GetEnvironmentVariable("LOCALAPPDATA")!;
            if (!File.Exists(Path.Combine(temp,"isolated.flag")) ||
                UserDataPaths.Root!=Path.Combine(temp,"IMao-WinUI") ||
                !RouteFilterSnapshot.Path.StartsWith(UserDataPaths.Root,StringComparison.OrdinalIgnoreCase)) return 3;
            if (args[0].StartsWith("--"))
            {
                var name = Environment.GetEnvironmentVariable("IMAO_PROBE_DESKTOP");
                if (name == null) return global::IMao.GameServices.Program.Main(args);
                if (!name.StartsWith("IMaoProbe-") || args[0]!="--background-services") return 3;
                var desk=CreateDesktopW(name,0,0,0,0x10000000,0);
                Check(desk!=0 && SetThreadDesktop(desk),"private service desktop");
                ImmDisableIME(0);
                var game=CreateWindowExW(0,"STATIC","Map",0x90000000,0,0,1280,720,0,0,0,0);
                Check(game!=0 && GetForegroundWindow()==game,"service game active");
                File.WriteAllText(Path.Combine(temp,"game.hwnd"),game.ToString());
                try { return global::IMao.GameServices.Program.Main(args); }
                finally { DestroyWindow(game); }
            }
            Check(!File.Exists(Path.Combine(AppContext.BaseDirectory,"IMao-WinUI.exe")) &&
                !File.Exists(Path.Combine(AppContext.BaseDirectory,"Microsoft.UI.Xaml.dll")),"no desktop runtime present");
            var desktop=CreateDesktopW("IMaoTools"+Environment.ProcessId,0,0,0,0x10000000,0);
            Check(desktop!=0 && SetThreadDesktop(desktop),"private desktop, last error "+Marshal.GetLastWin32Error());
            // The input-method server cannot service a non-interactive desktop.
            ImmDisableIME(0);
            ResourceSessionPaths.UseServiceRoots(Path.Combine(args[0],"KuroMap"),Path.Combine(args[0],"KuroMapIcons"),false);
            var fake=CreateWindowExW(0,"STATIC","Map",0x90000000,0,0,1280,720,0,0,0,0);
            Check(fake!=0,"test game window");
            var core=new CoreHostService();
            using var filters=new FilterSelectionService(core);
            Check(filters.Rows.Count>10,"loaded installed catalog");
            var first=filters.Rows.First(); var second=filters.Rows.Skip(1).First();
            Check(filters.SetEnabled([first.Id],true) && filters.SetEnabled([second.Id],false),"seed isolated filter");
            using (var shared=new MapToolsController(core,filters))
            {
                var accept=typeof(MapToolsController).GetMethod("OnRouteChanged",
                    System.Reflection.BindingFlags.NonPublic|System.Reflection.BindingFlags.Instance)!;
                var route=new RoutePlanningState { NavigationStatus="navigating", Active=new()
                    { Id="temporary",Name="沿岸巡游", Stops=[new(){NameId=second.Id}] } };
                accept.Invoke(shared,[core,route]);
                Check(!first.IsEnabled && second.IsEnabled && shared.RouteFilterActive && !shared.NeedsShell,
                    "route borrows filter without retaining desktop");
            }
            using (var resumed=new MapToolsController(core,filters))
            {
                Check(resumed.RouteFilterActive,"adopt existing filter loan");
                var finish = typeof(MapToolsController).GetMethod("OnRouteChanged",
                    System.Reflection.BindingFlags.NonPublic|System.Reflection.BindingFlags.Instance)!;
                void FinishRoute() => finish.Invoke(resumed,[core,new RoutePlanningState{NavigationStatus="finished"}]);
                using (File.Open(Path.Combine(UserDataPaths.Root,"FilteredItemsData.json"),FileMode.Open,FileAccess.Read,FileShare.Read))
                {
                    FinishRoute();
                    Check(filters.HasSaveError && resumed.RouteFilterActive && File.Exists(RouteFilterSnapshot.Path),
                        "locked preferences preserve the original backup");
                }
                FinishRoute();
                Console.WriteLine($"Restored={first.IsEnabled}/{second.IsEnabled} outstanding={resumed.RouteFilterActive} file={File.Exists(RouteFilterSnapshot.Path)} error={filters.HasSaveError} {filters.Message}");
                Check(first.IsEnabled && !second.IsEnabled && !resumed.RouteFilterActive && !File.Exists(RouteFilterSnapshot.Path),
                    "restore original filter after ownership change");
            }
            List<string> sent=[];
            GameToolsWindow Create()
            {
                var ui=new GameToolsWindow(filters,core,k=>{sent.Add(k);return Task.CompletedTask;},"home");
                ui.Prepare(fake);ShowWindow(ui.Handle,5);SetActiveWindow(ui.Handle);
                return ui;
            }
            var ui=Create();
            Check(ui.Handle==GetForegroundWindow(),"active test HWND");
            ui.Capture(Path.Combine(temp,"game-home.bmp"));
            ui.HandleGamepadAsync(GamepadAction.Right).GetAwaiter().GetResult();
            ui.HandleGamepadAsync(GamepadAction.Accept).GetAwaiter().GetResult();
            Check(sent.SequenceEqual(["page:filter"]),"controller selection on home page");
            ui.ShowPage("filter");
            // Baseline must exercise WM_PAINT and the edit control, just like every cycle.
            while(PeekMessageW(out var initial,0,0,0,1)) DispatchMessageW(ref initial);
            ui.Capture(Path.Combine(temp,"game-filter.bmp"));
            ui.InvokeAsync("selected").GetAwaiter().GetResult();
            Check(ui.visibleIds.Contains(first.Id) && !ui.visibleIds.Contains(second.Id),"filter selected only");
            ui.InvokeAsync("item:"+first.Id).GetAwaiter().GetResult();
            Check(!first.IsEnabled && ui.selected==0,"removal does not arm the next item");
            ui.InvokeAsync("clear-search").GetAwaiter().GetResult();
            ui.InvokeAsync("characters").GetAwaiter().GetResult();
            Check(ui.entries.Count>1,"character presets");
            ui.InvokeAsync("back").GetAwaiter().GetResult();
            ui.ShowPage("route");
            ui.RenderRoute(new(){Enabled=true,SelectedCount=4,Start=new(){Valid=true}});
            ui.Capture(Path.Combine(temp,"game-route.bmp"));
            Check(ui.entries.Any(e=>e.Key=="generate" && e.Enabled),"preview enabled with start");
            var before=ui.height;
            ui.SetCanvas("lasso");
            Check(ui.height<before && ui.entries.Single().Key=="back","canvas contracts with a cancel action");
            ui.SetCanvas("pan");
            ui.ShowPage("routes");
            ui.RenderRoutes(new(){CurrentCollection="a",Collections=[new(){Id="a",Name="沿岸",Current=true}],
                SavedRoutes=[new(){Id="one",Collection="a",Name="沿岸巡游",SceneName="黯原",StopCount=5},
                    new(){Id="two",Collection="b",Name="其它合集"}]},false,"",0);
            ui.Capture(Path.Combine(temp,"game-routes.bmp"));
            Check(ui.entries.Any(e=>e.Key=="switch:one") && ui.entries.All(e=>e.Key!="switch:two"),"collection scope");
            var choose=ui.ChooseFarmAsync();
            ui.HandleHandFarmGamepad(GamepadAction.Right);ui.HandleHandFarmGamepad(GamepadAction.Accept);
            Check(choose.IsCompleted && choose.Result==false,"ordinary hand route choice");
            var reset=ui.ConfirmDailyAsync(new(){Name="路线",RefreshableCount=2});
            ui.HandleHandFarmGamepad(GamepadAction.Back);
            Check(!reset.GetAwaiter().GetResult(),"daily reset cancellation");
            ui.Close();
            using var process=Process.GetCurrentProcess();
            int gdi=GetGuiResources(process.Handle,0),user=GetGuiResources(process.Handle,1);
            var watch=Stopwatch.StartNew();
            for(int i=0;i<12;i++){
                ui=Create();
                ui.ShowPage("filter");
                while(PeekMessageW(out var m,0,0,0,1)) DispatchMessageW(ref m);
                ui.Close();
                Console.WriteLine($"cycle {i+1}, elapsedMs={watch.ElapsedMilliseconds} GDI={GetGuiResources(process.Handle,0)-gdi} USER={GetGuiResources(process.Handle,1)-user}");
            }
            Check(GetGuiResources(process.Handle,0)-gdi<=1 && GetGuiResources(process.Handle,1)-user<=1,"12 open/close cycles release UI handles");
            Check(!process.Modules.Cast<ProcessModule>().Any(m=>m.ModuleName.StartsWith("Microsoft.UI",StringComparison.OrdinalIgnoreCase) ||
                m.ModuleName.Equals("IMao-WinUI.dll",StringComparison.OrdinalIgnoreCase)),"no WinUI modules loaded");
            Console.WriteLine("Draining test input");
            while (PeekMessageW(out var queued,0,0,0,1)) DispatchMessageW(ref queued);
            SetActiveWindow(0);
            Console.WriteLine("Releasing test HWND");
            Check(DestroyWindow(fake),"destroy private game");
            Console.WriteLine("Test game destroyed");
            core.DisposeAsync().AsTask().GetAwaiter().GetResult();
            Console.WriteLine("Detached");
            return 0;
        }
        catch(Exception ex){ Console.Error.WriteLine(ex);return 1; }
    }
}
