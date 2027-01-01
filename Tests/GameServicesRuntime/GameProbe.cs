// 仅由 Test-GameServices.ps1 构建运行。测试进程不加载 WinUI 运行时，
// 在独立私有桌面上验证原生轻量黑曜石 GameToolsWindow 的全量布局、交互、手柄直达、资源释放与离屏像素。
using System.Diagnostics;
using System.Runtime.InteropServices;
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;

namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    [DllImport("imm32.dll")] private static extern bool ImmDisableIME(uint thread);
    [DllImport("imm32.dll")] private static extern bool ImmDisableTextFrameService(uint thread);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern nint CreateDesktopW(string name, nint device, nint mode, uint flags, uint access, nint security);
    [DllImport("user32.dll", SetLastError = true)] private static extern bool SetThreadDesktop(nint desk);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint SetActiveWindow(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern int GetGuiResources(nint process, int kind);
    [DllImport("kernel32.dll", ExactSpelling = true)] private static extern bool GetProcessHandleCount(nint process, out uint count);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint GetDC(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern int ReleaseDC(nint h, nint dc);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern int GetBitmapBits(nint bitmap, int count, byte[] pixels);

    [StructLayout(LayoutKind.Sequential)]
    private struct Queued { public nint H; public uint Id; public nint W, L; public uint At; public int X, Y; public uint Extra; }
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool PeekMessageW(out Queued message, nint h, uint a, uint b, uint mask);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint DispatchMessageW(ref Queued message);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern bool SetViewportOrgEx(nint dc, int x, int y, nint old);

    private void Capture(string destination)
    {
        nint dc = GetDC(Handle), target = CreateCompatibleDC(dc);
        nint image = CreateCompatibleBitmap(dc, width, height);
        var old = SelectObject(target, image);
        Paint(target);
        if (IsWindowVisible(edit) && GetWindowRect(edit, out var input) && GetWindowRect(Handle, out var parent))
        {
            SetViewportOrgEx(target, input.X - parent.X, input.Y - parent.Y, 0);
            SendMessageW(edit, 0x318, target, 12);
            SetViewportOrgEx(target, 0, 0, 0);
        }
        SelectObject(target, old);
        byte[] pixels = new byte[width * height * 4];
        Check(GetBitmapBits(image, pixels.Length, pixels) == pixels.Length, "window capture");
        using var file = new BinaryWriter(File.Create(destination));
        file.Write((ushort)0x4d42); file.Write(pixels.Length + 54); file.Write(0); file.Write(54);
        file.Write(40); file.Write(width); file.Write(-height); file.Write((ushort)1); file.Write((ushort)32);
        file.Write(0); file.Write(pixels.Length); file.Write(new byte[16]); file.Write(pixels);
        DeleteObject(image); DeleteDC(target); ReleaseDC(Handle, dc);
    }

    private static void Check(bool ok, string name)
    {
        if (!ok) throw new InvalidOperationException(name);
        Console.WriteLine("PASS " + name);
    }

    [MTAThread]
    public static int Main(string[] args)
    {
        if (args[0].StartsWith("--") && Environment.GetEnvironmentVariable("IMAO_PROBE_DESKTOP") == null) return Run(args);
        int result = -1;
        var thread = new Thread(() => result = Run(args));
        thread.Start();
        if (!thread.Join(35000)) { Console.Error.WriteLine("Desktop thread timed out"); Environment.Exit(4); }
        Console.WriteLine("Private desktop closed");
        return result;
    }

    private static int Run(string[] args)
    {
        try
        {
            var temp = Environment.GetEnvironmentVariable("LOCALAPPDATA")!;
            if (!File.Exists(Path.Combine(temp, "isolated.flag")) ||
                UserDataPaths.Root != Path.Combine(temp, "IMao-WinUI") ||
                !RouteFilterSnapshot.Path.StartsWith(UserDataPaths.Root, StringComparison.OrdinalIgnoreCase)) return 3;
            if (args[0].StartsWith("--"))
            {
                var name = Environment.GetEnvironmentVariable("IMAO_PROBE_DESKTOP");
                if (name == null) return global::IMao.GameServices.Program.Main(args);
                if (!name.StartsWith("IMaoProbe-") || args[0] != "--background-services") return 3;
                var desk = CreateDesktopW(name, 0, 0, 0, 0x10000000, 0);
                Check(desk != 0 && SetThreadDesktop(desk), "private service desktop");
                ImmDisableIME(0);
                var game = CreateWindowExW(0, "STATIC", "Map", 0x90000000, 0, 0, 1280, 720, 0, 0, 0, 0);
                Check(game != 0 && GetForegroundWindow() == game, "service game active");
                File.WriteAllText(Path.Combine(temp, "game.hwnd"), game.ToString());
                try { return global::IMao.GameServices.Program.Main(args); }
                finally { DestroyWindow(game); }
            }
            Check(!File.Exists(Path.Combine(AppContext.BaseDirectory, "IMao-WinUI.exe")) &&
                !File.Exists(Path.Combine(AppContext.BaseDirectory, "Microsoft.UI.Xaml.dll")), "no desktop runtime present");
            var desktop = CreateDesktopW("IMaoTools" + Environment.ProcessId, 0, 0, 0, 0x10000000, 0);
            Check(desktop != 0 && SetThreadDesktop(desktop), "private desktop, last error " + Marshal.GetLastWin32Error());
            ImmDisableIME(0);
            ImmDisableTextFrameService(0);
            ResourceSessionPaths.UseServiceRoots(Path.Combine(args[0], "KuroMap"), Path.Combine(args[0], "KuroMapIcons"), false);
            var fake = CreateWindowExW(0, "STATIC", "Map", 0x90000000, 0, 0, 2560, 1440, 0, 0, 0, 0);
            Check(fake != 0, "test game window");
            var core = new CoreHostService();

            using (var idlePump = new GameServicePump(core))
            {
                const System.Reflection.BindingFlags local =
                    System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance;
                var pending = typeof(GameServicePump).GetField("reclaimPending", local)!;
                var reclaim = typeof(GameServicePump).GetMethod("ReclaimIdleBuffers", local)!;
                pending.SetValue(idlePump, true);
                idlePump.ObserveActivity(8000);
                reclaim.Invoke(idlePump, [9200L]);
                Check((bool)pending.GetValue(idlePump)!, "retain deferred cleanup while a guide is active");
                reclaim.Invoke(idlePump, [9700L]);
                Check(!(bool)pending.GetValue(idlePump)!, "finish one deferred cleanup after guide input stops");

                var slow = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                idlePump.TrackDispatch(slow.Task);
                idlePump.TrackDispatch(Task.CompletedTask);
                Check(!idlePump.DispatchIdle, "a fast command must not hide a pending guide update");
                int turns = 0;
                idlePump.Finish(() => { if (++turns == 2) slow.SetResult(); });
                Check(turns >= 2 && idlePump.DispatchIdle, "return to the shell drains overlapping commands");
            }

            using var filters = new FilterSelectionService(core);
            Check(filters.Rows.Count > 10, "loaded installed catalog");
            var first = filters.Rows.First(); var second = filters.Rows.Skip(1).First();
            Check(filters.SetEnabled([first.Id], true) && filters.SetEnabled([second.Id], false), "seed isolated filter");

            using (var shared = new MapToolsController(core, filters))
            {
                var accept = typeof(MapToolsController).GetMethod("OnRouteChanged",
                    System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance)!;
                var route = new RoutePlanningState
                {
                    NavigationStatus = "navigating",
                    Active = new() { Id = "temporary", Name = "沿岸巡游", Stops = [new() { NameId = second.Id }] }
                };
                accept.Invoke(shared, [core, route]);
                Check(!first.IsEnabled && second.IsEnabled && shared.RouteFilterActive && !shared.NeedsShell,
                    "route borrows filter without retaining desktop");
                // 合集轮播切到其它路线、纯自由点路线和关闭按路线筛选的路线，应始终保留最初借用快照。
                var third = filters.Rows.Skip(2).First();
                accept.Invoke(shared, [core, route with { Active = route.Active! with { Id = "rotated", Stops = [new() { NameId = third.Id }] } }]);
                Check(!first.IsEnabled && !second.IsEnabled && third.IsEnabled &&
                    RouteFilterSnapshot.Load() is { } loan && loan.RouteId == "rotated" && loan.Enabled[first.Id] && !loan.Enabled[second.Id],
                    "route rotation preserves original filter snapshot");
                accept.Invoke(shared, [core, route with { Active = route.Active! with { Id = "free-only", Stops = [new() { StopKind = "free" }] } }]);
                Check(first.IsEnabled && !second.IsEnabled && shared.RouteFilterActive,
                    "free-only successor restores original filters while keeping loan");
                accept.Invoke(shared, [core, route with { Active = route.Active! with { Id = "unfiltered", FilterByRoute = false, Stops = [new() { NameId = second.Id }] } }]);
                Check(first.IsEnabled && !second.IsEnabled && shared.RouteFilterActive,
                    "FilterByRoute=false respects user filter during rotation");
                accept.Invoke(shared, [core, route]);
                Check(!first.IsEnabled && second.IsEnabled && shared.RouteFilterActive,
                    "restored route re-applies narrow filter before handoff");
            }
            using (var resumed = new MapToolsController(core, filters))
            {
                Check(resumed.RouteFilterActive, "adopt existing filter loan");
                var finish = typeof(MapToolsController).GetMethod("OnRouteChanged",
                    System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance)!;
                void FinishRoute() => finish.Invoke(resumed, [core, new RoutePlanningState { NavigationStatus = "finished" }]);
                using (File.Open(Path.Combine(UserDataPaths.Root, "FilteredItemsData.json"), FileMode.Open, FileAccess.Read, FileShare.Read))
                {
                    FinishRoute();
                    Check(filters.HasSaveError && resumed.RouteFilterActive && File.Exists(RouteFilterSnapshot.Path),
                        "locked preferences preserve the original backup");
                }
                FinishRoute();
                Check(first.IsEnabled && !second.IsEnabled && !resumed.RouteFilterActive && !File.Exists(RouteFilterSnapshot.Path),
                    "restore original filter after ownership change");
            }

            // 懒加载验证：选点与路线列表不得触发点位目录读取，首次切到筛选才加载一次。
            int catalogReads = 0;
            var lazy = new GameToolsWindow(() => { ++catalogReads; return filters; }, core, _ => Task.CompletedTask, "route");
            lazy.Prepare(fake);
            lazy.ShowPage("routes");
            Check(catalogReads == 0, "toolbar and routes stay independent of the catalog");
            lazy.ShowPage("filter"); lazy.ShowPage("route"); lazy.ShowPage("filter");
            Check(catalogReads == 1, "load catalog once on first use");
            lazy.Close();

            List<string> sent = [];
            GameToolsWindow Create()
            {
                var ui = new GameToolsWindow(filters, core, k => { sent.Add(k); return Task.CompletedTask; }, "route");
                ui.Prepare(fake); ShowWindow(ui.Handle, 5); SetActiveWindow(ui.Handle);
                return ui;
            }
            var ui = Create();
            Check(ui.Handle == GetForegroundWindow(), "active test HWND");
            void Pad(GamepadAction a) => ui.HandleGamepadAsync(a).GetAwaiter().GetResult();
            string? Target(Slot slot) => ui.At(ui.Hit((nint)(ui.S(slot.X + slot.W / 2) | (ui.S(slot.Y + slot.H / 2) << 16))));
            void CheckLayout()
            {
                for (int i = 0; i < ui.slots.Length; i++)
                {
                    var slot = ui.Visible(ui.slots[i]);
                    if (slot.W == 0 || !slot.Pinned && (slot.Y < ui.clipTop || slot.Bottom > ui.limit)) continue;
                    if (slot.X < 0 || slot.End > ui.LogicalWidth || Target(slot) != ui.entries[i].Key)
                        throw new InvalidOperationException($"slot mismatch {ui.Page} {ui.entries[i].Key} {slot}");
                }
            }

            // 1. 动效与可见性探针
            Check(GetWindowRect(ui.Handle, out var fullBounds) &&
                GamePanelMotion.ShowFrame(ui.Handle, ui.width, ui.height, ui.S(56), .45) &&
                GetWindowRect(ui.Handle, out var clippedBounds) && clippedBounds == fullBounds &&
                GamePanelMotion.ShowFrame(ui.Handle, ui.width, ui.height, ui.S(56), 1),
                "revealing the panel preserves full window bounds and releases the clip");
            Check(SetWindowPos(ui.Handle, -1, 40, 40, 0, 0, 0x11) && GamePanelMotion.Conceal(ui.Handle) &&
                !GamepadWindowVisibility.Inspect(ui.Handle).Usable, "concealed preparation cannot satisfy activation");
            Check(GamePanelMotion.ShowFrame(ui.Handle, ui.width, ui.height, ui.S(56), 0) &&
                GamepadWindowVisibility.Inspect(ui.Handle).Usable, "activation samples the visible launcher");
            Check(GamePanelMotion.ShowFrame(ui.Handle, ui.width, ui.height, ui.S(56), 1), "launcher clip restored");
            ui.ApplyBounds(ui.position);

            // 2. 选点规划 & 当前导航（1020×196 零跳动、零中转）+ 手柄 LB/RB 切签 & Y/X/长按X直达
            ui.RenderRoute(new RoutePlanningState { Enabled = false });
            Check(ui.width == ui.S(1020) && ui.height == ui.S(196) &&
                ui.entries.Count(e => e.MapTool) == 6 && ui.entries.All(e => e.Key != "page:routes") &&
                !ui.entries.Single(e => e.Key == "end").Enabled,
                "idle route workbench exposes 6 tools directly with no duplicate routes button");
            CheckLayout();

            var activeNavState = new RoutePlanningState
            {
                Enabled = true, SelectedCount = 4, Start = new() { Valid = true },
                Preview = new() { Id = "pv", Name = "预览路线" },
                AutoReplanEnabled = true,
                Active = new()
                {
                    Id = "nav1", Name = "沿岸巡游 · 紫珊瑚",
                    Stops = [new() { Key = "s1", Completed = true }, new() { Key = "s2", Skipped = true }, new() { Key = "s3" }]
                },
                NavigationStatus = "navigating",
                CurrentTarget = new() { Key = "s3", Name = "奇藏箱" }
            };
            ui.RenderRoute(activeNavState);
            Check(ui.width == ui.S(1020) && ui.height == ui.S(196) && ui.headerTabs.Count == 4 &&
                Target(ui.close) == "close", "obsidian 4-tab route workbench measures 1020x196");
            CheckLayout();
            ui.SetClearHoldProgress(0.65);
            ui.Capture(Path.Combine(temp, "obsidian-route-pad.bmp"));
            ui.SetClearHoldProgress(0);

            // RB 切签命令 & Y 直达开始指引 & X 撤销 & 长按 X 清空
            sent.Clear();
            Pad(GamepadAction.NextPage);
            Check(sent.SequenceEqual(["page:nav"]), "RB switches from route to nav");
            sent.Clear();
            Pad(GamepadAction.ToolsPrimary);
            Check(sent.SequenceEqual(["activate"]), "Y triggers primary activate when preview ready");
            sent.Clear();
            Pad(GamepadAction.ToolsSecondary);
            Check(sent.SequenceEqual(["undo"]), "X tap triggers undo");
            sent.Clear();
            Pad(GamepadAction.ToolsSecondaryHold);
            Check(sent.SequenceEqual(["clear"]), "Hold X triggers clear");

            // 方向键从最右工具无缝右移进 CTA、左移回工具轨
            // 同步校验分级触发掩码：聚焦「移动地图(tool:pan)」排除 A（防交还游戏漏键），移到「单点选择」启用 A；
            // 有选点时排除 X（留给长按清空消歧），顶层始终排除 B（防关窗漏 B 关游戏大地图）。
            ui.Select(ui.entries.FindIndex(e => e.Key == "tool:pan"));
            Check((ui.ImmediatePadButtons & GamepadButtons.A) == 0 &&
                (ui.ImmediatePadButtons & GamepadButtons.B) == 0 &&
                (ui.ImmediatePadButtons & GamepadButtons.X) == 0 &&
                (ui.ImmediatePadButtons & (GamepadButtons.LB | GamepadButtons.RB | GamepadButtons.Y)) == (GamepadButtons.LB | GamepadButtons.RB | GamepadButtons.Y),
                "route page on tool:pan keeps A/B/X off immediate mask while LB/RB/Y fire on press");
            ui.Select(ui.entries.FindIndex(e => e.Key == "tool:point"));
            Check((ui.ImmediatePadButtons & GamepadButtons.A) != 0,
                "route page on in-window tool:point enables immediate A");
            ui.Select(ui.entries.FindIndex(e => e.Key == "addVisible"));
            Pad(GamepadAction.Right);
            Check(ui.entries[ui.selected].Key == "activate", "Right from rail enters top CTA");
            Pad(GamepadAction.Down);
            Check(ui.entries[ui.selected].Key == "generate", "Down moves from top CTA to bottom CTA");
            Pad(GamepadAction.Left);
            Check(ui.entries[ui.selected].Key == "addVisible", "Left from CTA returns to rail");

            // 切到「当前导航」：同高 196px 零跳动
            ui.ShowPage("nav");
            Check(ui.width == ui.S(1020) && ui.height == ui.S(196), "nav tab preserves exact 1020x196 bounds");
            ui.Select(ui.entries.FindIndex(e => e.Key == "guide"));
            Check((ui.ImmediatePadButtons & GamepadButtons.A) == 0 && (ui.ImmediatePadButtons & GamepadButtons.X) != 0,
                "nav page on guide keeps A on-release for handoff while non-hold X is immediate");
            ui.Select(ui.entries.FindIndex(e => e.Key == "pause"));
            Check((ui.ImmediatePadButtons & GamepadButtons.A) != 0,
                "nav page on in-window pause enables immediate A");
            CheckLayout();
            ui.Capture(Path.Combine(temp, "obsidian-nav-pad.bmp"));
            sent.Clear();
            Pad(GamepadAction.ToolsPrimary);
            Pad(GamepadAction.ToolsSecondary);
            Check(sent.SequenceEqual(["replan", "farm"]), "nav Y triggers replan and X toggles farm");

            // 计算中禁止重复提交生成预览；无有效起点且 0 点时撤销仍可用（由核心校验真实历史）
            ui.ShowPage("route");
            sent.Clear();
            ui.SetBusy(true);
            ui.RenderRoute(activeNavState with { Preview = null, Computing = true });
            ui.SetBusy(false);
            ui.Select(ui.entries.FindIndex(e => e.Key == "generate"));
            Pad(GamepadAction.Accept);
            Check(sent.Count == 0, "pending preview blocks duplicate submits");
            ui.RenderRoute(new RoutePlanningState { Enabled = true, SelectedCount = 0, Start = new() { Valid = false } });
            Check(ui.entries.Single(e => e.Key == "undo").Enabled, "undo stays enabled after clearing without a valid start");
            // 手柄短按 A 聚焦到「长按清空」时不可绕过长按 X 直接清空
            ui.RenderRoute(activeNavState);
            sent.Clear();
            ui.Select(ui.entries.FindIndex(e => e.Key == "clear"));
            Pad(GamepadAction.Accept);
            Check(sent.Count == 0 && ui.notice.Contains("长按 X"), "A tap on clear cannot bypass Hold X guard");

            // 3. 选点超薄微条（54px）
            ui.RenderRoute(activeNavState);
            var beforeCanvas = ui.height;
            ui.SetCanvas("box");
            Check(ui.height == ui.S(54) && ui.height < beforeCanvas && ui.entries.Single().Key == "back",
                "canvas picking contracts into 54px obsidian strip");
            ui.Capture(Path.Combine(temp, "obsidian-canvas-strip.bmp"));
            ui.SetCanvas("pan");

            // 4. 点位筛选（暖金微底 + 裸绘图标）与声骸二级筛选
            ui.ShowPage("filter");
            while (PeekMessageW(out var initial, 0, 0, 0, 1)) DispatchMessageW(ref initial);
            ui.Capture(Path.Combine(temp, "obsidian-filter.bmp"));
            Check(ui.category?.Name == "收集物" && ui.height == ui.S(476) && ui.columns == 4 &&
                ui.entries[ui.selected].Key == "categories", "filter opens on collectibles at 476px with 4 columns");
            CheckLayout();
            Pad(GamepadAction.Accept);
            Check(ui.groupPage == "categories" && ui.entries[ui.selected].Active, "category picker anchors current choice");
            sent.Clear();
            Pad(GamepadAction.Back);
            Check(ui.groupPage == "" && sent.Count == 0, "back closes picker without returning to game");
            Pad(GamepadAction.Down);
            Check(ui.selected == ui.gridStart, "down enters results grid");

            // 验证全工具台零悬浮 Tooltip，且悬停卡片后离开正常清理 hover
            var card = ui.Visible(ui.slots[ui.gridStart]);
            var at = (nint)(ui.S(card.X + 24) | (ui.S(card.Y + 24) << 16));
            SendMessageW(ui.Handle, 0x200, 0, at);
            SendMessageW(ui.Handle, 0x2a1, 0, at);
            Check(ui.hover == ui.gridStart, "card hover tracks pointer without spawning tooltip");
            SendMessageW(ui.Handle, 0x2a3, 0, 0);
            Check(ui.hover == -1, "clear hover on leave");

            // 验证点位筛选零跳变：
            // 1) 勾选点位触发异步同步瞬间不出现「已保存，正在同步…」插行也不闪出「重试同步」按钮，clipTop 0px 跳变；
            // 2) 开关「查漏补缺」不插入正文上方长说明，clipTop 0px 跳变；
            // 3) 鼠标向下滚动后点击半露卡片、点击置顶工具按钮或触发按钮变禁用，滚动位均不跳变。
            int baseFilterClipTop = ui.clipTop;
            int baseFirstCardY = ui.slots[ui.gridStart].Y;
            var syncTcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            using (var slowSync = new FilterSelectionService(filters.Catalog, new Dictionary<string, bool>(),
                (_, _) => (true, ""), (_, _) => syncTcs.Task))
            {
                slowSync.SetConnected(true);
                Check(slowSync.SetEnabled([first.Id], true), "toggle filter item starts async sync");
                Check(slowSync.IsSyncPending && !slowSync.IsSyncBlocked,
                    "connected in-flight filter sync is not blocked and must not flash retry button");
            }
            syncTcs.TrySetResult(true);

            ui.RenderRoute(activeNavState with { GapFillModeEnabled = true, GapFillCatalogAvailable = true, GapFillVisibleCount = 12 });
            Check(ui.clipTop == baseFilterClipTop && ui.slots[ui.gridStart].Y == baseFirstCardY,
                "enabling gap-fill keeps filter clipTop and grid Y at 0px shift");
            ui.RenderRoute(activeNavState with { GapFillModeEnabled = false });
            Check(ui.clipTop == baseFilterClipTop && ui.slots[ui.gridStart].Y == baseFirstCardY,
                "disabling gap-fill keeps filter clipTop and grid Y at 0px shift");

            // 键鼠滚到中部后点击半露卡片与置顶按钮均保持滚动位置（不跳滚、不弹回顶部）
            if (ui.maxScroll > 60)
            {
                ui.usingPad = false;
                ui.keyboardFocus = false;
                ui.SetScrollImmediate(40);
                int beforeClickScroll = ui.scroll;
                int partialIdx = -1;
                for (int i = ui.gridStart; i < ui.slots.Length; i++)
                {
                    var vis = ui.Visible(ui.slots[i]);
                    if (vis.Y < ui.limit && vis.Bottom > ui.limit) { partialIdx = i; break; }
                }
                if (partialIdx >= 0)
                {
                    ui.Select(partialIdx);
                    Check(ui.scroll == beforeClickScroll,
                        $"mouse clicking partially visible filter card keeps scroll steady (before={beforeClickScroll}, after={ui.scroll})");
                }
                int enableBtnIdx = ui.entries.FindIndex(e => e.Key == "enable");
                if (enableBtnIdx >= 0)
                {
                    ui.Select(enableBtnIdx);
                    Check(ui.scroll == beforeClickScroll,
                        $"mouse clicking pinned filter toolbar button keeps scroll steady (before={beforeClickScroll}, after={ui.scroll})");
                }
                ui.SetScrollImmediate(0);
            }

            // 搜索框实时过滤 + 子类化 Enter 退焦点
            ui.Select(ui.entries.FindIndex(e => e.Key == "search"));
            Pad(GamepadAction.Accept);
            Check(GetFocus() == ui.edit && IsWindowVisible(ui.edit), "search activates native EDIT");
            SetWindowTextW(ui.edit, "奇藏箱");
            Check(ui.visibleIds.Count > 0 && ui.visibleIds.All(id => ui.byId[id].Name.Contains("奇藏箱")), "filter updates from EDIT");
            SendMessageW(ui.edit, 0x100, 13, 0);
            Check(GetFocus() == ui.Handle, "subclassed EDIT returns focus on Enter");
            SetWindowTextW(ui.edit, "");

            // 声骸二级筛选 + 长按 X 重置 + Y 应用
            int collectiblesClipTop = ui.clipTop;
            ui.InvokeAsync("categories").GetAwaiter().GetResult();
            ui.InvokeAsync("group:category:敌人").GetAwaiter().GetResult();
            Check(ui.entries.Any(e => e.Key == "enemy"), "enemy category exposes echo filter");
            Check(ui.clipTop == collectiblesClipTop,
                $"switching to enemy category at 1020px keeps single-row toolbar with 0px shift (collectibles={collectiblesClipTop}, enemy={ui.clipTop})");
            int enemyCount = ui.visibleIds.Count;
            var version = filters.Version;
            ui.InvokeAsync("enemy").GetAwaiter().GetResult();
            Check(ui.EditingEnemy && ui.entries.Count > 12, "echo/enemy filter opens");
            CheckLayout();
            ui.InvokeAsync("facet:Set:1").GetAwaiter().GetResult();
            ui.InvokeAsync("facet:Cost:3").GetAwaiter().GetResult();
            ui.Select(2);
            ui.Capture(Path.Combine(temp, "obsidian-enemy-filter.bmp"));
            using (var shortcuts = new MapToolsController(core, filters))
            {
                var surface = typeof(MapToolsController).GetField("window",
                    System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
                surface.SetValue(shortcuts, ui);
                long clock = Environment.TickCount64;
                void Feed(GamepadButtons buttons, int elapsed = 50) => shortcuts.Feed(new(true, 0, buttons), clock += elapsed);
                Feed(GamepadButtons.None);
                Feed(GamepadButtons.X);
                Feed(GamepadButtons.X, 180);
                Feed(GamepadButtons.X, 180);
                Check(ui.enemyFeedback.Phase == EnemyPadPhase.HoldingReset && ui.enemyDraft?.Count == 2, "X hold shows reset progress");
                for (int i = 0; i < 4; i++) Feed(GamepadButtons.X, 150);
                Check(ui.enemyFeedback.Phase == EnemyPadPhase.ResetDone && ui.enemyDraft?.Count == 0, "holding X resets draft");
                Feed(GamepadButtons.None);
                Feed(GamepadButtons.A);
                Feed(GamepadButtons.None);
                Feed(GamepadButtons.Y);
                Feed(GamepadButtons.None);
                Check(!ui.EditingEnemy && ui.enemyFilter.Count == 1 && ui.visibleIds.Count < enemyCount && filters.Version == version,
                    "Y applies echo filter without touching saved map selection");
                ui.InvokeAsync("clearEnemy").GetAwaiter().GetResult();
                surface.SetValue(shortcuts, null);
            }

            // 5. 路线列表（双列卡片 + 真实图标 + 手绘工作台）与确认弹窗
            // 先确保结束上一段声骸筛选（436→476）过渡，再从稳定的 476px 筛选页验证 476→460 切签不重启 DComp 舞台。
            ui.CancelHeightMorph(true);
            Check(ui.Page == "filter" && ui.height == ui.S(476) && !ui.heightMorphing,
                "settled on 476px filter before filter->routes morph regression check");
            var routesSample = new RoutePlanningState
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true, RouteCount = 4 }, new() { Id = "b", Name = "声骸锄地", RouteCount = 2 }],
                Active = new() { Id = "0", Name = "沿岸巡游 · 声匣宝箱线", Stops = [new() { Key = "k1", Completed = true }, new() { Key = "k2" }] },
                CurrentRoute = new() { Id = "0", Name = "沿岸巡游 · 声匣宝箱线", Stops = [new() { NameId = first.Id }] },
                SavedRoutes =
                [
                    new() { Id = "0", Name = "沿岸巡游 · 声匣宝箱线", Collection = "a", SceneName = "瑝珑", StopCount = 12,
                        Kinds = [new() { Name = first.Name, IconPath = first.Item.IconPath }, new() { Name = second.Name, IconPath = second.Item.IconPath }] },
                    new() { Id = "1", Name = "千形坊奇藏箱全清", Collection = "a", SceneName = "瑝珑", StopCount = 18,
                        Kinds = [new() { Name = first.Name, IconPath = first.Item.IconPath }] },
                    new() { Id = "2", Name = "潮汐之遗日常采集", Collection = "a", SceneName = "瑝珑", StopCount = 15, HandDrawn = true, RouteCategory = "daily" },
                    new() { Id = "3", Name = "七丘高地定风铎速通", Collection = "a", SceneName = "黎那汐塔", StopCount = 7, HandDrawn = true, RouteCategory = "collectible" },
                    new() { Id = "other", Name = "其它合集", Collection = "b", SceneName = "瑝珑", StopCount = 5 }
                ]
            };
            int morphStartsBeforeRoutes = ui.stage?.HeightMorphStartCount ?? 0;
            ui.ShowPage("routes");
            int morphStartsAfterShow = ui.stage?.HeightMorphStartCount ?? 0;
            long morphStartTick = ui.heightMorphStart;
            int morphStartFromH = ui.heightMorphFromH;
            bool animEnabled = ui.AnimationsEnabled();
            if (animEnabled)
            {
                Check(ui.heightMorphing && morphStartsAfterShow == morphStartsBeforeRoutes + 1 &&
                    morphStartFromH == ui.S(476) && ui.heightMorphTargetH == ui.S(460),
                    "filter->routes starts single 476->460 DComp height morph");
            }
            else
            {
                Console.WriteLine("SKIP filter->routes DComp morph check (system animations disabled)");
            }
            // 模拟切入 routes 后异步 list 的 3 次连续回刷（含新路线变化）+ SetBusy，绝不重启舞台，且首次按 A 仅收口不误触发。
            ui.SetBusy(true);
            ui.RenderRoutes(routesSample, false, "", 0);
            Check(ui.height == ui.S(460) && ui.routesColumns == 2 && ui.entries.All(e => e.Key != "switch:other"),
                "routes list renders 2-column obsidian cards at 460px within collection scope");
            CheckLayout();
            var routesExpanded = routesSample with
            {
                Revision = 3,
                SavedRoutes = [.. routesSample.SavedRoutes, new() { Id = "4", Name = "异步新增路线", Collection = "a", SceneName = "瑝珑", StopCount = 9 }]
            };
            ui.RenderRoutes(routesSample with { Revision = 2 }, false, "", 0);
            ui.RenderRoutes(routesExpanded, false, "", 0);
            ui.SetBusy(false);
            if (animEnabled)
            {
                Check((ui.stage?.HeightMorphStartCount ?? 0) == morphStartsAfterShow &&
                    ui.heightMorphing && ui.heightMorphStart == morphStartTick && ui.heightMorphFromH == morphStartFromH &&
                    ui.heightMorphTargetChanged,
                    "filter->routes mid-morph RenderRoutes and SetBusy never restart DComp stage");
                // 验证 P1-2：动画期间异步回刷改变了列表/焦点，首次按 A 仅收口呈现最新列表而不误执行旧/新切换命令。
                sent.Clear();
                ui.HandleGamepadAsync(GamepadAction.Accept).GetAwaiter().GetResult();
                Check(!ui.heightMorphing && sent.Count == 0 && ui.entries.Any(e => e.Key == "switch:4"),
                    "mid-morph target shift absorbs first Accept to reveal updated list safely");

                // 验证自然 TickMotion 收尾 + P1-1（476→196 选点→196 导航同高异页连切不脱节）。
                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                int beforeNatural = ui.stage?.HeightMorphStartCount ?? 0;
                ui.ShowPage("routes");
                ui.RenderRoutes(routesSample, false, "", 0);
                Check(ui.heightMorphing && (ui.stage?.HeightMorphStartCount ?? 0) == beforeNatural + 1,
                    "second filter->routes morph starts once and ignores mid-morph refresh");
                long morphDeadline = Environment.TickCount64 + 450;
                while (ui.heightMorphing && Environment.TickCount64 < morphDeadline)
                {
                    while (PeekMessageW(out var m, 0, 0, 0, 1)) DispatchMessageW(ref m);
                    Thread.Sleep(10);
                }
                Check(!ui.heightMorphing && !(ui.stage?.IsVisible ?? false) && !ui.cacheDirty &&
                    ui.entries.All(e => e.Key != "switch:4"),
                    "natural TickMotion completion repaints host with latest routes and clears stage");

                // 验证等量路线换位（[0,1,2,3] → [0,2,1,3]，焦点与总数不变）：
                // 动画期点击第二张卡片仅收口呈现最新顺序，再次点击才发送新位置上的 switch:2。
                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                ui.ShowPage("routes");
                Check(ui.heightMorphing && !ui.heightMorphTargetChanged,
                    "cached filter->routes starts morph without spurious target change");
                var routesReordered = routesSample with
                {
                    Revision = 4,
                    SavedRoutes = [routesSample.SavedRoutes[0], routesSample.SavedRoutes[2], routesSample.SavedRoutes[1], routesSample.SavedRoutes[3], routesSample.SavedRoutes[4]]
                };
                ui.RenderRoutes(routesReordered, false, "", 0);
                Check(ui.heightMorphing && ui.heightMorphTargetChanged,
                    "equal-count route reorder flags mid-morph target shift");
                var secondCard = ui.Visible(ui.slots[ui.entries.FindIndex(e => e.Key == "switch:2")]);
                nint cardPt = (nint)(ui.S(secondCard.X + secondCard.W / 2) | (ui.S(secondCard.Y + secondCard.H / 2) << 16));
                sent.Clear();
                SendMessageW(ui.Handle, 0x201, 1, cardPt);
                SendMessageW(ui.Handle, 0x202, 0, cardPt);
                Check(!ui.heightMorphing && sent.Count == 0,
                    "first click after equal-count reorder settles morph without launching shifted route");
                SendMessageW(ui.Handle, 0x201, 1, cardPt);
                SendMessageW(ui.Handle, 0x202, 0, cardPt);
                Check(sent.LastOrDefault() == "switch:2",
                    "second click after reveal launches reordered route");

                // 验证路线页借用筛选（loan）与纯自由点路线（count=0）：
                // 1) 开启/关闭 loan 后列表 clipTop 与卡片 Y 严格 0px 跳变，且不误触发 mid-morph 目标偏移；
                // 2) 纯自由点路线（active=true, routeName="", count=0）不会拼出「」与「0 种点位」空文案；
                // 3) 顶栏导航进度从 0/3 变为 29/29 时，4 个顶栏页签 X/W 严格 0px 横移。
                ui.RenderRoutes(routesSample, false, "", 0);
                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                ui.ShowPage("routes");
                int preLoanClipTop = ui.clipTop;
                var preLoanCard3 = ui.Visible(ui.slots[ui.entries.FindIndex(e => e.Key == "switch:3")]);
                var preTabAreas = ui.headerTabs.Select(t => t.Area).ToArray();
                ui.RenderRoutes(routesSample, true, "沿岸巡游 · 声匣宝箱线", 4);
                var postLoanCard3 = ui.Visible(ui.slots[ui.entries.FindIndex(e => e.Key == "switch:3")]);
                Check(ui.clipTop == preLoanClipTop && postLoanCard3.Y == preLoanCard3.Y && !ui.heightMorphTargetChanged,
                    $"enabling route filter loan keeps routes clipTop and card Y at 0px shift (clip {preLoanClipTop}->{ui.clipTop}, y {preLoanCard3.Y}->{postLoanCard3.Y})");
                Check(ui.loan.Contains("沿岸巡游"), "valid route filter loan populates filter-page footer notice");
                ui.RenderRoutes(routesSample, true, "", 0);
                Check(ui.loan.Length == 0, "free-only route with 0 kinds never produces empty-name loan notice");
                var manyStops = Enumerable.Range(0, 29).Select(k => new RouteStop { Key = $"k{k}", Completed = true }).ToArray();
                var finished29 = routesSample with
                {
                    NavigationStatus = "finished",
                    Active = routesSample.Active! with { Stops = manyStops }
                };
                ui.RenderRoutes(finished29, false, "", 0);
                Check(ui.headerTabs.Select(t => t.Area).SequenceEqual(preTabAreas),
                    "changing navigation progress from 1/2 to 29/29 causes 0px horizontal shift on header tabs");
                ui.RenderRoutes(routesSample, false, "", 0);

                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                ui.ShowPage("route");
                Check(ui.heightMorphing && ui.heightMorphFromH == ui.S(476) && ui.heightMorphTargetH == ui.S(196),
                    "filter->route starts 476->196 morph before rapid same-height switch");
                ui.ShowPage("nav");
                Check(ui.Page == "nav" && ui.height == ui.S(196) && !ui.heightMorphing && !(ui.stage?.IsVisible ?? false) && ui.tabSliding,
                    "476->196->196 rapid same-height switch cancels stale stage and keeps tab underline slide");

                ui.ShowPage("routes");
                ui.CancelHeightMorph(true);
                ui.RenderRoutes(routesSample, false, "", 0);
            }
            else
            {
                ui.RenderRoutes(routesSample, false, "", 0);
            }
            CheckLayout();
            ui.Capture(Path.Combine(temp, "obsidian-routes.bmp"));

            // 验证键鼠 ↔ 手柄即时互切重排：路线列表浏览底栏已统一收口（不再塞入易误解目标的 resetDaily/editFocused/deleteFocused，
            // 所有路线管理操作统一经「⋯」/右键/手柄 X 锁定目标卡片后进入管理底栏），仅保留干净引导与「新建手绘路线」CTA。
            int handSlotIdx = ui.entries.FindIndex(e => e.Key == "page:hand");
            Check(ui.entries.All(e => e.Key is not ("resetDaily" or "editFocused" or "deleteFocused")) && handSlotIdx >= 0,
                "routes browse footer omits ambiguous bottom-left manage buttons and keeps page:hand CTA");
            SendMessageW(ui.Handle, 0x200, 0, (nint)(ui.S(200) | (ui.S(200) << 16)));
            SendMessageW(ui.Handle, 0x200, 0, (nint)(ui.S(220) | (ui.S(200) << 16)));
            Check(!ui.usingPad && ui.leftShoulder.W == 0 && ui.slots[handSlotIdx].W > 0,
                "routes mouse mode hides LB/RB and keeps page:hand CTA visible");
            CheckLayout();
            Pad(GamepadAction.Down);
            Check(ui.usingPad && ui.leftShoulder.W > 0 && ui.rightShoulder.W > 0 && ui.slots[handSlotIdx].W > 0,
                "switching mouse->gamepad on routes restores LB/RB shoulders and keeps clean browse footer");
            CheckLayout();
            ui.maxScroll = Math.Max(ui.maxScroll, 120);
            SendMessageW(ui.Handle, 0x20a, (nint)((-120) << 16), 0);
            Check(!ui.usingPad && ui.leftShoulder.W == 0 && ui.slots[handSlotIdx].W > 0,
                "mouse wheel from gamepad mode immediately rearranges routes back to mouse layout");
            CheckLayout();
            Pad(GamepadAction.Up);
            Check(ui.usingPad && ui.leftShoulder.W > 0 && ui.slots[handSlotIdx].W > 0,
                "returning to gamepad mode after wheel cleanly restores gamepad layout");

            // 5b. 键鼠滚轮高精度时钟、Rolling 离屏滚动 1:1 像素一致、热缓存零重建、LRU 图标不整表清空与鼠标微移去冗余验证
            var iconRows = filters.Rows.Where(r => !string.IsNullOrEmpty(r.Item.IconPath)).Take(20).ToArray();
            var manyRoutes = new SavedAutomaticRoute[40];
            for (int ri = 0; ri < manyRoutes.Length; ri++)
            {
                var k1 = iconRows[ri % iconRows.Length];
                var k2 = iconRows[(ri + 3) % iconRows.Length];
                var k3 = iconRows[(ri + 7) % iconRows.Length];
                manyRoutes[ri] = new()
                {
                    Id = "r" + ri,
                    Name = $"测试高速滚轮路线 #{ri + 1:D2}",
                    Collection = "a",
                    SceneName = ri % 2 == 0 ? "瑝珑" : "黎那汐塔",
                    StopCount = 10 + (ri % 9),
                    Kinds =
                    [
                        new() { Name = k1.Name, IconPath = k1.Item.IconPath },
                        new() { Name = k2.Name, IconPath = k2.Item.IconPath },
                        new() { Name = k3.Name, IconPath = k3.Item.IconPath }
                    ]
                };
            }
            var stressRoutesState = new RoutePlanningState
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true, RouteCount = manyRoutes.Length }],
                SavedRoutes = manyRoutes
            };
            ui.RenderRoutes(stressRoutesState, false, "", 0);
            ui.CancelHeightMorph(true);
            ui.SetScrollImmediate(0);
            ui.usingPad = false;
            ui.SyncInputModeLayout();
            ui.ClearHover();
            RedrawWindow(ui.Handle, 0, 0, 0x0101);
            Check(ui.maxScroll > 1000 && ui.scrollFastPathValid && !ui.cacheDirty,
                "40-route list primes rolling scroll fast path");

            // 预热全部 20 种测试图标后验证热滚动零字体创建、零 PNG 重解码，并验证 12 步上下滚动与全量重绘 0 像素差异
            {
                // 先切到不同位置刷一遍确保本组图标全部入驻 LRU 缓存，再回到顶部开启严格热缓存计测
                int[] warmup = [0, 300, 600, 900, 1200, 0];
                foreach (int wy in warmup)
                {
                    ui.SetScrollImmediate(wy);
                    ui.Draw();
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                }
                int fontsBefore = ui.FontCreateCount;
                int iconsBefore = ui.IconDecodeCount;
                int fullBefore = ui.FullPaintCount;
                int rollingBefore = ui.RollingScrollPaintCount;
                int[] deltas = [1, 3, 11, 27, 45, 19, -7, -23, -41, 15, 9, -12, 1, -1, 2, -2, 8, -8, 17, -17, 33, -33, 5, -5];
                var stepMs = new List<double>(deltas.Length);

                // 逐帧辅助比对：校验每一步增量滚动后的 cacheDc 与同 scrollPx 完整重绘 0 像素差异
                int CompareCacheToFullPaint()
                {
                    nint wndDc = GetDC(ui.Handle);
                    nint actualDc = 0, refDc = 0, actualBmp = 0, refBmp = 0, actualOld = 0, refOld = 0;
                    try
                    {
                        actualDc = CreateCompatibleDC(wndDc);
                        refDc = CreateCompatibleDC(wndDc);
                        actualBmp = CreateCompatibleBitmap(wndDc, ui.width, ui.height);
                        refBmp = CreateCompatibleBitmap(wndDc, ui.width, ui.height);
                        actualOld = SelectObject(actualDc, actualBmp);
                        refOld = SelectObject(refDc, refBmp);
                        BitBlt(actualDc, 0, 0, ui.width, ui.height, ui.cacheDc, 0, 0, 0xcc0020);
                        ui.Paint(refDc);
                        SelectObject(actualDc, actualOld); actualOld = 0;
                        SelectObject(refDc, refOld); refOld = 0;
                        byte[] actualPx = new byte[ui.width * ui.height * 4];
                        byte[] refPx = new byte[ui.width * ui.height * 4];
                        if (GetBitmapBits(actualBmp, actualPx.Length, actualPx) != actualPx.Length ||
                            GetBitmapBits(refBmp, refPx.Length, refPx) != refPx.Length)
                            throw new InvalidOperationException("readback rolling vs reference bitmaps");
                        int diff = 0;
                        for (int pi = 0; pi < actualPx.Length; pi += 4)
                            if (actualPx[pi] != refPx[pi] || actualPx[pi + 1] != refPx[pi + 1] || actualPx[pi + 2] != refPx[pi + 2])
                                diff++;
                        return diff;
                    }
                    finally
                    {
                        if (actualOld != 0) SelectObject(actualDc, actualOld);
                        if (refOld != 0) SelectObject(refDc, refOld);
                        if (actualBmp != 0) DeleteObject(actualBmp);
                        if (refBmp != 0) DeleteObject(refBmp);
                        if (actualDc != 0) DeleteDC(actualDc);
                        if (refDc != 0) DeleteDC(refDc);
                        if (wndDc != 0) ReleaseDC(ui.Handle, wndDc);
                    }
                }

                int totalStepDiffs = 0;
                foreach (int d in deltas)
                {
                    ui.scrollPx = Math.Clamp(ui.scrollPx + d, 0, ui.MaxScrollPx);
                    ui.scrollCurrent = ui.scrollPx / ui.scale;
                    ui.scroll = Math.Clamp((int)Math.Round(ui.scrollCurrent), 0, ui.maxScroll);
                    ui.cacheDirty = true;
                    long t0 = Stopwatch.GetTimestamp();
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                    stepMs.Add(Stopwatch.GetElapsedTime(t0).TotalMilliseconds);
                    totalStepDiffs += CompareCacheToFullPaint();
                }
                stepMs.Sort();
                double p50 = stepMs[stepMs.Count / 2];
                double p95 = stepMs[Math.Min(stepMs.Count - 1, (int)Math.Ceiling(stepMs.Count * 0.95) - 1)];
                double maxMs = stepMs[^1];
                Console.WriteLine($"BENCH rolling-scroll 40-routes steps={deltas.Length} p50={p50:F3}ms p95={p95:F3}ms max={maxMs:F3}ms");
                Check(ui.RollingScrollPaintCount == rollingBefore + deltas.Length && ui.FullPaintCount == fullBefore,
                    "24 incremental up/down scrolls stay 100% on rolling fast path with zero full repaints");
                Check(ui.FontCreateCount == fontsBefore && ui.IconDecodeCount == iconsBefore,
                    "hot-cache rolling scroll creates 0 fonts and decodes 0 PNGs");
                Check(totalStepDiffs == 0, $"every rolling scroll step is 1:1 pixel-identical to full paint (totalDiff={totalStepDiffs})");

                // 覆盖 50%~300% 十二档缩放（含低于 100% 顶部分隔线边界与高分屏 1px AA 描边外溢），
                // 同时验证每一步均真正命中 Rolling 快速路径且顶底边界进出 0 像素差异
                double savedScale = ui.scale;
                int savedW = ui.width, savedH = ui.height;
                foreach (double testScale in new[] { 0.50, 0.60, 0.65, 0.75, 0.90, 1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0 })
                {
                    ui.scale = testScale;
                    ui.width = (int)Math.Round(1020 * testScale);
                    ui.height = (int)Math.Round(460 * testScale);
                    ui.Arrange();
                    int topEdgePx = ui.S(8);
                    ui.SetScrollImmediate(0);
                    ui.scrollPx = topEdgePx;
                    ui.scrollCurrent = topEdgePx / testScale;
                    ui.scroll = (int)Math.Round(ui.scrollCurrent);
                    ui.Draw();
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                    int[] edgeSteps = [-1, 1, -2, 3, -1, 14, -14];
                    int rollingBeforeScale = ui.RollingScrollPaintCount;
                    int fullBeforeScale = ui.FullPaintCount;
                    foreach (int ed in edgeSteps)
                    {
                        ui.scrollPx = Math.Clamp(ui.scrollPx + ed, 0, ui.MaxScrollPx);
                        ui.scrollCurrent = ui.scrollPx / testScale;
                        ui.scroll = Math.Clamp((int)Math.Round(ui.scrollCurrent), 0, ui.maxScroll);
                        ui.cacheDirty = true;
                        RedrawWindow(ui.Handle, 0, 0, 0x0101);
                        int edgeDiff = CompareCacheToFullPaint();
                        if (edgeDiff != 0)
                            throw new InvalidOperationException($"rolling edge diff at scale={testScale:F2} step={ed} scrollPx={ui.scrollPx} diff={edgeDiff}");
                    }
                    if (ui.RollingScrollPaintCount != rollingBeforeScale + edgeSteps.Length || ui.FullPaintCount != fullBeforeScale)
                        throw new InvalidOperationException($"rolling fast path missed at scale={testScale:F2}");
                }
                ui.scale = savedScale;
                ui.width = savedW;
                ui.height = savedH;
                ui.Arrange();
                ui.SetScrollImmediate(0);
                ui.Draw();
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                Console.WriteLine("PASS rolling scroll divider + AA stroke verified 0-diff across 50%..300% scales (12 scales)");

                // 验证路线页底栏临时提示开启时：clipTop 零跳变（绝不推挤路线卡片）且滚轮仍命中 Rolling 快速路径 0 像素差异。
                int clipTopBeforeNotice = ui.clipTop;
                ui.SetNotice("底栏临时提示验证：零跳变且零残影");
                Check(ui.clipTop == clipTopBeforeNotice && ui.noticeTimerActive,
                    "routes footer notice causes 0px clipTop layout shift and arms auto-clear timer");
                ui.SetScrollImmediate(0);
                ui.Draw();
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                int rollingWithNotice = ui.RollingScrollPaintCount;
                int fullWithNotice = ui.FullPaintCount;
                int noticeDiff = 0;
                foreach (int nd in new[] { 15, 29, -11, 37, -19 })
                {
                    ui.scrollPx = Math.Clamp(ui.scrollPx + nd, 0, ui.MaxScrollPx);
                    ui.scrollCurrent = ui.scrollPx / ui.scale;
                    ui.scroll = Math.Clamp((int)Math.Round(ui.scrollCurrent), 0, ui.maxScroll);
                    ui.cacheDirty = true;
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                    noticeDiff += CompareCacheToFullPaint();
                }
                Check(ui.RollingScrollPaintCount == rollingWithNotice + 5 && ui.FullPaintCount == fullWithNotice && noticeDiff == 0,
                    $"routes footer notice keeps rolling fast path 0-diff (diff={noticeDiff})");
                ui.SetNotice("");
                Check(!ui.noticeTimerActive && ui.clipTop == clipTopBeforeNotice,
                    "clearing notice stops auto-clear timer cleanly with 0px shift");
                ui.SetScrollImmediate(0);
                ui.Draw();
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
            }

            // 验证边界空滚不空启调度器、高分滚轮比例守恒（含关闭动画与开启动画双路径）、真实帧调度器平滑收敛、异步刷新不拉回视口与鼠标微抖零重绘
            {
                // 1) 关闭动画/隐藏窗口即时滚动路径：120 次 -1 微步高分滚轮（且中途插入布局刷新）累计仍应精确等于 64
                ui.SetScrollImmediate(0);
                ShowWindow(ui.Handle, 0);
                for (int k = 0; k < 120; k++)
                {
                    SendMessageW(ui.Handle, 0x20a, (nint)((-1) << 16), 0);
                    if (k is 0 or 59) ui.Arrange();
                }
                Check(Math.Abs(ui.scrollCurrent - 64.0) < 0.01 && ui.scroll == 64,
                    $"non-animated high-res wheel preserves exact fractional sum across relayout (got={ui.scrollCurrent:F2})");
                ShowWindow(ui.Handle, 5);
                SetActiveWindow(ui.Handle);

                // 2) 顶部边界空滚不启动调度器也不标脏
                ui.SetScrollImmediate(0);
                ui.Draw();
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                SendMessageW(ui.Handle, 0x20a, (nint)(120 << 16), 0);
                Check(!ui.scrollSmoothing && !ui.motionTimerActive && !ui.cacheDirty,
                    "upward wheel at scroll=0 does not start pacer or dirty cache");

                if (animEnabled)
                {
                    int paintsBeforeWheel = ui.FullPaintCount + ui.RollingScrollPaintCount;
                    int fontsBeforeWheel = ui.FontCreateCount;
                    SendMessageW(ui.Handle, 0x20a, (nint)((-60) << 16), 0); // 半格高分辨率滚轮
                    Check(Math.Abs(ui.scrollTarget - 32.0) < 0.01 &&
                          ui.FullPaintCount + ui.RollingScrollPaintCount == paintsBeforeWheel,
                        "fractional wheelDelta scales target proportionally with zero synchronous paint");
                    for (int n = 0; n < 4; n++)
                        SendMessageW(ui.Handle, 0x20a, (nint)((-120) << 16), 0);
                    Check(Math.Abs(ui.scrollTarget - 288.0) < 0.01 &&
                          ui.FullPaintCount + ui.RollingScrollPaintCount == paintsBeforeWheel,
                        "rapid burst of WM_MOUSEWHEEL coalesces target without blocking or resetting dt");

                    int rollingBeforeRun = ui.RollingScrollPaintCount;
                    int prevObservedPx = ui.scrollPx;
                    int monotonicFrames = 0;
                    bool anyReverse = false;
                    long deadline = Environment.TickCount64 + 1200;
                    while ((ui.scrollSmoothing || ui.motionTimerActive) && Environment.TickCount64 < deadline)
                    {
                        while (PeekMessageW(out var m, 0, 0, 0, 1))
                        {
                            DispatchMessageW(ref m);
                            if (ui.scrollPx != prevObservedPx)
                            {
                                if (ui.scrollPx < prevObservedPx) anyReverse = true;
                                prevObservedPx = ui.scrollPx;
                                monotonicFrames++;
                            }
                        }
                        Thread.Sleep(2);
                    }
                    Check(!ui.scrollSmoothing && !ui.motionTimerActive && Math.Abs(ui.scrollCurrent - 288.0) < 0.5 && ui.scroll == 288,
                        $"pacer smoothly converges to target scroll=288 and stops cleanly (frames={monotonicFrames})");
                    Check(!anyReverse && monotonicFrames >= 4 && ui.RollingScrollPaintCount > rollingBeforeRun && ui.FontCreateCount == fontsBeforeWheel,
                        "pacer scroll animation is monotonic, uses rolling fast path, and allocates 0 fonts");
                }
                else
                {
                    ui.SetScrollImmediate(288);
                    ui.Draw();
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                }

                // 3) 键鼠滚动停稳后注入异步 RenderRoutes 刷新，视口必须停留在 288 而不是被拽回顶部首张焦点卡
                ui.RenderRoutes(stressRoutesState with { Revision = 99 }, false, "", 0);
                Check(ui.scroll == 288 && !ui.usingPad,
                    "post-scroll async RenderRoutes in mouse mode preserves scrolled viewport without yanking to card 0");

                // 4) 验证 WM_MOUSEMOVE 在同一张卡片内微抖（>=2px 但 hover 未变）不标脏也不重绘
                var firstCard = ui.slots[ui.routesGridStart];
                int cardCenterX = ui.S(firstCard.X + 40);
                int cardCenterY = ui.S(firstCard.Y + 40) - ui.scrollPx;
                if (cardCenterY < ui.S(ui.clipTop) + 8 || cardCenterY >= ui.S(ui.limit) - 8)
                {
                    ui.SetScrollImmediate(0);
                    ui.Draw();
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                    cardCenterY = ui.S(firstCard.Y + 40);
                }
                SendMessageW(ui.Handle, 0x200, 0, (nint)(cardCenterX | (cardCenterY << 16)));
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                int fullBeforeJitter = ui.FullPaintCount;
                Check(!ui.cacheDirty && ui.hover == ui.routesGridStart, "mouse settles hover on first route card");
                for (int j = 1; j <= 10; j++)
                {
                    int jx = cardCenterX + (j % 2 == 0 ? 4 : -4);
                    int jy = cardCenterY + (j % 3) * 3;
                    SendMessageW(ui.Handle, 0x200, 0, (nint)(jx | (jy << 16)));
                }
                Check(!ui.cacheDirty && ui.FullPaintCount == fullBeforeJitter,
                    "WM_MOUSEMOVE micro-jitter inside same card triggers 0 dirty flags and 0 repaints");
            }

            // 验证全部 602 项点位筛选跨过 120 项及 256 项上限时 LRU 严格逐条淘汰，绝不触发整表清空
            {
                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                ui.InvokeAsync("categories").GetAwaiter().GetResult();
                ui.InvokeAsync("all").GetAwaiter().GetResult();
                Check(ui.visibleIds.Count > 260, "all-categories filter exposes >260 items for LRU eviction verification");
                int maxObservedCached = 0;
                for (int sy = 0; sy <= ui.maxScroll; sy += 260)
                {
                    ui.SetScrollImmediate(sy);
                    ui.Draw();
                    RedrawWindow(ui.Handle, 0, 0, 0x0101);
                    if (ui.CachedIconCount > maxObservedCached) maxObservedCached = ui.CachedIconCount;
                    if (maxObservedCached >= 256 && ui.CachedIconCount < 256)
                        throw new InvalidOperationException($"LRU wiped unexpectedly: {ui.CachedIconCount}");
                }
                Check(maxObservedCached == 256 && ui.CachedIconCount == 256,
                    $"icon LRU reaches and holds exact cap=256 with single-entry eviction (cached={ui.CachedIconCount})");
                ui.ShowPage("routes");
                ui.CancelHeightMorph(true);
                ui.RenderRoutes(routesSample, false, "", 0);
            }

            // 验证极窄极矮 460×400 视口下 6 个长合集名保持有界单行合集条，始终为路线卡片保留完整可视空间（绝不再出现负正文高度）；
            // 同时用独立超矮视口（460×220）继续专门钉住滚动条 trackPx < minThumbPx 安全跳过门禁，不弱化原有回归校验。
            {
                Check(SetWindowPos(fake, 0, 0, 0, 460, 400, 0x14), "extreme 460x400 viewport for single-row collection check");
                var sixLongCollections = new RoutePlanningState
                {
                    CurrentCollection = "c0",
                    Collections =
                    [
                        new() { Id = "c0", Name = "超长测试合集一", Current = true, RouteCount = 4 },
                        new() { Id = "c1", Name = "超长测试合集二", RouteCount = 4 },
                        new() { Id = "c2", Name = "超长测试合集三", RouteCount = 4 },
                        new() { Id = "c3", Name = "超长测试合集四", RouteCount = 4 },
                        new() { Id = "c4", Name = "超长测试合集五", RouteCount = 4 },
                        new() { Id = "c5", Name = "超长测试合集六", RouteCount = 4 }
                    ],
                    SavedRoutes = manyRoutes.Take(4).Select(r => r with { Collection = "c0" }).ToArray()
                };
                ui.usingPad = false;
                ui.RenderRoutes(sixLongCollections, false, "", 0);
                ui.CancelHeightMorph(true);
                ui.Draw();
                int fullBeforeExtreme = ui.FullPaintCount;
                int bodyH460 = ui.limit - ui.clipTop;
                Check(bodyH460 >= 90 && ui.collectionsOverflow && ui.leftSubTrigger.W > 0 && ui.rightSubTrigger.W > 0,
                    $"460x400 6-collection single-row bar keeps at least one full route card visible (bodyH={bodyH460})");
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                Check(ui.FullPaintCount == fullBeforeExtreme + 1 && !ui.cacheDirty,
                    $"460x400 6-collection routes repaints cleanly (bodyH={bodyH460})");

                // 专门构造两档极矮可视正文区：
                // 1) trackPx < 4 验证安全跳过；2) 4 <= trackPx < minThumbPx（且 maxScroll > 0）验证真正执行 Math.Clamp + Math.Min 而不抛异常（P1-09）。
                int savedTinyH = ui.height;
                ui.height = ui.S(ui.clipTop + ui.footerHeight + 12);
                ui.Arrange();
                int tinyTrackPx = ui.S(ui.limit - 6) - ui.S(ui.clipTop + 6);
                Check(tinyTrackPx < 4,
                    $"tiny viewport exercises trackPx < 4 skip guard (trackPx={tinyTrackPx})");
                ui.Draw();
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                Check(!ui.cacheDirty, "PaintScrollbar skips trackPx < 4 cleanly");

                int minThumbPxExpected = Math.Max(10, ui.S(18));
                ui.height = ui.S(ui.clipTop + ui.footerHeight + 22);
                ui.Arrange();
                int shortTrackPx = ui.S(ui.limit - 6) - ui.S(ui.clipTop + 6);
                Check(shortTrackPx >= 4 && shortTrackPx < minThumbPxExpected && ui.maxScroll > 0,
                    $"P1-09: short track genuinely enters 4 <= trackPx < minThumbPx clamp branch (trackPx={shortTrackPx}, minThumb={minThumbPxExpected}, maxScroll={ui.maxScroll})");
                ui.Draw();
                RedrawWindow(ui.Handle, 0, 0, 0x0101);
                Check(!ui.cacheDirty, "P1-09: PaintScrollbar handles 4 <= trackPx < minThumbPx without Math.Clamp exception");
                ui.height = savedTinyH;

                // P1-05：460×400 极窄屏下**首次进入**空尾合集 c5（无 c0->c5 切合集历史），初始焦点必须落在可见的 c5 上，绝不滞留在 W==0 隐藏合集。
                var emptyLastCollection = sixLongCollections with
                {
                    CurrentCollection = "c5",
                    Collections = sixLongCollections.Collections.Select(c => c with { Current = c.Id == "c5", RouteCount = c.Id == "c5" ? 0 : c.RouteCount }).ToArray(),
                    SavedRoutes = []
                };
                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                ui.lastRoutesCollection = "";
                ui.state = emptyLastCollection;
                ui.ShowPage("routes");
                ui.CancelHeightMorph(true);
                Check(ui.entries[ui.selected].Key == "collection:c5" && ui.slots[ui.selected].W > 0,
                    "P1-05: fresh entry into empty overflowed last collection keeps visible focus on active collection tab");

                // P1-C：460×400 极窄屏下中英文三按钮活动可重置路线管理底栏自动折行，所有按钮与右侧退出微钮严格零出界、零重叠且文字/键帽完整。
                var narrowManageState = new RoutePlanningState
                {
                    ProfileId = "p1",
                    CurrentCollection = "a",
                    Collections = [new() { Id = "a", Name = "默认合集", Current = true, RouteCount = 1 }],
                    Active = new() { Id = "0", Name = "极窄测试路线", RefreshableCount = 3, Stops = [new() { Key = "k1" }] },
                    CurrentRoute = new() { Id = "0", Name = "极窄测试路线", RefreshableCount = 3, Stops = [new() { Key = "k1" }] },
                    NavigationStatus = "navigating",
                    SavedRoutes = [new() { Id = "0", Name = "极窄测试路线", Collection = "a", SceneName = "瑝珑", StopCount = 4, HandDrawn = true }]
                };
                var prevCultNarrow = System.Globalization.CultureInfo.CurrentUICulture;
                try
                {
                    foreach (string cultName in new[] { "zh-CN", "en-US" })
                    {
                        System.Globalization.CultureInfo.CurrentUICulture = new System.Globalization.CultureInfo(cultName);
                        ui.usingPad = true;
                        ui.RenderRoutes(narrowManageState, false, "", 0);
                        ui.CancelHeightMorph(true);
                        ui.SyncInputModeLayout();
                        ui.Select(ui.routesGridStart);
                        Pad(GamepadAction.ToolsSecondary);
                        Check(ui.routeManageActive && ui.entries.Count - ui.routesFooterStart == 3 &&
                            ui.routeManageExit.W > 0 && ui.routeManageExit.End <= ui.LogicalWidth - 16,
                            $"P1-C pre-condition: 460x400 {cultName} 3-button manage footer and exit slot active");
                        CheckLayout();
                        for (int bi = ui.routesFooterStart; bi < ui.entries.Count; bi++)
                        {
                            var bs = ui.slots[bi];
                            int minPad = ui.usingPad ? 68 : 26;
                            Check(bs.X >= 16 && bs.End <= ui.LogicalWidth - 16 && bs.Bottom <= ui.LogicalHeight &&
                                bs.W >= UnitsBold(ui.entries[bi].Label, 14) + minPad,
                                $"P1-C: 460x400 {cultName} manage button '{ui.entries[bi].Label}' fits cleanly inside viewport with full 68px symmetric pad (X={bs.X}, End={bs.End}, W={bs.W}, logicalW={ui.LogicalWidth})");
                        }
                        ui.ExitRouteManage(true);
                    }

                    // P1-2：460×400 窄屏 4 条路线滚到目标卡仅露出约 26px，按 X 进入 122px 折行管理底栏后，自动最小滚动确保锁定卡仍可见。
                    System.Globalization.CultureInfo.CurrentUICulture = new System.Globalization.CultureInfo("zh-CN");
                    var fourNarrowRoutes = narrowManageState with
                    {
                        SavedRoutes =
                        [
                            new() { Id = "r0", Name = "窄屏路线一", Collection = "a", SceneName = "瑝珑", StopCount = 3 },
                            new() { Id = "r1", Name = "窄屏路线二", Collection = "a", SceneName = "瑝珑", StopCount = 3 },
                            new() { Id = "0", Name = "窄屏锁定路线三", Collection = "a", SceneName = "瑝珑", StopCount = 4, HandDrawn = true },
                            new() { Id = "r3", Name = "窄屏路线四", Collection = "a", SceneName = "瑝珑", StopCount = 3 }
                        ]
                    };
                    ui.usingPad = true;
                    ui.RenderRoutes(fourNarrowRoutes, false, "", 0);
                    ui.CancelHeightMorph(true);
                    ui.SyncInputModeLayout();
                    int card2Idx = ui.entries.FindIndex(e => e.Key == "switch:0");
                    ui.Select(card2Idx);
                    // 刻意滚动使第 3 张卡仅露出约 26px（刚好过 24px 门槛，但会被 122px 管理底栏完整盖住）。
                    int edgeScroll = Math.Clamp(ui.slots[card2Idx].Y - (ui.limit - 26), 0, ui.maxScroll);
                    ui.SetScrollImmediate(edgeScroll);
                    Check(ui.IsSlotVisiblyInViewport(card2Idx), "P1-2 pre-condition: card 2 is barely visible (26px) before manage");
                    Pad(GamepadAction.ToolsSecondary);
                    int lockedCard2Idx = ui.entries.FindIndex(e => e.Key == "switch:0");
                    Check(ui.routeManageActive && ui.managedRouteId == "0" && ui.IsSlotVisiblyInViewport(lockedCard2Idx),
                        $"P1-2: narrow 122px manage footer scrolls minimally so locked card stays visibly in viewport (scroll={ui.scroll}, limit={ui.limit})");
                    ui.ExitRouteManage(true);
                }
                finally { System.Globalization.CultureInfo.CurrentUICulture = prevCultNarrow; }

                // P1-08A：460×400 极窄屏下 4 个顶栏标签（含「当前导航」）无论键鼠还是手柄模式，均绝不越界重叠右上角关闭按钮。
                var fourTabState = emptyLastCollection with
                {
                    Active = new() { Id = "0", Name = "活动导航线", Stops = [new() { Key = "k1" }] },
                    NavigationStatus = "navigating"
                };
                foreach (bool padMode in new[] { false, true })
                {
                    ui.usingPad = padMode;
                    ui.RenderRoutes(fourTabState, false, "", 0);
                    ui.CancelHeightMorph(true);
                    ui.SyncInputModeLayout();
                    Check(ui.headerTabs.Count == 4 &&
                        ui.headerTabs[^1].Area.End <= ui.close.X &&
                        (ui.rightShoulder.W == 0 || ui.rightShoulder.End <= ui.close.X),
                        $"P1-08A: 460x400 4-tab header never overlaps close button (pad={padMode}, tabEnd={ui.headerTabs[^1].Area.End}, rbEnd={ui.rightShoulder.End}, closeX={ui.close.X})");
                }
                ui.usingPad = false;

                Check(SetWindowPos(fake, 0, 0, 0, 2560, 1440, 0x14), "restore 1440p viewport after extreme layout checks");
                ui.RenderRoutes(routesSample, false, "", 0);
                ui.CancelHeightMorph(true);
            }

            // 5c. 路线列表 X 管理锁定态、LT/RT 切合集、损坏卡聚焦、鼠标「⋯」入口、提示条零穿透与同名路线删除详情回归
            {
                // 准备 4 条路线（含同名不同点数路线 + 损坏路线 + 活动可重置路线）
                var manageState = new RoutePlanningState
                {
                    ProfileId = "p1",
                    CurrentCollection = "a",
                    Collections =
                    [
                        new() { Id = "a", Name = "默认合集", Current = true, RouteCount = 4 },
                        new() { Id = "b", Name = "声骸锄地", RouteCount = 1 }
                    ],
                    Active = new() { Id = "0", Name = "我的路线", RefreshableCount = 2, Stops = [new() { Key = "k1" }] },
                    CurrentRoute = new() { Id = "0", Name = "我的路线", RefreshableCount = 2, Stops = [new() { Key = "k1" }] },
                    NavigationStatus = "paused",
                    SavedRoutes =
                    [
                        new() { Id = "0", Name = "我的路线", Collection = "a", SceneName = "瑝珑", StopCount = 3 },
                        new() { Id = "1", Name = "我的路线", Collection = "a", SceneName = "黎那汐塔", StopCount = 5 },
                        new() { Id = "2", Name = "手绘采集线", Collection = "a", SceneName = "瑝珑", StopCount = 8, HandDrawn = true, RouteCategory = "daily" },
                        new() { Id = "3", Name = "损坏手绘", Collection = "a", SceneName = "瑝珑", StopCount = 2, HandDrawn = true, Corrupt = true },
                        new() { Id = "b0", Name = "B 合集路线", Collection = "b", SceneName = "瑝珑", StopCount = 4 }
                    ]
                };
                ui.RenderRoutes(manageState, false, "", 0);
                ui.CancelHeightMorph(true);
                ui.usingPad = true;
                ui.SyncInputModeLayout();

                // LT/RT 切换合集
                sent.Clear();
                Pad(GamepadAction.NextSubPage);
                Check(sent.SequenceEqual(["collection:b"]), "RT NextSubPage switches to next collection");
                sent.Clear();
                Pad(GamepadAction.PreviousSubPage);
                Check(sent.SequenceEqual(["collection:b"]), "LT PreviousSubPage wraps to previous collection");

                // 聚焦自动路线 id=1（非活动路线 id=0）后按 X 进入管理锁定态：
                // 1) 锁定 managedRouteId=1；2) 不得露出活动路线 id=0 的 resetDaily；
                // 3) 不再冗余塞入「返回路线」主按钮，唯一可用操作「删除路线」直接聚焦（触发二次确认且默认安全聚焦保留路线）；
                // 4) 管理态期间 CanSwitchSubPage=false 禁止 LT/RT 切合集。
                int idx1 = ui.entries.FindIndex(e => e.Key == "switch:1");
                ui.Select(idx1);
                Pad(GamepadAction.ToolsSecondary);
                Check(ui.routeManageActive && ui.managedRouteId == "1" && !ui.CanSwitchSubPage &&
                    ui.entries.All(e => e.Key != "resetDaily" && e.Key != "exitRouteManage") &&
                    ui.entries[ui.selected].Key == "deleteFocused" &&
                    ui.routeManageExit.W > 0,
                    "X on non-active auto route locks target, hides unrelated resetDaily, removes redundant exit button, and focuses deleteFocused");
                ui.Capture(Path.Combine(temp, "obsidian-routes-manage-auto-pad.bmp"));
                // B 返回原卡并解除锁定
                Pad(GamepadAction.Back);
                Check(!ui.routeManageActive && ui.entries[ui.selected].Key == "switch:1" && ui.CanSwitchSubPage,
                    "B exits route management and restores exact locked route card");

                // 聚焦手绘路线 id=2 按 X：默认落焦「修改路线」
                int idx2 = ui.entries.FindIndex(e => e.Key == "switch:2");
                ui.Select(idx2);
                Pad(GamepadAction.ToolsSecondary);
                Check(ui.routeManageActive && ui.managedRouteId == "2" && ui.entries[ui.selected].Key == "editFocused",
                    "X on hand-drawn route defaults focus to editFocused");
                Pad(GamepadAction.Up);
                Check(!ui.routeManageActive && ui.entries[ui.selected].Key == "switch:2",
                    "Up from route management footer exits and restores locked card");

                // 聚焦活动可重置路线 id=0 按 X：露出 resetDaily 且优先落焦 resetDaily 而非 deleteFocused
                int idx0 = ui.entries.FindIndex(e => e.Key == "switch:0");
                ui.Select(idx0);
                Pad(GamepadAction.ToolsSecondary);
                Check(ui.routeManageActive && ui.managedRouteId == "0" &&
                    ui.entries.Any(e => e.Key == "resetDaily" && e.Enabled) &&
                    ui.entries[ui.selected].Key == "resetDaily",
                    "X on active refreshable route exposes resetDaily and focuses it ahead of deleteFocused");
                Pad(GamepadAction.Back);

                // 损坏路线 id=3 可被方向键聚焦、按 A 友好提示不误启、按 X 可进入管理删除
                int idx3 = ui.entries.FindIndex(e => e.Key == "switch:3");
                ui.Select(idx2);
                Pad(GamepadAction.Right);
                Check(ui.selected == idx3 && ui.entries[idx3].Key == "switch:3" && !ui.entries[idx3].Enabled,
                    "corrupt route card is focusable via gamepad navigation without launching");
                sent.Clear();
                Pad(GamepadAction.Accept);
                Check(sent.Count == 0 && ui.notice.Contains("损坏"), "Accept on corrupt route shows guidance instead of launching");
                Pad(GamepadAction.ToolsSecondary);
                Check(ui.routeManageActive && ui.managedRouteId == "3" &&
                    !ui.entries.Single(e => e.Key == "editFocused").Enabled &&
                    ui.entries.Single(e => e.Key == "deleteFocused").Enabled,
                    "X on corrupt route allows deletion while keeping edit disabled");
                // 删除锁定路线后异步刷新不再包含 id=3：强制退出管理态并落回相邻卡，绝不暗中删另一条路线
                var afterDelete = manageState with
                {
                    Revision = 10,
                    SavedRoutes = manageState.SavedRoutes.Where(r => r.Id != "3").ToArray()
                };
                ui.RenderRoutes(afterDelete, false, "", 0);
                Check(!ui.routeManageActive && ui.entries[ui.selected].Key == "switch:2",
                    "vanished managed route exits management mode cleanly onto adjacent card");

                // 键鼠点击卡片右上角「⋯」直接进入管理态且绝不发送 switch:* 启动导航；同时验证底栏临时提示零跳变与按住「⋯」刷新不越界（P1-01）。
                ui.RenderRoutes(manageState, false, "", 0);
                int stableClipTop = ui.clipTop;
                ui.SetNotice("底栏临时提示测试：零列表跳变");
                Check(ui.clipTop == stableClipTop && ui.noticeTimerActive,
                    "routes footer notice keeps clipTop strictly unchanged (0px shift) and arms 3.2s auto-clear timer");
                // 验证 3.2 秒定时器到期后自动清空常规提示并卸载定时器，clipTop 始终保持零跳变。
                SendMessageW(ui.Handle, 0x113, (nint)NoticeTimerId, 0);
                Check(ui.notice.Length == 0 && !ui.noticeTimerActive && ui.clipTop == stableClipTop,
                    "NoticeTimerId expiration auto-clears regular notice cleanly with 0px layout shift");
                // 验证管理按钮与确认弹窗按钮真实 GDI 渲染宽度下，内嵌 A 键帽与文字呼吸间隙严格 >= 7px 且零贴字。
                ui.usingPad = true;
                ui.SyncInputModeLayout();
                ui.Select(ui.entries.FindIndex(e => e.Key == "switch:2"));
                Pad(GamepadAction.ToolsSecondary);
                ui.Capture(Path.Combine(temp, "obsidian-routes-manage-pad.bmp"));
                {
                    nint measureDc = GetDC(ui.Handle);
                    try
                    {
                        foreach (int bi in Enumerable.Range(ui.routesFooterStart, ui.entries.Count - ui.routesFooterStart))
                        {
                            var bs = ui.slots[bi];
                            nint fnt = ui.GetOrCreateFont(measureDc, 14, true);
                            nint oldFnt = SelectObject(measureDc, fnt);
                            Check(GetTextExtentPoint32W(measureDc, ui.entries[bi].Label, ui.entries[bi].Label.Length, out Point ext),
                                $"measure manage button '{ui.entries[bi].Label}'");
                            SelectObject(measureDc, oldFnt);
                            int gapPx = (ui.S(bs.X) + (ui.S(bs.W) - ext.X) / 2) - ui.S(bs.X + 10 + 16);
                            Check(gapPx >= ui.S(7),
                                $"manage button '{ui.entries[bi].Label}' keeps >=7px real GDI gap between 16px A-keycap and centered text (gapPx={gapPx}, min={ui.S(7)})");
                        }
                    }
                    finally { ReleaseDC(ui.Handle, measureDc); }
                }
                ui.ExitRouteManage(true);
                ui.usingPad = false;
                ui.SyncInputModeLayout();
                ui.SetNotice("");
                var card1Slot = ui.Visible(ui.slots[ui.entries.FindIndex(e => e.Key == "switch:1")]);
                var mRect = CardManageRect(card1Slot);
                nint mPt = (nint)(ui.S(mRect.X + mRect.W / 2) | (ui.S(mRect.Y + mRect.H / 2) << 16));
                sent.Clear();
                SendMessageW(ui.Handle, 0x201, 1, mPt);
                ui.RenderRoutes(manageState with { Revision = 11 }, false, "", 0);
                SendMessageW(ui.Handle, 0x202, 0, mPt);
                Check(ui.routeManageActive && ui.managedRouteId == "1" && sent.Count == 0,
                    "P1-01: holding and releasing card overflow button across async RenderRoutes enters management cleanly without OOR or navigation");
                // 键鼠态点击管理底栏右侧轻量「Esc 退出」微钮应直接退出管理态并回到原卡
                Check(ui.routeManageExit.W > 0, "mouse route management exposes clickable exit micro-button");
                ui.Capture(Path.Combine(temp, "obsidian-routes-manage-mouse.bmp"));
                nint exitPt = (nint)(ui.S(ui.routeManageExit.X + ui.routeManageExit.W / 2) | (ui.S(ui.routeManageExit.Y + ui.routeManageExit.H / 2) << 16));
                SendMessageW(ui.Handle, 0x201, 1, exitPt);
                SendMessageW(ui.Handle, 0x202, 0, exitPt);
                Check(!ui.routeManageActive && ui.entries[ui.selected].Key == "switch:1",
                    "clicking mouse Esc exit micro-button exits route management cleanly onto locked card");
                // 重新进入管理态供后续 P0-01 竞态验证
                SendMessageW(ui.Handle, 0x201, 1, mPt);
                SendMessageW(ui.Handle, 0x202, 0, mPt);
                Check(ui.routeManageActive && ui.managedRouteId == "1", "re-enter route management for race test");

                // P0-01：管理态删除确认弹窗打开期间，若被锁定路线被移动到其它合集，立即自动取消确认弹窗并提示。
                var raceDelTask = ui.ConfirmDeleteSavedAsync(manageState.SavedRoutes[1]);
                var movedTargetState = manageState with
                {
                    Revision = 12,
                    SavedRoutes = manageState.SavedRoutes.Select(r => r.Id == "1" ? r with { Collection = "b" } : r).ToArray()
                };
                ui.RenderRoutes(movedTargetState, false, "", 0);
                Check(ui.prompt == null && raceDelTask.Wait(1000) && !raceDelTask.Result &&
                    !ui.routeManageActive && ui.notice.Contains("已取消确认"),
                    "P0-01: moving managed route to another collection while delete prompt is open immediately cancels confirmation");

                // P0-A：删除确认弹窗打开期间，若目标路线被覆盖导入复用同 ID / 同名 / 同合集但内容变化（3点→12点），立即取消旧确认。
                ui.RenderRoutes(manageState with { Revision = 13 }, false, "", 0);
                ui.Select(ui.entries.FindIndex(e => e.Key == "switch:1"));
                Pad(GamepadAction.ToolsSecondary);
                var overwriteDelTask = ui.ConfirmDeleteSavedAsync(manageState.SavedRoutes[1]);
                var overwrittenState = manageState with
                {
                    Revision = 14,
                    SavedRoutes = manageState.SavedRoutes.Select(r => r.Id == "1" ? r with { StopCount = 12 } : r).ToArray()
                };
                ui.RenderRoutes(overwrittenState, false, "", 0);
                Check(ui.prompt == null && overwriteDelTask.Wait(1000) && !overwriteDelTask.Result && !ui.routeManageActive,
                    "P0-A: in-place overwrite with same ID/name/collection cancels stale delete prompt immediately");

                // P1-E：在合集 a 聚焦 deleteFocused 打开确认期间切换到非空合集 b，自动取消后焦点绝不得继承到新合集的 deleteFocused。
                ui.RenderRoutes(manageState with { Revision = 15 }, false, "", 0);
                ui.Select(ui.entries.FindIndex(e => e.Key == "switch:1"));
                Pad(GamepadAction.ToolsSecondary);
                ui.Select(ui.entries.FindIndex(e => e.Key == "deleteFocused"));
                var switchColDelTask = ui.ConfirmDeleteSavedAsync(manageState.SavedRoutes[1]);
                var switchedToB = manageState with
                {
                    Revision = 16,
                    CurrentCollection = "b",
                    Collections =
                    [
                        new() { Id = "a", Name = "默认合集", Current = false, RouteCount = 4 },
                        new() { Id = "b", Name = "声骸锄地", Current = true, RouteCount = 1 }
                    ]
                };
                ui.RenderRoutes(switchedToB, false, "", 0);
                Check(ui.prompt == null && switchColDelTask.Wait(1000) && !switchColDelTask.Result &&
                    !ui.routeManageActive && ui.entries[ui.selected].Key != "deleteFocused",
                    $"P1-E: switching to non-empty collection B cancels delete prompt without inheriting deleteFocused (key={ui.entries[ui.selected].Key})");

                // P1-D：管理态点击合集标签，即使后续异步命令未回传新快照（模拟失败/超时），管理态与浏览底栏已原子解耦。
                ui.RenderRoutes(manageState with { Revision = 17 }, false, "", 0);
                ui.Select(ui.entries.FindIndex(e => e.Key == "switch:1"));
                Pad(GamepadAction.ToolsSecondary);
                Check(ui.routeManageActive && ui.routeManageExit.W > 0, "P1-D pre-condition: manage mode active");
                sent.Clear();
                ui.InvokeAsync("collection:b").GetAwaiter().GetResult();
                Check(!ui.routeManageActive && ui.routeManageExit.W == 0 && sent.Contains("collection:b"),
                    "P1-D: exiting manage mode on collection click rebuilds browse footer atomically even before command response");

                // P1-02 / P1-A：40 条路线列表下验证：
                // 1) 滚轮滚出视口 400px 后，首次按 X 先落焦到视口内可见卡片，二次按 X 才锁定，B 保持可见；
                // 2) 非网格焦点（合集栏）按 X 且解析目标离屏时，同样先停稳并聚焦视口内可见卡而不盲锁；
                // 3) 滚轮惯性期间（wasFocusVisible=true）对离屏焦点卡按 A/Enter，立刻停稳惯性并拒绝启动离屏路线。
                ui.RenderRoutes(stressRoutesState, false, "", 0);
                ui.CancelHeightMorph(true);
                ui.Select(ui.routesGridStart);
                ui.SetScrollImmediate(400);
                ui.Draw();
                Pad(GamepadAction.ToolsSecondary);
                Check(!ui.routeManageActive && ui.entries[ui.selected].Key != "switch:r0" && ui.IsSlotVisiblyInViewport(ui.selected),
                    $"P1-02: first X after scrolling r0 offscreen snaps focus to a visibly-in-viewport card instead of blind-locking r0 (key={ui.entries[ui.selected].Key})");
                string visibleId = ui.entries[ui.selected].Key[7..];
                Pad(GamepadAction.ToolsSecondary);
                int lockedIdx = ui.entries.FindIndex(e => e.Key == "switch:" + ui.managedRouteId);
                Check(ui.routeManageActive && ui.managedRouteId == visibleId && lockedIdx >= 0 && ui.IsSlotVisiblyInViewport(lockedIdx),
                    $"P1-02: second X locks that visibly-in-viewport card (locked={ui.managedRouteId})");
                Pad(GamepadAction.Back);
                Check(!ui.routeManageActive && ui.entries[ui.selected].Key == "switch:" + visibleId && ui.IsSlotVisiblyInViewport(ui.selected),
                    "P1-02: B after managing restores exact visible card inside viewport");

                // 非网格焦点（合集标签 0）按 X，而解析目标 r0 已滚出视口：先停稳并落焦视口内可见卡，绝不直接锁屏外卡。
                ui.Select(ui.routesGridStart);
                ui.Select(0);
                ui.SetScrollImmediate(400);
                ui.Draw();
                Pad(GamepadAction.ToolsSecondary);
                Check(!ui.routeManageActive && ui.IsSlotVisiblyInViewport(ui.selected) && ui.entries[ui.selected].Key != "switch:r0",
                    "P1-A: X from collection tab when resolved route is offscreen snaps focus into viewport first without blind lock");

                // 滚轮惯性期间，逻辑焦点仍停在屏外 r0 且 ShowFocusVisual=true 时按 A，必须停稳惯性且绝不启动 r0。
                ui.Select(ui.routesGridStart);
                ui.scrollSmoothing = true;
                ui.scrollCurrent = 400;
                ui.scrollTarget = 620;
                ui.scroll = 400;
                ui.scrollPx = ui.S(400);
                ui.usingPad = true;
                sent.Clear();
                Pad(GamepadAction.Accept);
                Check(sent.Count == 0 && !ui.scrollSmoothing && ui.IsSlotVisiblyInViewport(ui.selected),
                    "P1-A: Accept on offscreen card during scroll momentum stops inertia, snaps to visible card, and never launches r0");
                ui.RenderRoutes(manageState, false, "", 0);
                ui.CancelHeightMorph(true);

                // 验证同名路线删除弹窗（3点 瑝珑 vs 5点 黎那汐塔）展示足够辨识信息 + P0-02 鼠标悬停安全钮后按 Enter/A 绝不误删 + 双向对称动画
                var delTask = ui.ConfirmDeleteSavedAsync(manageState.SavedRoutes[1]);
                Check(ui.subtitle.Contains("5 个点") && ui.subtitle.Contains("黎那汐塔") && ui.subtitle.Contains("#1"),
                    "saved route delete modal distinguishes same-name routes with stop count, map, and short id");
                // 先用手柄右移到「确认删除」，确认产生双向 ModalButton Crossfade 动画，且同页等价刷新不截断动画（P2-B）
                ui.usingPad = true;
                Pad(GamepadAction.Right);
                Check(ui.entries[ui.selected].Key == "yes" && ui.GetFocusVisual(ui.selected) == FocusVisualKind.ModalButton,
                    "modal delete button uses unified ModalButton visual kind");
                ui.Capture(Path.Combine(temp, "obsidian-modal-delete-pad-right.bmp"));
                if (ui.AnimationsEnabled())
                {
                    Check(ui.focusSliding, "modal Right starts bidirectional 140ms focus transition");
                    ui.RenderRoutes(manageState, false, "", 0);
                    Check(ui.focusSliding, "P2-B: identical same-page async refresh preserves running 140ms modal transition");
                }
                // P2-B 反向回归：管理底栏过渡期间若异步新增无关卡片导致 routesFooterStart 偏移，必须立刻清零旧插值动画防索引错位。
                Pad(GamepadAction.Back);
                Check(!delTask.GetAwaiter().GetResult(), "Back cancels temporary delete modal before P2-B negative check");
                ui.Select(ui.entries.FindIndex(e => e.Key == "switch:2"));
                Pad(GamepadAction.ToolsSecondary);
                Pad(GamepadAction.Right);
                if (ui.AnimationsEnabled())
                {
                    Check(ui.focusSliding, "P2-B negative pre-condition: manage footer transition running");
                    var addedUnrelated = manageState with
                    {
                        Revision = 20,
                        SavedRoutes = manageState.SavedRoutes.Append(new SavedAutomaticRoute
                        {
                            Id = "extra99", Name = "新增无关线", Collection = "a", SceneName = "瑝珑", StopCount = 2
                        }).ToArray()
                    };
                    ui.RenderRoutes(addedUnrelated, false, "", 0);
                    Check(!ui.focusSliding, "P2-B negative: adding unrelated card shifting routesFooterStart clears stale modalFocusCur animation");
                }
                ui.ExitRouteManage(true);
                ui.RenderRoutes(manageState, false, "", 0);
                delTask = ui.ConfirmDeleteSavedAsync(manageState.SavedRoutes[1]);
                ui.usingPad = true;
                Pad(GamepadAction.Right);
                // P2-C：使用真实生产色板（BgRaised #181B21 与悬停底 #262B36 → IvoryPlate #EEECE4）高密度扫描 1000 步，验证全程 WCAG 对比度严格 >= 4.55:1。
                double minContrast = 99.0;
                foreach (uint startBg in new[] { BgRaised, 0x262B36u })
                {
                    for (int step = 0; step <= 1000; step++)
                    {
                        uint bgSample = LerpRgb(startBg, IvoryPlate, step / 1000.0);
                        double bgL = RelativeLuminance(bgSample);
                        uint fgSample = bgL >= 0.1791 ? 0x000000u : 0xFFFFFFu;
                        double fgL = RelativeLuminance(fgSample);
                        double ratio = (Math.Max(bgL, fgL) + 0.05) / (Math.Min(bgL, fgL) + 0.05);
                        if (ratio < minContrast) minContrast = ratio;
                    }
                }
                Check(minContrast >= 4.55, $"P2-C: production palette neutral button transition keeps WCAG contrast >= 4.55:1 across 1000 samples (min={minContrast:F3})");
                // 鼠标移至「保留路线」（hover=0，隐藏手柄焦点），随后按 Enter 必须吸收盲按并切回安全按钮，绝不误删！
                var keepSlot = ui.Visible(ui.slots[0]);
                nint keepPt = (nint)(ui.S(keepSlot.X + keepSlot.W / 2) | (ui.S(keepSlot.Y + keepSlot.H / 2) << 16));
                SendMessageW(ui.Handle, 0x200, 0, keepPt);
                Check(!ui.ShowFocusVisual && ui.hover == 0,
                    "mouse hovering safe modal button hides gamepad focus cleanly (zero hover inversion)");
                SendMessageW(ui.Handle, 0x100, 13, 0);
                Check(!delTask.IsCompleted && ui.entries[ui.selected].Key == "cancel" && ui.keyboardFocus && !ui.usingPad,
                    "P0-02: Enter after mouse hovered safe button never submits hidden destructive delete and keeps keyboard mode");
                // 再验证同路径下鼠标真实移动至安全按钮后，直接按手柄 A 同样被安全吸收
                Pad(GamepadAction.Right);
                nint keepPt2 = (nint)(ui.S(keepSlot.X + keepSlot.W / 2 + 6) | (ui.S(keepSlot.Y + keepSlot.H / 2) << 16));
                SendMessageW(ui.Handle, 0x200, 0, keepPt2);
                Check(!ui.ShowFocusVisual && ui.hover == 0, "second mouse move onto safe button hides gamepad focus");
                Pad(GamepadAction.Accept);
                Check(!delTask.IsCompleted && ui.entries[ui.selected].Key == "cancel",
                    "P0-02: Gamepad A after mouse hovered safe button never submits hidden destructive delete");
                Pad(GamepadAction.Back);
                Check(!delTask.GetAwaiter().GetResult(), "Back cancels delete modal cleanly");

                // 验证手绘放弃二次确认默认聚焦安全按钮「继续编辑」
                var discardTask = ui.ConfirmHandDiscardAsync(editingExisting: true, pointCount: 6);
                Check(ui.entries[ui.selected].Key == "cancel" && ui.subtitle.Contains("6 个点"),
                    "hand discard confirmation defaults to safe continue button with point count");
                Pad(GamepadAction.Accept);
                Check(!discardTask.GetAwaiter().GetResult(), "unmoved Accept cancels hand discard");

                // 验证声骸编辑页条件卡不再被下拉菜单行提前截断（P1-17）
                ui.ShowPage("filter");
                ui.CancelHeightMorph(true);
                ui.InvokeAsync("categories").GetAwaiter().GetResult();
                ui.InvokeAsync("group:category:敌人").GetAwaiter().GetResult();
                ui.InvokeAsync("enemy").GetAwaiter().GetResult();
                Check(ui.EditingEnemy && ui.GetFocusVisual(0) == FocusVisualKind.SolidCard,
                    "P1-17: EditingEnemy facet cards use SolidCard instead of being intercepted as SolidMenuRow");
                ui.InvokeAsync("back").GetAwaiter().GetResult();

                // 验证搜索框内按 B 先退出文本编辑而不关闭面板（P1-15）
                ui.Select(ui.entries.FindIndex(e => e.Key == "search"));
                Pad(GamepadAction.Accept);
                Check(GetFocus() == ui.edit, "search EDIT gains focus before B exit test");
                sent.Clear();
                Pad(GamepadAction.Back);
                Check(GetFocus() == ui.Handle && sent.Count == 0,
                    "P1-15: Back inside search EDIT exits text input without closing workbench");

                // P1-1：英文 ChooseFarm 在手柄态两行布局下，光标静置在「Cancel」中心直接左键按下松开切键鼠单行布局，
                // 因坐标由 cancel 漂移为 yes，必须吸收该次点击而绝不误触发「Enable and draw」。
                var prevCultFarm = System.Globalization.CultureInfo.CurrentUICulture;
                try
                {
                    System.Globalization.CultureInfo.CurrentUICulture = new System.Globalization.CultureInfo("en-US");
                    ui.usingPad = true;
                    var enFarm = ui.ChooseFarmAsync();
                    ui.Capture(Path.Combine(temp, "obsidian-modal-farm-en-pad.bmp"));
                    var cancelPadSlot = ui.slots[ui.entries.FindIndex(e => e.Key == "cancel")];
                    int drawWithoutIdx = ui.entries.FindIndex(e => e.Key == "no");
                    Check(ui.slots[drawWithoutIdx].W >= UnitsBold(ui.entries[drawWithoutIdx].Label, 15) + 70,
                        $"P2-C: English 'Draw without farming' button fits symmetric 72px keycap padding (W={ui.slots[drawWithoutIdx].W})");
                    nint cancelCenter = (nint)(ui.S(cancelPadSlot.X + cancelPadSlot.W / 2) | (ui.S(cancelPadSlot.Y + cancelPadSlot.H / 2) << 16));
                    SendMessageW(ui.Handle, 0x201, 1, cancelCenter);
                    SendMessageW(ui.Handle, 0x202, 0, cancelCenter);
                    Check(!enFarm.IsCompleted,
                        "P1-1: clicking stationary cursor on gamepad Cancel in English ChooseFarm absorbs layout-shift click instead of firing Enable and draw");
                    ui.HandleHandFarmGamepad(GamepadAction.Back);
                    Check(enFarm.GetAwaiter().GetResult() is null, "English ChooseFarm cancels cleanly via Back");
                }
                finally { System.Globalization.CultureInfo.CurrentUICulture = prevCultFarm; }

                // 验证窄屏 ChooseFarm 三按钮零重叠 + SetReturnFailed 从真实非空二级菜单与管理锁状态中彻底清理
                Check(SetWindowPos(fake, 0, 0, 0, 460, 400, 0x14), "460x400 viewport for ChooseFarm modal layout check");
                var narrowFarm = ui.ChooseFarmAsync();
                CheckLayout();
                ui.HandleHandFarmGamepad(GamepadAction.Back);
                Check(narrowFarm.GetAwaiter().GetResult() is null, "460x400 ChooseFarm lays out 3 buttons cleanly without overlap");
                ui.groupPage = "categories";
                ui.routeManageActive = true;
                ui.SetReturnFailed("测试返回游戏失败提示");
                Check(ui.returnFailed && ui.entries.Count == 1 && ui.entries[0].Key == "back" &&
                    ui.groupPage.Length == 0 && !ui.routeManageActive,
                    "SetReturnFailed clears active secondary menu and route manage lock into unified retry modal");
                CheckLayout();
                ui.returnFailed = false;
                ui.notice = "";
                ui.Render(true);
                Check(SetWindowPos(fake, 0, 0, 0, 2560, 1440, 0x14), "restore 1440p viewport after ChooseFarm check");

                ui.ShowPage("routes");
                ui.CancelHeightMorph(true);
                ui.RenderRoutes(routesSample, false, "", 0);
            }

            // 进入管理底栏后，针对自动路线、损坏手绘路线、未保存预览与可重置活动路线，「修改路线」与「重置状态」可用态应精确切换
            ui.Select(ui.entries.FindIndex(e => e.Key == "switch:1"));
            Pad(GamepadAction.ToolsSecondary);
            Check(ui.routeManageActive && !ui.entries.Single(e => e.Key == "editFocused").Enabled,
                "managing automatic route disables edit action");
            Pad(GamepadAction.Back);
            ui.Select(ui.entries.FindIndex(e => e.Key == "switch:2"));
            Pad(GamepadAction.ToolsSecondary);
            Check(ui.routeManageActive && ui.entries.Single(e => e.Key == "editFocused").Enabled,
                "managing hand-drawn route enables edit action");
            Pad(GamepadAction.Back);
            ui.RenderRoutes(new()
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true }],
                CurrentRoute = new() { Id = "bad", RefreshableCount = 0 },
                CurrentRouteIsPreview = false,
                SavedRoutes = [new() { Id = "bad", Name = "损坏手绘", Collection = "a", HandDrawn = true, Corrupt = true }]
            }, false, "", 0);
            ui.Select(ui.entries.FindIndex(e => e.Key == "switch:bad"));
            Pad(GamepadAction.ToolsSecondary);
            Check(!ui.entries.Single(e => e.Key == "editFocused").Enabled && ui.entries.All(e => e.Key != "resetDaily"),
                "corrupt hand route disables edit and zero-refreshable route omits daily reset in management footer");
            Pad(GamepadAction.Back);
            ui.RenderRoutes(new()
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true }],
                CurrentRoute = new() { Id = "mix", RefreshableCount = 3 },
                CurrentRouteIsPreview = true,
                SavedRoutes = [new() { Id = "mix", Name = "潮汐之遗日常采集", Collection = "a", HandDrawn = true }]
            }, false, "", 0);
            ui.Select(ui.entries.FindIndex(e => e.Key == "switch:mix"));
            Pad(GamepadAction.ToolsSecondary);
            Check(ui.entries.All(e => e.Key != "resetDaily"), "unsaved preview omits daily reset in management footer");
            Pad(GamepadAction.Back);
            ui.RenderRoutes(new()
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true }],
                CurrentRoute = new() { Id = "mix", RefreshableCount = 3 },
                CurrentRouteIsPreview = false,
                SavedRoutes = [new() { Id = "mix", Name = "潮汐之遗日常采集", Collection = "a", HandDrawn = true }]
            }, false, "", 0);
            ui.Select(ui.entries.FindIndex(e => e.Key == "switch:mix"));
            Pad(GamepadAction.ToolsSecondary);
            Check(ui.entries.Single(e => e.Key == "resetDaily").Enabled, "saved active refreshable route enables daily reset in management footer");
            Pad(GamepadAction.Back);

            // 重置日常完成状态弹窗：展示分组统计、默认聚焦取消，右移再按 A 才确认
            var resetRoute = new AutomaticRoute
            {
                Id = "mix", Name = "日常混合线", RefreshableCount = 7,
                ResetGroups = [new() { Name = "先锋幼岩", Count = 2 }, new() { Name = "1C", Count = 1 }, new() { Name = "3C", Count = 1 }, new() { Name = "怪", Count = 1 }, new() { Name = "其它", Count = 2 }]
            };
            var cancelReset = ui.ConfirmDailyAsync(resetRoute);
            Check(ui.entries[ui.selected].Key == "cancel" && ui.subtitle.Contains("2 个先锋幼岩") && ui.subtitle.Contains("1 个1C"),
                "daily reset defaults to cancel and displays grouped scope");
            // P0-02：非红按钮确认弹窗（重置日常）在光标离窗/刷新致 hover=-1 且焦点板隐藏时，Enter 与手柄 A 均必须吸收盲按并退回安全项。
            Pad(GamepadAction.Right);
            Check(ui.entries[ui.selected].Key == "yes", "daily reset moves focus to yes before blind-accept guard check");
            var resetCancelSlot = ui.Visible(ui.slots[0]);
            nint resetCancelPt = (nint)(ui.S(resetCancelSlot.X + 18) | (ui.S(resetCancelSlot.Y + resetCancelSlot.H / 2) << 16));
            SendMessageW(ui.Handle, 0x200, 0, resetCancelPt);
            ui.ClearHover();
            Check(!ui.ShowFocusVisual && ui.hover == -1, "daily reset enters hidden-focus + no-hover state");
            SendMessageW(ui.Handle, 0x100, 13, 0);
            Check(!cancelReset.IsCompleted && ui.entries[ui.selected].Key == "cancel",
                "P0-02: Enter in ConfirmDaily with priorHover=-1 absorbs blind accept and returns to cancel");
            Pad(GamepadAction.Right);
            nint resetCancelPt2 = (nint)(ui.S(resetCancelSlot.X + 32) | (ui.S(resetCancelSlot.Y + resetCancelSlot.H / 2) << 16));
            SendMessageW(ui.Handle, 0x200, 0, resetCancelPt2);
            ui.ClearHover();
            Pad(GamepadAction.Accept);
            Check(!cancelReset.IsCompleted && ui.entries[ui.selected].Key == "cancel",
                "P0-02: Gamepad A in ConfirmDaily with priorHover=-1 absorbs blind accept and returns to cancel");
            Pad(GamepadAction.Accept);
            Check(!cancelReset.GetAwaiter().GetResult(), "unmoved Accept cancels daily reset");

            // P2-05：切至非 routes 页面（route）打开长文案确认弹窗，按 Down 滚动说明后，Select() 绝不得把 scroll 重置回 0。
            ui.ShowPage("route");
            ui.CancelHeightMorph(true);
            var longResetRoute = new AutomaticRoute
            {
                Id = "long", Name = "超长分组列表测试路线", RefreshableCount = 30,
                ResetGroups = Enumerable.Range(1, 24).Select(i => new RouteResetGroup { Name = $"长名称测试刷新点位分类第{i}项", Count = i }).ToArray()
            };
            var longResetTask = ui.ConfirmDailyAsync(longResetRoute);
            Check(ui.Page == "route" && ui.maxScroll > 0, $"long modal body on route page produces scrollable overflow (maxScroll={ui.maxScroll})");
            Pad(GamepadAction.Down);
            Check(ui.scroll > 0, $"P2-05: Down scrolls long modal body on route page without Select resetting scroll to 0 (scroll={ui.scroll})");
            Pad(GamepadAction.Back);
            Check(!longResetTask.GetAwaiter().GetResult(), "Back cancels long modal cleanly");
            ui.ShowPage("routes");
            ui.CancelHeightMorph(true);
            var acceptReset = ui.ConfirmDailyAsync(resetRoute);
            Pad(GamepadAction.Right);
            Pad(GamepadAction.Accept);
            Check(acceptReset.GetAwaiter().GetResult(), "moving Right then Accept confirms daily reset");

            // 确认删除默认聚焦安全项（保留路线），连按 A 绝不误删
            var deletion = ui.ConfirmDeleteAsync(new() { Id = "0", Name = "沿岸巡游 · 声匣宝箱线" });
            ui.Capture(Path.Combine(temp, "obsidian-confirm-delete.bmp"));
            Check(ui.entries[ui.selected].Key == "cancel", "delete confirmation defaults focus to safe cancel button");
            Pad(GamepadAction.Down);
            Check(ui.entries[ui.selected].Key == "cancel", "down does not move away from safe cancel button");
            Pad(GamepadAction.Accept);
            Check(!deletion.GetAwaiter().GetResult(), "accidental Accept cannot delete a route");

            var choose = ui.ChooseFarmAsync();
            Check(ui.entries[ui.selected].Key == "yes" && ui.entries[1].Label == "不开启并绘制", "farm prompt offers expected choices");
            ui.HandleHandFarmGamepad(GamepadAction.Right);
            ui.HandleHandFarmGamepad(GamepadAction.Accept);
            Check(choose.IsCompleted && choose.Result == false, "farm prompt choice resolves");

            // 专属手绘工作台（1020×196）：未连通时禁止保存、编辑已有路线保留原名
            ui.ShowPage("hand");
            ui.RenderRoutes(new()
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true }],
                HandDrawnPending = true, HandEditingRouteId = "2", HandEditingRouteName = "潮汐之遗日常采集",
                HandDrawnCount = 6, HandCanUndo = true, HandCanCommit = false, HandCategory = "collectible"
            }, false, "", 0);
            Check(ui.height == ui.S(196) && !ui.entries.Single(e => e.Key == "handCommit").Enabled &&
                ui.entries.Single(e => e.Key == "handUndo").Enabled,
                "hand-drawn workbench matches 196px height and disables disconnected commit");
            // 保存不可用时，从工具轨向右绝不自动落到破坏性「放弃修改」，但向下可有意识到达（并受确认弹窗保护）
            ui.Select(ui.entries.FindIndex(e => e.Key == "handUndo"));
            Pad(GamepadAction.Right);
            Check(ui.entries[ui.selected].Key == "handUndo",
                "P0-03: Right from hand rail does not auto-land on destructive handDiscard when commit is disabled");
            Pad(GamepadAction.Down);
            Check(ui.entries[ui.selected].Key == "handDiscard",
                "Down from hand rail intentionally reaches handDiscard when commit is disabled");
            ui.RenderRoutes(new()
            {
                CurrentCollection = "a",
                Collections = [new() { Id = "a", Name = "默认合集", Current = true }],
                HandDrawnPending = true, HandDrawnCount = 6, HandCanUndo = true, HandCanCommit = true, HandCategory = "collectible"
            }, false, "", 0);
            Check(ui.entries.Single(e => e.Key == "handCommit").Enabled, "connected hand draft enables commit");
            CheckLayout();
            ui.Capture(Path.Combine(temp, "obsidian-hand.bmp"));

            // 6. 窄视口（含路线页底栏折行）与英文布局
            Check(SetWindowPos(fake, 0, 0, 0, 530, 640, 0x14), "narrow game viewport");
            ui.ShowPage("route");
            CheckLayout();
            ui.ShowPage("routes");
            ui.RenderRoutes(routesSample, false, "", 0);
            ui.usingPad = false;
            ui.SyncInputModeLayout();
            Check(ui.entries.All(e => e.Key is not ("deleteFocused" or "editFocused")) &&
                ui.slots[ui.entries.FindIndex(e => e.Key == "page:hand")].W > 0,
                "narrow routes mouse browse footer stays unified and keeps page:hand visible");
            CheckLayout();
            ui.Select(ui.entries.FindIndex(e => e.Key == "switch:2"));
            Pad(GamepadAction.ToolsSecondary);
            ui.usingPad = false;
            ui.SyncInputModeLayout();
            Check(ui.routeManageActive &&
                ui.slots[ui.entries.FindIndex(e => e.Key == "deleteFocused")].W > 0 &&
                ui.slots[ui.entries.FindIndex(e => e.Key == "editFocused")].W > 0,
                "narrow routes mouse management footer wraps cleanly without dropping delete or edit");
            CheckLayout();
            ui.ExitRouteManage(true);
            ui.usingPad = true;
            ui.SyncInputModeLayout();
            Check(ui.entries.All(e => e.Key is not ("deleteFocused" or "editFocused")) &&
                ui.slots[ui.entries.FindIndex(e => e.Key == "page:hand")].W > 0,
                "narrow routes gamepad browse footer stays unified with page:hand CTA");
            CheckLayout();
            ui.ShowPage("filter");
            CheckLayout();
            Check(SetWindowPos(fake, 0, 0, 0, 1280, 720, 0x14), "720p game viewport");
            ui.ShowPage("route");
            CheckLayout();
            ui.Close();

            using (var english = new FilterSelectionService(filters.Catalog, new Dictionary<string, bool>(),
                (_, _) => (true, ""), (_, _) => Task.FromResult(true), english: true))
            {
                var prevCulture = System.Globalization.CultureInfo.CurrentUICulture;
                try
                {
                    System.Globalization.CultureInfo.CurrentUICulture = new System.Globalization.CultureInfo("en-US");
                    string savedDelEn = GameToolPages.DeleteDescription(new SavedAutomaticRoute
                    {
                        Id = "route-abc123", Name = "Alpha", SceneName = "World", StopCount = 5, HandDrawn = true
                    });
                    string autoDelEn = GameToolPages.DeleteDescription(new AutomaticRoute
                    {
                        Id = "route-xyz", Name = "Beta", SceneName = "World", HandDrawn = false, Stops = [new() { Key = "k1" }]
                    });
                    string discardEn = GameToolPages.HandDiscardDescription(editingExisting: true, pointCount: 6);
                    static bool HasCjk(string s) => s.Any(ch => ch >= '\u4e00' && ch <= '\u9fff');
                    Check(savedDelEn.Contains("Delete") && !HasCjk(savedDelEn) &&
                        autoDelEn.Contains("Delete") && !HasCjk(autoDelEn) &&
                        discardEn.Contains("Discard") && !HasCjk(discardEn),
                        $"P2-06: English delete and hand-discard descriptions contain zero Chinese fallback ({savedDelEn})");
                }
                finally { System.Globalization.CultureInfo.CurrentUICulture = prevCulture; }

                Check(SetWindowPos(fake, 0, 0, 0, 2560, 1440, 0x14), "restore 1440p viewport for 1020px English filter check");
                ui = new GameToolsWindow(english, core, _ => Task.CompletedTask, "filter");
                ui.Prepare(fake); ShowWindow(ui.Handle, 5); SetActiveWindow(ui.Handle);
                Check(ui.entries[0].Label == "Collectibles" && ui.SearchHint == "Search points or materials" &&
                    !ui.entries.Single(e => e.Key == "disable").Enabled, "English filter labels and bulk state");
                int enCollectiblesClipTop = ui.clipTop;
                CheckLayout();
                ui.InvokeAsync("categories").GetAwaiter().GetResult();
                ui.InvokeAsync("group:category:敌人").GetAwaiter().GetResult();
                Check(ui.clipTop == enCollectiblesClipTop,
                    $"English enemy category at 1020px keeps single-row toolbar with 0px shift ({enCollectiblesClipTop}->{ui.clipTop})");
                CheckLayout();
                ui.Close();
            }

            // 7. 12 轮开关句柄泄漏门禁 + 零 WinUI 模块加载验证
            using var process = Process.GetCurrentProcess();
            var ready = Environment.TickCount64 + 1400;
            while (Environment.TickCount64 < ready)
            {
                while (PeekMessageW(out var startup, 0, 0, 0, 1)) DispatchMessageW(ref startup);
                Thread.Sleep(10);
            }
            int gdi = GetGuiResources(process.Handle, 0), user = GetGuiResources(process.Handle, 1);
            Check(GetProcessHandleCount(process.Handle, out uint handlesBefore), "read baseline kernel handles");
            var watch = Stopwatch.StartNew();
            for (int i = 0; i < 12; i++)
            {
                ui = Create();
                ui.ShowPage("filter");
                SendMessageW(ui.Handle, 0x20a, (nint)((-120) << 16), 0); // 每次都实际唤醒并销毁帧调度线程，验证零内核句柄泄漏
                while (PeekMessageW(out var m, 0, 0, 0, 1)) DispatchMessageW(ref m);
                ui.Close();
                GetProcessHandleCount(process.Handle, out uint curHandles);
                Console.WriteLine($"cycle {i + 1}, elapsedMs={watch.ElapsedMilliseconds} GDI={GetGuiResources(process.Handle, 0) - gdi} USER={GetGuiResources(process.Handle, 1) - user} KERNEL={(int)curHandles - (int)handlesBefore}");
            }
            Check(GetProcessHandleCount(process.Handle, out uint handlesAfter), "read post-cycle kernel handles");
            GC.Collect();
            GC.WaitForPendingFinalizers();
            GC.Collect();
            Check(GetProcessHandleCount(process.Handle, out uint handlesAfterGc), "read post-GC kernel handles");
            Console.WriteLine($"KERNEL summary before={handlesBefore} after={handlesAfter} afterGc={handlesAfterGc} deltaRaw={(int)handlesAfter - (int)handlesBefore} deltaGc={(int)handlesAfterGc - (int)handlesBefore}");
            Check(GetGuiResources(process.Handle, 0) - gdi <= 1 && GetGuiResources(process.Handle, 1) - user <= 1, "12 open/close cycles release UI handles");
            Check((int)handlesAfterGc - (int)handlesBefore <= 6, $"12 open/close cycles with active pacer release kernel handles (deltaGc={(int)handlesAfterGc - (int)handlesBefore})");
            Check(!process.Modules.Cast<ProcessModule>().Any(m => m.ModuleName.StartsWith("Microsoft.UI", StringComparison.OrdinalIgnoreCase) ||
                m.ModuleName.Equals("IMao-WinUI.dll", StringComparison.OrdinalIgnoreCase)), "no WinUI modules loaded");

            while (PeekMessageW(out var queued, 0, 0, 0, 1)) DispatchMessageW(ref queued);
            SetActiveWindow(0);
            Check(DestroyWindow(fake), "destroy private game");
            core.DisposeAsync().AsTask().GetAwaiter().GetResult();
            return 0;
        }
        catch (Exception ex) { Console.Error.WriteLine(ex); return 1; }
    }
}
