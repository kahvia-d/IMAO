using IMao_WinUI.Models;
using IMao_WinUI.Services;
using System.Text.Json;

internal static class BackgroundPadTests
{
    internal static void Run(Action<bool, string> check)
    {
        var pad = new BackgroundPad();
        long time = 0;
        JsonElement Map(int generation = 7, bool gameplay = false) => JsonSerializer.SerializeToElement(new
        {
            available = true, gameHwnd = 42, contextGeneration = generation, profileId = "local", bigMap = !gameplay, gameplay
        });
        (bool Toggle, GamepadAction? Action) Read(GamepadButtons keys, JsonElement context = default, ulong window = 42) =>
            pad.Observe(new(true, 0, keys), context, window, time += 16);
        var toggle = ExplorationChordLatch.Chord;
        check(Read(toggle).Toggle && !Read(toggle).Toggle && !Read(0).Toggle && Read(toggle).Toggle,
            "background controller can stop and start without context and cannot repeat a held chord");
        var map = Map();
        Read(0, map);
        Read(GamepadButtons.LB, map);
        check(Read(0, Map()).Action == GamepadAction.OpenToolbar, "LB requests the toolbar on release");
        Read(GamepadButtons.RB, map);
        check(Read(0, map).Action == GamepadAction.OpenAssistant, "RB requests the point assistant");
        Read(GamepadButtons.LB, map);
        check(Read(0, Map(8)).Action == null, "changing map cancels a pending background entry");
        Read(0, map);
        Read(GamepadButtons.RB, map);
        check(Read(0, map, 44).Action == null, "losing focus cannot wake the assistant");
        var world = Map(9, true);
        Read(0, world);
        Read(GamepadButtons.LB | GamepadButtons.B, world);
        check(Read(0, world).Action == GamepadAction.CompleteCurrent, "background completion keeps the world chord");
        Read(GamepadButtons.LB | GamepadButtons.X, world);
        check(Read(0, world).Action == GamepadAction.ToggleGuide, "background guide request keeps the world chord");
        Read(GamepadButtons.LB | GamepadButtons.B, world);
        check(Read(0).Action == null && Read(0, world).Action == null, "a stale context cancels completion");
        JsonElement Guide(int id, bool picture = false, bool completed = false) => JsonSerializer.SerializeToElement(new
        {
            available = true, gameHwnd = 42, contextGeneration = 7, profileId = "local",
            nativeGuide = new { hwnd = 47, token = id, picture, canSkip = true, completed }
        });
        (bool Toggle, GamepadAction? Action) ReadSample(GamepadSample sample, JsonElement context = default, ulong window = 42) =>
            pad.Observe(sample, context, window, time += 16);
        var guide = Guide(2);
        check(Read(GamepadButtons.L3, guide).Action == null, "opening while holding LS does not steal focus");
        Read(0, guide);
        Read(GamepadButtons.LB, guide);
        check(Read(0, guide).Action == null, "a passive guide leaves shoulder taps to the game");
        check(Read(GamepadButtons.L3, guide).Action == GamepadAction.ToggleGuideFocus, "LS switches to the guide");
        Read(0, guide, 47);
        // 独立攻略窗 RB 下一张、X 放大、大图 B 返回详情均升级为按下即触发；LB 因与 LB+X/LB+B 共享前缀保持弹起消歧。
        check(Read(GamepadButtons.RB, guide, 47).Action == GamepadAction.NextPage &&
            Read(0, Guide(2), 47).Action == null, "RB turns to next page immediately on press without double firing");
        Read(GamepadButtons.LB, guide, 47);
        check(Read(0, Guide(2), 47).Action == GamepadAction.PreviousPage, "a refreshed snapshot keeps LB page ownership on release");
        check(Read(GamepadButtons.X, guide, 47).Action == GamepadAction.ExpandImage &&
            Read(0, guide, 47).Action == null, "X opens the picture immediately on press");
        var picture = Guide(3, true);
        Read(0, picture, 47);
        check(Read(GamepadButtons.B, picture, 47).Action == GamepadAction.Back &&
            Read(0, picture, 47).Action == null, "B returns from the picture immediately on press");
        Read(0, guide, 47);
        // 100% 蓄满瞬间立即提交 Complete，不再等松手才生效；松开 A 键（哪怕左摇杆已偏移）立即发出 FinishCommittedHold 关窗还焦点。
        GamepadAction? committedComplete = null;
        for (int i = 0; i < 44 && committedComplete is null; i++)
            committedComplete = Read(GamepadButtons.A, guide, 47).Action;
        check(committedComplete == GamepadAction.Complete && pad.HoldAction == GamepadAction.Complete && pad.Progress == 1,
            "holding A commits Complete immediately at 100% without waiting for release");
        check(ReadSample(new(true, 0, GamepadButtons.A, LeftX: 24000), guide, 47).Action == null,
            "continuing to hold A with displaced stick never repeats Complete or closes early");
        check(ReadSample(new(true, 0, GamepadButtons.None, LeftX: 24000), guide, 47).Action == GamepadAction.FinishCommittedHold &&
            Read(0, guide, 47).Action == null,
            "releasing A after instant commit emits FinishCommittedHold once even while stick is moving");

        // 已完成点位长按 A 撤销完成：蓄满瞬间立即提交 Complete，且不进入等待关窗状态（松手不发 FinishCommittedHold）。
        var doneGuide = Guide(2, completed: true);
        Read(0, doneGuide, 47);
        GamepadAction? undoCommit = null;
        for (int i = 0; i < 44 && undoCommit is null; i++)
            undoCommit = Read(GamepadButtons.A, doneGuide, 47).Action;
        check(undoCommit == GamepadAction.Complete && Read(0, doneGuide, 47).Action == null,
            "holding A to undo completion commits immediately without emitting FinishCommittedHold on release");

        // 长按 Y 跳过：100% 瞬间提交 SkipGuideStop，若松手前目标已切走（token 变化），不会对新目标误发关窗。
        Read(0, guide, 47);
        GamepadAction? skipCommit = null;
        for (int i = 0; i < 44 && skipCommit is null; i++)
            skipCommit = Read(GamepadButtons.Y, guide, 47).Action;
        check(skipCommit == GamepadAction.SkipGuideStop && pad.HoldAction == GamepadAction.SkipGuideStop && pad.Progress == 1,
            "holding Y commits SkipGuideStop immediately at 100%");
        check(Read(0, Guide(4), 47).Action == null, "token change clears pending hold close without affecting replacement target");

        // 同目标长按 Y 提交后松手正常发出 FinishCommittedHold 关窗。
        var guide4 = Guide(4);
        Read(0, guide4, 47);
        GamepadAction? skipCommit2 = null;
        for (int i = 0; i < 44 && skipCommit2 is null; i++)
            skipCommit2 = Read(GamepadButtons.Y, guide4, 47).Action;
        check(skipCommit2 == GamepadAction.SkipGuideStop &&
            Read(0, guide4, 47).Action == GamepadAction.FinishCommittedHold &&
            Read(0, guide4, 47).Action == null,
            "releasing Y on the same target emits FinishCommittedHold once");

        JsonElement List(int token, bool collect = false) => JsonSerializer.SerializeToElement(new
        {
            available = true, gameHwnd = 42, contextGeneration = 7, profileId = "local",
            nativeGuide = new { hwnd = 48, token, list = true, collect, assistant = !collect }
        });
        var list = List(5);
        Read(0, list, 48);
        Read(GamepadButtons.A, list, 48);
        check(Read(0, list, 48).Action == GamepadAction.Accept, "native map list confirms on release");
        Read(GamepadButtons.B, list, 48);
        check(Read(0, List(6), 48).Action == null, "a new list invalidates the old release");
        Read(0, list, 48);
        check(Read(GamepadButtons.Y, list, 48).Action == null &&
            Read(0, list, 48).Action == null, "native assistant Y stays silent after route menu retirement");
        Read(GamepadButtons.A, list, 48);
        check(Read(0, list).Action == null, "game focus cannot confirm the inactive list");
        var choices = List(7, true);
        Read(0, choices, 48);
        check(Read(GamepadButtons.A, choices, 48).Action == GamepadAction.Accept &&
            Read(0, choices, 48).Action == null, "collect list marks marker immediately on A press");
        int all = 0;
        for (int i = 0; i < 60; i++) if (Read(GamepadButtons.X, choices, 48).Action == GamepadAction.CompleteAll) all++;
        check(all == 1 && Read(0, choices, 48).Action == null, "X only collects the bound list once");
        Read(0, guide);
        Read(GamepadButtons.LB | GamepadButtons.X, guide);
        check(Read(0, guide).Action == GamepadAction.CloseGuide, "close a passive guide without requesting another one");
    }
}
