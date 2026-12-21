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
    [DllImport("imm32.dll")] private static extern bool ImmDisableTextFrameService(uint thread);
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
    [DllImport("gdi32.dll")] private static extern bool SetViewportOrgEx(nint dc,int x,int y,nint old);
    private void Capture(string destination)
    {
        nint dc=GetDC(Handle), target=CreateCompatibleDC(dc);
        nint image=CreateCompatibleBitmap(dc,width,height);
        var old=SelectObject(target,image);
        Paint(target);
        if (IsWindowVisible(edit) && GetWindowRect(edit,out var input) && GetWindowRect(Handle,out var parent))
        {
            SetViewportOrgEx(target,input.X-parent.X,input.Y-parent.Y,0);
            SendMessageW(edit,0x318,target,12);
            SetViewportOrgEx(target,0,0,0);
        }
        SelectObject(target,old);
        byte[] pixels=new byte[width*height*4];
        Check(GetBitmapBits(image,pixels.Length,pixels)==pixels.Length,"window capture");
        if (destination.EndsWith("game-home.bmp") && width==800)
        {
            var colors=new HashSet<int>();
            for (int y=90;y<113;y++) for (int x=23;x<46;x++)
                colors.Add(BitConverter.ToInt32(pixels,(y*width+x)*4)&0xffffff);
            Check(colors.Count>=12,$"home focus ring has fractional corner coverage, colors={colors.Count}, fallback={reportedShapeFailure}");
        }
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
    [MTAThread]
    public static int Main(string[] args)
    {
        if (args[0].StartsWith("--") && Environment.GetEnvironmentVariable("IMAO_PROBE_DESKTOP")==null) return Run(args);
        // Keep the joining thread out of the STA on the interactive desktop.
        // A real EDIT starts text services; crossing apartments during private
        // desktop teardown can otherwise strand the worker after Run returns.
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
            ImmDisableTextFrameService(0);
            ResourceSessionPaths.UseServiceRoots(Path.Combine(args[0],"KuroMap"),Path.Combine(args[0],"KuroMapIcons"),false);
            var fake=CreateWindowExW(0,"STATIC","Map",0x90000000,0,0,2560,1440,0,0,0,0);
            Check(fake!=0,"test game window");
            var core=new CoreHostService();
            using (var idlePump=new GameServicePump(core))
            {
                const System.Reflection.BindingFlags local =
                    System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance;
                var pending=typeof(GameServicePump).GetField("reclaimPending",local)!;
                var reclaim=typeof(GameServicePump).GetMethod("ReclaimIdleBuffers",local)!;
                pending.SetValue(idlePump,true);
                idlePump.ObserveActivity(8000);
                reclaim.Invoke(idlePump,[9200L]);
                Check((bool)pending.GetValue(idlePump)!,"retain deferred cleanup while a guide is active");
                reclaim.Invoke(idlePump,[9700L]);
                Check(!(bool)pending.GetValue(idlePump)!,"finish one deferred cleanup after guide input stops");

                var slow = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                idlePump.TrackDispatch(slow.Task);
                idlePump.TrackDispatch(Task.CompletedTask);
                Check(!idlePump.DispatchIdle, "a fast command must not hide a pending guide update");
                int turns = 0;
                idlePump.Finish(() =>
                {
                    if (++turns == 2) slow.SetResult();
                });
                Check(turns >= 2 && idlePump.DispatchIdle, "return to the shell drains overlapping commands");
            }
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
            int catalogReads=0;
            var lazy=new GameToolsWindow(()=>{ ++catalogReads; return filters; },core,_=>Task.CompletedTask,"home");
            lazy.Prepare(fake);
            lazy.ShowPage("route");
            Check(catalogReads==0,"toolbar and route stay independent of the catalog");
            lazy.ShowPage("filter"); lazy.ShowPage("home"); lazy.ShowPage("filter");
            Check(catalogReads==1,"load catalog once on first use");
            lazy.Close();
            List<string> sent=[];
            GameToolsWindow Create()
            {
                var ui=new GameToolsWindow(filters,core,k=>{sent.Add(k);return Task.CompletedTask;},"home");
                ui.Prepare(fake);ShowWindow(ui.Handle,5);SetActiveWindow(ui.Handle);
                return ui;
            }
            var ui=Create();
            Check(ui.Handle==GetForegroundWindow(),"active test HWND");
            void Pad(GamepadAction a) => ui.HandleGamepadAsync(a).GetAwaiter().GetResult();
            string? Target(Slot slot) => ui.At(ui.Hit((nint)(ui.S(slot.X+slot.W/2)|(ui.S(slot.Y+slot.H/2)<<16))));
            void CheckLayout()
            {
                for(int i=0;i<ui.slots.Length;i++)
                {
                    var slot=ui.Visible(ui.slots[i]);
                    if (slot.W==0 || !slot.Pinned && (slot.Y<ui.clipTop || slot.Bottom>ui.limit)) continue;
                    if (slot.X<0 || slot.End>ui.LogicalWidth || Target(slot)!=ui.entries[i].Key)
                        throw new InvalidOperationException($"slot mismatch {ui.Page} {ui.entries[i].Key} {slot}");
                }
            }
            ui.Capture(Path.Combine(temp,"game-home.bmp"));
            Check(ui.width==ui.S(600) && ui.height==ui.S(225) && ui.slots[0].Y==ui.slots[1].Y &&
                Target(ui.back)=="back" && Target(ui.close)=="close","home layout and separate exit and back actions");
            CheckLayout();
            ui.HandleGamepadAsync(GamepadAction.Right).GetAwaiter().GetResult();
            ui.HandleGamepadAsync(GamepadAction.Accept).GetAwaiter().GetResult();
            Check(sent.SequenceEqual(["page:filter"]),"controller selection on home page");
            ui.ShowPage("filter");
            // Baseline must exercise WM_PAINT and the edit control, just like every cycle.
            while(PeekMessageW(out var initial,0,0,0,1)) DispatchMessageW(ref initial);
            ui.Capture(Path.Combine(temp,"game-filter.bmp"));
            Check(ui.category?.Name=="收集物" && ui.height==ui.S(520) && ui.columns==4 &&
                ui.entries[ui.selected].Key=="categories","filter opens on the original category and toolbar");
            CheckLayout();
            Pad(GamepadAction.Accept);
            Check(ui.groupPage=="categories" && ui.entries[ui.selected].Active,"category picker anchors current choice");
            Pad(GamepadAction.Back);
            Check(ui.groupPage=="" && sent.Count==1,"back closes picker without returning to game");
            Pad(GamepadAction.Down);
            Check(ui.selected==ui.gridStart,"down enters results without activating a bulk button");
            Check(ui.FilterHint.Contains("1") && ui.FilterHint.Contains("A"),"contextual pad hint");
            Pad(GamepadAction.Up);
            Pad(GamepadAction.Right);
            var returnKey=ui.entries[ui.selected].Key;
            Pad(GamepadAction.Down);
            Pad(GamepadAction.Up);
            Check(returnKey!="categories" && ui.entries[ui.selected].Key==returnKey,"return to originating toolbar action");
            Pad(GamepadAction.Down);
            var card=ui.Visible(ui.slots[ui.gridStart]);
            var at=(nint)(ui.S(card.X+24)|(ui.S(card.Y+24)<<16));
            SendMessageW(ui.Handle,0x200,0,at);
            SendMessageW(ui.Handle,0x2a1,0,at);
            Check(ui.tooltip && ui.TooltipText==ui.byId[ui.visibleIds[0]].Detail,"card tooltip includes name, category and id");
            ui.Capture(Path.Combine(temp,"game-tooltip.bmp"));
            SendMessageW(ui.Handle,0x2a3,0,0);
            Check(!ui.tooltip && ui.hover==-1,"clear tooltip on leave");
            var gap=ui.Visible(ui.slots[ui.entries.FindIndex(e=>e.Key=="gapFill")]);
            var gapAt=(nint)(ui.S(gap.X+10)|(ui.S(gap.Y+10)<<16));
            SendMessageW(ui.Handle,0x200,0,gapAt);
            SendMessageW(ui.Handle,0x2a1,0,gapAt);
            Check(ui.TooltipText==GameToolPages.GapFillDescription,"gap fill keeps the original explanation");
            SendMessageW(ui.Handle,0x2a3,0,0);
            Pad(GamepadAction.Right);
            Check(ui.selected==ui.gridStart+1,"left stick moves across results");
            ui.Select(ui.entries.Count-1);
            Check(ui.scroll>0 && ui.Visible(ui.slots[0])==ui.slots[0] && ui.Visible(ui.slots[^1]).Bottom<=ui.limit,
                "scrolling keeps toolbar fixed and last card visible");
            CheckLayout();
            ui.Select(0);
            Pad(GamepadAction.Left);
            Pad(GamepadAction.Accept);
            Check(GetFocus()==ui.edit && IsWindowVisible(ui.edit),"search retains a real text editor");
            SetWindowTextW(ui.edit,"奇藏箱");
            Check(ui.visibleIds.Count>0 && ui.visibleIds.All(id=>ui.byId[id].Name.Contains("奇藏箱")),
                "filter updates from edit control");
            SetWindowTextW(ui.edit,"");
            SetFocus(ui.Handle);
            ui.InvokeAsync("selected").GetAwaiter().GetResult();
            Check(ui.visibleIds.Contains(first.Id) && !ui.visibleIds.Contains(second.Id),"filter selected only");
            ui.InvokeAsync("item:"+first.Id).GetAwaiter().GetResult();
            Check(!first.IsEnabled && ui.selected==0,"removal does not arm the next item");
            ui.InvokeAsync("clear-search").GetAwaiter().GetResult();
            ui.InvokeAsync("characters").GetAwaiter().GetResult();
            Check(ui.entries.Count>1,"character presets");
            Check(ui.mode=="characters" && ui.entries.Any(e=>e.Key=="preset"),"character preset toolbar");
            ui.InvokeAsync("selected").GetAwaiter().GetResult();
            ui.InvokeAsync("preset").GetAwaiter().GetResult();
            Check(ui.groupPage=="preset" && ui.entries.Count>ui.gridStart,"open presets");
            ui.Capture(Path.Combine(temp,"game-preset.bmp"));
            CheckLayout();
            ui.InvokeAsync("back").GetAwaiter().GetResult();
            ui.InvokeAsync("categories").GetAwaiter().GetResult();
            ui.InvokeAsync("group:category:敌人").GetAwaiter().GetResult();
            Check(ui.entries.Any(e=>e.Key=="enemy"), "enemy category exposes the filter entry");
            int enemyCount=ui.visibleIds.Count;
            var version=filters.Version;
            ui.InvokeAsync("enemy").GetAwaiter().GetResult();
            Check(ui.EditingEnemy && ui.entries.Count>12 && ui.maxScroll>0,"scrollable enemy options");
            CheckLayout();
            ui.Capture(Path.Combine(temp,"enemy-options.bmp"));
            ui.InvokeAsync("facet:Set:1").GetAwaiter().GetResult();
            ui.InvokeAsync("facet:Cost:3").GetAwaiter().GetResult();
            ui.InvokeAsync("facet:Material:41100024").GetAwaiter().GetResult();
            ui.Select(ui.entries.Count-1);
            CheckLayout();
            Pad(GamepadAction.Accept);
            Check(ui.visibleIds.Count>0 && ui.visibleIds.Count<enemyCount && filters.Version==version &&
                ui.entries[ui.selected].Key=="enemy" && ui.visibleIds.All(id=>ui.byId[id].Item.Enemy is { } tags &&
                    tags.Sets.Contains("1") && tags.Costs.Contains("3") && tags.Materials.Contains("41100024")),
                "enemy intersection only changes visible items");
            CheckLayout();
            Pad(GamepadAction.Accept);
            ui.InvokeAsync("resetEnemy").GetAwaiter().GetResult();
            Pad(GamepadAction.Back);
            Check(ui.enemyFilter.Count==3 && !ui.EditingEnemy, "gamepad back cancels draft");
            ui.InvokeAsync("clearEnemy").GetAwaiter().GetResult();
            Check(ui.visibleIds.Count==enemyCount && filters.Version==version, "clear enemy chips restores results without saving");
            using (var shortcuts = new MapToolsController(core,filters))
            {
                var surface=typeof(MapToolsController).GetField("window",
                    System.Reflection.BindingFlags.Instance|System.Reflection.BindingFlags.NonPublic)!;
                surface.SetValue(shortcuts,ui);
                long clock=Environment.TickCount64;
                void Feed(GamepadButtons buttons, int elapsed=50) => shortcuts.Feed(new(true,0,buttons),clock+=elapsed);
                Feed(GamepadButtons.None);
                ui.InvokeAsync("enemy").GetAwaiter().GetResult();
                Feed(GamepadButtons.None);
                Feed(GamepadButtons.A);
                Feed(GamepadButtons.None);
                int focusBefore=ui.selected;
                Check(ui.enemyDraft?.Count==1 && focusBefore==0,"first facet selected without leaving the grid");
                Feed(GamepadButtons.X);
                Feed(GamepadButtons.X,180);
                Feed(GamepadButtons.X,180);
                Check(ui.enemyFeedback.Phase==EnemyPadPhase.HoldingReset && ui.enemyFeedback.Progress==0.6 &&
                    ui.enemyDraft?.Count==1 && ui.selected==focusBefore,"X shows proportional progress without moving focus");
                ui.Capture(Path.Combine(temp,"enemy-hold.bmp"));
                Feed(GamepadButtons.None);
                Check(ui.enemyFeedback==default && ui.enemyDraft?.Count==1,"short X cancels the reset");
                Feed(GamepadButtons.X);
                for(int i=0;i<4;i++) Feed(GamepadButtons.X,150);
                Check(ui.enemyFeedback.Phase==EnemyPadPhase.ResetDone && ui.enemyDraft?.Count==0 && ui.EditingEnemy &&
                    ui.selected==focusBefore && filters.Version==version,"holding X resets only the draft at the same focus");
                ui.Capture(Path.Combine(temp,"enemy-reset.bmp"));
                Feed(GamepadButtons.None);
                Feed(GamepadButtons.A);
                Feed(GamepadButtons.None);
                Feed(GamepadButtons.Y);
                Check(ui.enemyFeedback.Phase==EnemyPadPhase.PressingApply && ui.EditingEnemy,"Y press lights up Apply");
                Feed(GamepadButtons.None);
                Check(!ui.EditingEnemy && ui.enemyFeedback.Phase==EnemyPadPhase.Applied && ui.enemyFilter.Count==1 &&
                    ui.entries[ui.selected].Key=="enemy" && ui.visibleIds.Count<enemyCount && filters.Version==version,
                    "Y applies from the grid, restores focus, and leaves map selection alone");
                ui.Capture(Path.Combine(temp,"enemy-applied.bmp"));
                Feed(GamepadButtons.None,1100);
                Check(ui.enemyFeedback==default,"application confirmation clears");
                ui.InvokeAsync("remove:Set:1").GetAwaiter().GetResult();
                surface.SetValue(shortcuts,null);
            }
            ui.ShowPage("route");
            ui.RenderRoute(new(){Enabled=true,SelectedCount=4,Start=new(){Valid=true}});
            ui.Capture(Path.Combine(temp,"game-route.bmp"));
            CheckLayout();
            Check(ui.height==ui.S(370) && ui.slots[0].Y!=ui.slots[^1].Y && ui.slots[5].W>ui.slots[0].W,
                "route toolbar wraps by label width");
            Check(ui.entries.Any(e=>e.Key=="generate" && e.Enabled),"preview enabled with start");
            var before=ui.height;
            ui.SetCanvas("lasso");
            ui.Capture(Path.Combine(temp,"game-canvas.bmp"));
            Check(ui.height<before && ui.entries.Single().Key=="back","canvas contracts with a cancel action");
            Check(ui.maxScroll==0 && ui.height==ui.S(190),"canvas instructions fit the compact panel");
            ui.SetCanvas("pan");
            ui.ShowPage("routes");
            ui.RenderRoutes(new(){CurrentCollection="a",Collections=[new(){Id="a",Name="沿岸",Current=true,RouteCount=1}],
                SavedRoutes=[new(){Id="one",Collection="a",Name="沿岸巡游",SceneName="黯原",StopCount=5},
                    new(){Id="two",Collection="b",Name="其它合集"}]},false,"",0);
            ui.Capture(Path.Combine(temp,"game-routes.bmp"));
            CheckLayout();
            Check(ui.height==ui.S(700) && ui.editor.Y>ui.slots[ui.entries.FindIndex(e=>e.Key=="switch:one")].Bottom &&
                ui.entries.Any(e=>e.Key=="resetDaily" && !e.Enabled),"saved list precedes hand drawing and keeps disabled controls");
            Check(ui.entries.Any(e=>e.Key=="switch:one") && ui.entries.All(e=>e.Key!="switch:two"),"collection scope");
            var choose=ui.ChooseFarmAsync();
            Check(ui.entries[ui.selected].Key=="yes" && ui.entries[1].Label=="不开启并绘制","original farming choices");
            ui.Capture(Path.Combine(temp,"game-farm.bmp"));
            ui.HandleHandFarmGamepad(GamepadAction.Right);ui.HandleHandFarmGamepad(GamepadAction.Accept);
            Check(choose.IsCompleted && choose.Result==false,"ordinary hand route choice");
            var reset=ui.ConfirmDailyAsync(new(){Name="路线",RefreshableCount=2});
            Check(ui.entries[ui.selected].Key=="cancel","reset defaults to cancel");
            ui.HandleHandFarmGamepad(GamepadAction.Back);
            Check(!reset.GetAwaiter().GetResult(),"daily reset cancellation");
            ui.RenderRoutes(new(){CurrentCollection="a",Collections=[new(){Id="a",Name="沿岸",Current=true,RouteCount=18}],
                CurrentRoute=new(){Id="0",Name="沿岸巡游",Stops=[new(){NameId=first.Id}]},
                SavedRoutes=Enumerable.Range(0,18).Select(i=>new SavedAutomaticRoute{Id=i.ToString(),Name="沿岸巡游 "+i,
                    Collection="a",SceneName="黯原",StopCount=5,Kinds=[new(){Name=first.Name,IconPath=first.Item.IconPath}]}).ToArray()},
                true,"沿岸巡游",1);
            ui.Capture(Path.Combine(temp,"game-active-routes.bmp"));
            CheckLayout();
            ui.Select(ui.entries.Count-1);
            Check(ui.scroll>0 && ui.Visible(ui.editor).Bottom<=ui.limit,"long route list scrolls to name entry and creation");
            CheckLayout();
            Check(SetWindowPos(fake,0,0,0,530,640,0x14),"narrow game viewport");
            ui.ShowPage("home");
            Check(ui.slots[0].Y<ui.slots[1].Y && ui.height==ui.S(320),"narrow home stacks the tools");
            CheckLayout();
            ui.ShowPage("filter");
            ui.Capture(Path.Combine(temp,"game-narrow.bmp"));
            ui.Select(ui.entries.Count-1);
            CheckLayout();
            Check(SetWindowPos(fake,0,0,0,1280,720,0x14),"720p game viewport");
            ui.ShowPage("route");
            CheckLayout();
            ui.Close();
            using (var english=new FilterSelectionService(filters.Catalog,new Dictionary<string,bool>(),
                (_,_) => (true,""),(_,_)=>Task.FromResult(true),english:true))
            {
                ui=new GameToolsWindow(english,core,_=>Task.CompletedTask,"filter");
                ui.Prepare(fake);ShowWindow(ui.Handle,5);SetActiveWindow(ui.Handle);
                Check(ui.entries[0].Label=="Collectibles" && ui.SearchHint=="Search points or materials" &&
                    !ui.entries.Single(e=>e.Key=="disable").Enabled,"English categories and bulk action state");
                Pad(GamepadAction.Accept);
                ui.InvokeAsync("characters").GetAwaiter().GetResult();
                Check(ui.SearchHint==english.PresetSearch && ui.entries[0].Label=="Character materials","English preset search");
                ui.Capture(Path.Combine(temp,"game-english.bmp"));
                CheckLayout();
                ui.Close();
            }
            using var process=Process.GetCurrentProcess();
            // Drain asynchronous text-service initialization before taking
            // the baseline. Every measured open/close still owns a new EDIT.
            var ready=Environment.TickCount64+1400;
            while (Environment.TickCount64<ready)
            {
                while (PeekMessageW(out var startup,0,0,0,1)) DispatchMessageW(ref startup);
                Thread.Sleep(10);
            }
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
