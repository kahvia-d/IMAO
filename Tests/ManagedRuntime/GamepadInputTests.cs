using IMao_WinUI.Models;
using IMao_WinUI.Services;

internal static class GamepadInputTests
{
    private static readonly GamepadInputContext Map = new(GamepadInputMode.Map, "map:World:1");
    private static readonly GamepadInputContext List = new(GamepadInputMode.List, "list:World:1");
    private static readonly GamepadInputContext Detail = new(GamepadInputMode.Detail, "point:8:1409977912641277952", true);
    private static readonly GamepadInputContext Gameplay = new(GamepadInputMode.Gameplay, "gameplay:World:1", true);

    public static void Run(string root, Action<bool, string> check)
    {
        VerifyEntry(check);
        VerifyGameplay(check);
        VerifyNewReleaseBoundaries(check);
        VerifyCompletion(check);
        VerifyGuideSkip(check);
        VerifyEnemyFilters(check);
        VerifyReleasedActions(check);
        VerifyCancellationBoundaries(check);
        VerifyDirectionalRepeat(check);
        VerifyToolsSubPageTriggers(check);
        VerifyImmediateButtonsAndGraceWindow(check);
        VerifyConfiguration(root, check);
        VerifyToolToggleChord(check);
    }

    private static void VerifyEnemyFilters(Action<bool,string> check)
    {
        var context = new GamepadInputContext(GamepadInputMode.EnemyFilter, "tools:filter:1");
        var run = new InputRun(context);
        var hold = run.Hold(GamepadButtons.X, GamepadInputInterpreter.HoldMilliseconds - 1);
        check(hold.All(u => u.Action == null) && hold.Any(u => u.HoldAction == GamepadAction.ResetEnemyFilters &&
            u.HoldProgress is > 0 and < 1) && run.Step(GamepadButtons.None) == default,
            "enemy reset shows progress and an early X release never resets");
        var full = run.Hold(GamepadButtons.X, GamepadInputInterpreter.HoldMilliseconds);
        check(full[^1].Action == GamepadAction.ResetEnemyFilters && full[^1].HoldProgress == 1 &&
            run.Hold(GamepadButtons.X, 900).All(u => u.Action == null) && run.Step(GamepadButtons.None).Action == null,
            "enemy reset fires at 600 ms, only once until X is released");
        check(run.Step(GamepadButtons.Y).Action == null && run.Step(GamepadButtons.None).Action == GamepadAction.ApplyEnemyFilters &&
            run.Step(GamepadButtons.None).Action == null, "enemy Y applies once on release");
        foreach (var interrupt in new[] { Sample(GamepadButtons.X | GamepadButtons.Y),
            Sample(GamepadButtons.X) with { LeftX = 16000 }, Sample(GamepadButtons.X) with { Connected = false },
            Sample(GamepadButtons.Y), Sample(GamepadButtons.X) with { RightTrigger = 99 } })
        {
            run.Hold(GamepadButtons.X, 400);
            check(run.Step(interrupt).WaitingForRelease && run.Hold(GamepadButtons.X, 700).All(u => u.Action == null) &&
                run.Step(GamepadButtons.None).Action == null, "mixed input or disconnect cancels the enemy hold");
        }
        run.Hold(GamepadButtons.X, 450);
        check(run.Step(GamepadButtons.X, 251).WaitingForRelease && run.Step(GamepadButtons.None).Action == null,
            "a stale sample cannot finish an enemy reset");
        run.Step(GamepadButtons.Y);
        run.Context = context with { Token = "tools:filter:2" };
        check(run.Step(GamepadButtons.None).Action == null, "a pending Y cannot apply a reopened draft");
        run.Context = new(GamepadInputMode.Menu, "tools:filter");
        run.Step(GamepadButtons.None);
        check(run.Hold(GamepadButtons.X, 800).All(u => u.Action == null) && run.Step(GamepadButtons.None).Action == null &&
            run.Step(GamepadButtons.Y).Action == null && run.Step(GamepadButtons.None).Action == null,
            "X and Y outside enemy editing do not trigger filter shortcuts");
    }

    // 攻略内「长按 Y 跳过当前导航目标」：只有 CanSkip（当前导航目标的攻略）才把 Y 变成
    // 纯粹长按语义；未蓄满 600ms 提前松开即静默反悔（不再误弹已退役的「路线操作」菜单）。
    //
    // 采样必须像真实手柄轮询一样连续（间隔远小于 250 毫秒）：解释器把"超过 250 毫秒没采样"
    // 当成输入流中断并要求先松手，用一大步喂进去会绕过真实的按住路径。
    private static void VerifyGuideSkip(Action<bool, string> check)
    {
        var skipContext = Detail with { CanSkip = true };
        var shortHold = new InputRun(skipContext);
        shortHold.Step(GamepadButtons.Y);
        var partial = shortHold.Hold(GamepadButtons.Y, 500);
        check(partial.All(update => update.Action != GamepadAction.SkipGuideStop) &&
            partial.Any(update => update.HoldProgress is > 0 and < 1 && update.HoldAction == GamepadAction.SkipGuideStop),
            "长按 Y 未满 600 毫秒只显示跳过进度、不跳过");
        var earlyRelease = shortHold.Step(GamepadButtons.None);
        check(earlyRelease.Action is null,
            "松开太早时 Y 静默取消，不再弹出已退役的路线操作菜单");

        // 按住总时长由"起始步 + 后续步"共同决定：Hold(500) 一共只累计 550 毫秒，
        // Hold(600) 累计到 650 毫秒，跨过 600 毫秒门槛。
        var justUnder = new InputRun(skipContext);
        justUnder.Step(GamepadButtons.Y);
        check(justUnder.Hold(GamepadButtons.Y, 500).All(update => update.Action != GamepadAction.SkipGuideStop),
            "长按 Y 累计不满 600 毫秒时不提交跳过");

        var justOver = new InputRun(skipContext);
        justOver.Step(GamepadButtons.Y);
        var crossed = justOver.Hold(GamepadButtons.Y, 600);
        check(crossed.Count(update => update.Action == GamepadAction.SkipGuideStop) == 1,
            "长按 Y 跨过 600 毫秒门槛时提交一次跳过");

        var fullHold = new InputRun(skipContext);
        fullHold.Step(GamepadButtons.Y);
        var completed = fullHold.Hold(GamepadButtons.Y, 620);
        var skips = completed.Where(update => update.Action == GamepadAction.SkipGuideStop).ToList();
        check(skips.Count == 1 && skips[0].HoldAction == GamepadAction.SkipGuideStop,
            "继续按住不会重复提交，且带上跳过动作类别");
        check(fullHold.Step(GamepadButtons.None).Action is null,
            "跳过提交后的松开不再产生路线菜单动作");

        var ineligible = new InputRun(Detail);
        check(ineligible.Hold(GamepadButtons.Y, 700).All(update => update.Action != GamepadAction.SkipGuideStop),
            "不是当前导航目标的攻略上，长按 Y 不能跳过");

        // Y 的跳过长按不能影响 A 的完成长按，反之亦然。
        var completion = new InputRun(skipContext);
        var completionUpdates = completion.Hold(GamepadButtons.A, 620);
        check(completionUpdates.Any(update => update.Action == GamepadAction.Complete) &&
            completionUpdates.All(update => update.Action != GamepadAction.SkipGuideStop),
            "可跳过的详情页上 A 仍是完成长按");
    }

    // 「开始探索 / 停止探索」的手柄和弦：**LB + Start**，按下即触发，而且**不走状态机**——
    // 状态机需要核心给出游戏上下文，而工具被停掉之后上下文就没了，那正是"只能停不能开"的原因
    // （2026-09-21 实测）。闩锁只看原始按键样本，所以在没有核心上下文时同样有效。
    private static void VerifyToolToggleChord(Action<bool, string> check)
    {
        var latch = new ExplorationChordLatch();
        check(ExplorationChordLatch.Chord == (GamepadButtons.LB | GamepadButtons.Menu),
            "the exploration chord is LB + Start");
        check(!latch.Observe(GamepadButtons.LB), "LB alone does not fire the chord");
        check(latch.Observe(ExplorationChordLatch.Chord), "completing LB+Start fires immediately, without waiting for release");
        check(!latch.Observe(ExplorationChordLatch.Chord), "holding the chord does not fire it twice");
        check(!latch.Observe(GamepadButtons.LB), "releasing Start while LB stays down does not re-fire");
        check(latch.Observe(ExplorationChordLatch.Chord), "a fresh press after a full release fires again");
        check(!latch.Observe(GamepadButtons.None), "releasing the chord is silent");
        var alone = new ExplorationChordLatch();
        check(!alone.Observe(GamepadButtons.Menu) && !alone.Observe(GamepadButtons.None),
            "Start alone is not the exploration switch");
        var legacy = new ExplorationChordLatch();
        check(!legacy.Observe(GamepadButtons.LB | GamepadButtons.R3),
            "the old LB+R3 chord no longer toggles the tool");
    }
    private static void VerifyEntry(Action<bool, string> check)
    {
        foreach (var savedEntry in new[] { GamepadButtons.LB, GamepadButtons.RB })
        foreach (var (entryButton, expected) in new[]
            { (GamepadButtons.LB, GamepadAction.OpenToolbar), (GamepadButtons.RB, GamepadAction.OpenAssistant) })
        {
            var mapContext = Map with { EntryButton = savedEntry };
            var run = new InputRun(mapContext);
            check(run.Step(entryButton).Action is null && run.Step(GamepadButtons.None).Action == expected &&
                run.Step(GamepadButtons.None).Action is null,
                $"gamepad map {entryButton} emits one {expected} on a short release regardless of saved entry {savedEntry}");
            check(run.Hold(entryButton, 900).All(update => update.Action is null && update.HoldProgress == 0) &&
                run.Step(GamepadButtons.None).Action == expected,
                $"gamepad holding map {entryButton} never triggers early or repeats");

            var arrivingHeld = new InputRun(mapContext, initiallyNeutral: false);
            check(arrivingHeld.Hold(entryButton, 1000).All(update => update.Action is null) &&
                arrivingHeld.Step(GamepadButtons.None).Action is null,
                $"gamepad map {entryButton} already held on entry is discarded through its release");
            check(arrivingHeld.Step(entryButton).Action is null && arrivingHeld.Step(GamepadButtons.None).Action == expected,
                $"gamepad initial held {entryButton} permits only a fresh gesture after neutral release");
            foreach (var interference in new[]
            {
                Sample(entryButton | GamepadButtons.A), Sample(GamepadButtons.LB | GamepadButtons.RB),
                Sample(entryButton | GamepadButtons.L3),
                Sample(entryButton) with { LeftX = 15000 },
                Sample(entryButton) with { RightTrigger = 255 }
            })
            {
                run = new InputRun(mapContext);
                run.Step(entryButton);
                var cancelled = run.Step(interference);
                check(cancelled.Action is null && cancelled.WaitingForRelease &&
                    run.Step(entryButton).Action is null && run.Step(GamepadButtons.None).Action is null,
                    $"gamepad movement or another control cancels {entryButton} until neutral");
            }

            run = new InputRun(mapContext);
            run.Step(entryButton);
            run.Context = mapContext with { EntryButton = savedEntry == GamepadButtons.LB ? GamepadButtons.RB : GamepadButtons.LB };
            check(run.Step(GamepadButtons.None).Action == expected,
                "gamepad legacy entry setting no longer changes fixed map button semantics or gesture identity");

            run = new InputRun(mapContext);
            run.Step(entryButton);
            run.Context = Detail;
            check(run.Hold(entryButton, 700).All(update => update.Action is null) &&
                run.Step(GamepadButtons.None).Action is null,
                $"gamepad carrying held {entryButton} into details and releasing it cannot turn a page");
            var pageAction = entryButton == GamepadButtons.LB ? GamepadAction.PreviousPage : GamepadAction.NextPage;
            check(run.Step(entryButton).Action is null && run.Step(GamepadButtons.None).Action == pageAction &&
                run.Step(GamepadButtons.None).Action is null,
                $"gamepad a fresh detail {entryButton} release still emits exactly one {pageAction}");
        }
        foreach (var wrongButton in new[] { GamepadButtons.L3, GamepadButtons.Y, GamepadButtons.A, GamepadButtons.B })
        {
            var run = new InputRun(Map);
            check(run.Hold(wrongButton, 800).All(update => update.Action is null) && run.Step(GamepadButtons.None).Action is null,
                $"gamepad {wrongButton} has no map entry action");
        }
        foreach (var mode in new[] { GamepadInputMode.Disabled, GamepadInputMode.List, GamepadInputMode.Detail,
            GamepadInputMode.Menu, GamepadInputMode.Image, GamepadInputMode.Gameplay })
        foreach (var shoulder in new[] { GamepadButtons.LB, GamepadButtons.RB })
        {
            var run = new InputRun(new(mode, "other-mode", true));
            var press = run.Step(shoulder); var release = run.Step(GamepadButtons.None);
            check(press.Action is not (GamepadAction.OpenAssistant or GamepadAction.OpenToolbar) &&
                release.Action is not (GamepadAction.OpenAssistant or GamepadAction.OpenToolbar),
                $"gamepad {shoulder} never performs map entry from {mode}");
        }
    }

    private static void VerifyGameplay(Action<bool, string> check)
    {
        foreach (var (endButton, expected) in new[] { (GamepadButtons.B, GamepadAction.CompleteCurrent), (GamepadButtons.X, GamepadAction.ToggleGuide) })
        {
            var chord = GamepadButtons.LB | endButton;
            foreach (bool lbFirst in new[] { true, false })
            foreach (var remaining in new[] { GamepadButtons.None, GamepadButtons.LB, endButton })
            {
                var run = new InputRun(Gameplay);
                bool silent = !lbFirst || run.Step(GamepadButtons.LB).Action is null;
                silent &= run.Hold(chord, 1000).All(update => update.Action is null);
                if (remaining != GamepadButtons.None) silent &= run.Step(remaining).Action is null;
                check(silent && run.Step(GamepadButtons.None).Action == expected && run.Step(GamepadButtons.None).Action is null,
                    $"gameplay LB+{endButton} fires exactly once after all release: LB first={lbFirst}, remaining={remaining}");
            }
            var moving = Sample(GamepadButtons.None) with { LeftX = short.MinValue, LeftY = 22000, RightX = 20000, RightY = -22000 };
            var movingRun = new InputRun(Gameplay, initiallyNeutral: false);
            check(!movingRun.Step(moving).WaitingForRelease && movingRun.Step(moving with { Buttons = chord }).Action is null &&
                movingRun.Step(moving).Action == expected,
                $"gameplay LB+{endButton} allows walking and camera axes without recentering");
            var held = new InputRun(Gameplay, initiallyNeutral: false);
            check(held.Step(chord).WaitingForRelease && held.Step(GamepadButtons.None).Action is null &&
                held.Step(chord).Action is null && held.Step(GamepadButtons.None).Action == expected,
                $"gameplay initially held LB+{endButton} is discarded and needs a new full gesture");
            var wrongOrder = new InputRun(Gameplay);
            check(wrongOrder.Step(endButton).WaitingForRelease && wrongOrder.Step(chord).Action is null &&
                wrongOrder.Step(GamepadButtons.None).Action is null,
                $"gameplay {endButton} before LB cannot become a completion or guide gesture");
            foreach (var other in new[] { GamepadButtons.A, GamepadButtons.Y, GamepadButtons.RB, GamepadButtons.L3,
                GamepadButtons.R3, GamepadButtons.Menu, GamepadButtons.View, GamepadButtons.Up, GamepadButtons.Down,
                GamepadButtons.Left, GamepadButtons.Right, endButton == GamepadButtons.B ? GamepadButtons.X : GamepadButtons.B })
            {
                var mixed = new InputRun(Gameplay);
                mixed.Step(chord);
                check(mixed.Step(chord | other).WaitingForRelease && mixed.Step(chord).Action is null &&
                    mixed.Step(GamepadButtons.None).Action is null,
                    $"gameplay {other} cancels LB+{endButton} through complete release");
            }
            foreach (bool left in new[] { true, false })
            {
                var trigger = new InputRun(Gameplay);
                trigger.Step(chord);
                var interference = Sample(chord) with { LeftTrigger = (byte)(left ? 31 : 0), RightTrigger = (byte)(left ? 0 : 31) };
                check(trigger.Step(interference).WaitingForRelease &&
                    trigger.Step(interference with { Buttons = GamepadButtons.None }).WaitingForRelease &&
                    trigger.Step(chord).Action is null && trigger.Step(GamepadButtons.None).Action is null,
                    $"gameplay trigger cancels LB+{endButton} until both buttons and triggers release");
            }
            foreach (var remaining in new[] { GamepadButtons.LB, endButton })
            {
                var repress = new InputRun(Gameplay);
                repress.Step(chord); repress.Step(remaining);
                check(repress.Step(chord).WaitingForRelease && repress.Step(GamepadButtons.None).Action is null,
                    $"gameplay LB+{endButton} repress during release cannot repeat or change intent");
            }
            foreach (bool rbFirst in new[] { true, false })
            {
                var obsolete = new InputRun(Gameplay);
                bool silent = !rbFirst || obsolete.Step(GamepadButtons.RB).Action is null;
                silent &= obsolete.Hold(GamepadButtons.RB | endButton, 600).All(update => update.Action is null);
                silent &= obsolete.Step(endButton).Action is null;
                check(silent && obsolete.Step(GamepadButtons.None).Action is null,
                    $"gameplay obsolete RB+{endButton} never triggers on press, hold, partial or full release: RB first={rbFirst}");
                check(obsolete.Step(chord).Action is null && obsolete.Step(GamepadButtons.None).Action == expected,
                    $"gameplay LB+{endButton} works again only after obsolete RB chord fully releases");
            }
        }
        foreach (var obsolete in new[] { GamepadButtons.L3, GamepadButtons.L3 | GamepadButtons.LB, GamepadButtons.LB, GamepadButtons.RB })
        {
            var run = new InputRun(Gameplay);
            check(run.Hold(obsolete, 1000).All(update => update.Action is null) && run.Step(GamepadButtons.None).Action is null,
                $"gameplay old or standalone {obsolete} has no nearby action");
        }
        var ineligible = new InputRun(Gameplay with { CanComplete = false });
        check(ineligible.Step(GamepadButtons.LB | GamepadButtons.B).Action is null && ineligible.Step(GamepadButtons.None).Action is null &&
            ineligible.Step(GamepadButtons.LB | GamepadButtons.X).Action is null && ineligible.Step(GamepadButtons.None).Action == GamepadAction.ToggleGuide,
            "gameplay missing completion eligibility blocks LB+B while retaining nearby guide LB+X");
    }
    private static void VerifyNewReleaseBoundaries(Action<bool, string> check)
    {
        foreach (var (context, buttons, expected) in new[]
        {
            (Map, GamepadButtons.LB, GamepadAction.OpenToolbar),
            (Map, GamepadButtons.RB, GamepadAction.OpenAssistant),
            (Gameplay, GamepadButtons.LB | GamepadButtons.B, GamepadAction.CompleteCurrent),
            (Gameplay, GamepadButtons.LB | GamepadButtons.X, GamepadAction.ToggleGuide)
        })
        foreach (string boundary in new[] { "focus loss", "scene change", "eligibility change", "disconnect",
            "controller change", "sampling pause", "clock rollback", "reset" })
        {
            var run = new InputRun(context);
            run.Step(buttons);
            GamepadInputUpdate cancelled;
            switch (boundary)
            {
                case "focus loss":
                    run.Context = new(GamepadInputMode.Disabled, "unfocused");
                    cancelled = run.Step(buttons); run.Context = context; break;
                case "scene change":
                    run.Context = context with { Token = "new-scene-or-point" };
                    cancelled = run.Step(buttons); break;
                case "eligibility change":
                    run.Context = context with { CanComplete = !context.CanComplete };
                    cancelled = run.Step(buttons); run.Context = context; break;
                case "disconnect": cancelled = run.Step(Sample(buttons) with { Connected = false }); break;
                case "controller change": run.DeviceId = 1; cancelled = run.Step(buttons); break;
                case "sampling pause": cancelled = run.Step(buttons, 251); break;
                case "clock rollback": cancelled = run.Step(buttons, -1); break;
                default: run.Interpreter.Reset(); cancelled = run.Step(buttons); break;
            }
            check(cancelled.WaitingForRelease && cancelled.Action is null && run.Step(buttons).Action is null &&
                run.Step(GamepadButtons.None).Action is null,
                $"gamepad {context.Mode} {buttons} is discarded on {boundary} through the release edge");
            check(run.Step(buttons).Action is null && run.Step(GamepadButtons.None).Action == expected,
                $"gamepad {context.Mode} {buttons} allows a fresh release gesture after {boundary}");
        }
    }

    private static void VerifyCompletion(Action<bool, string> check)
    {
        // 攻略详情页上 A 是纯粹的「长按标记完成」手势：未蓄满 600ms 提前松开静默取消，不再发出无效 Accept。
        var run = new InputRun(Detail);
        check(run.Hold(GamepadButtons.A, 550).All(update => update.Action is null) &&
            run.Step(GamepadButtons.None).Action is null,
            "gamepad releasing A before the threshold never completes a point and cancels silently");
        check(run.Hold(GamepadButtons.A, 600).Count(update => update.Action == GamepadAction.Complete) == 1,
            "gamepad A completes exactly one selected eligible point after a full hold");
        check(run.Hold(GamepadButtons.A, 1000).All(update => update.Action is null),
            "gamepad continued A hold cannot repeat completion");
        run.Context = Detail with { Token = "point:8:1409980210964680704" };
        check(run.Hold(GamepadButtons.A, 1000).All(update => update.Action is null),
            "gamepad holding A across a selected point change cannot complete the next point");
        run.Step(GamepadButtons.None);
        check(run.Hold(GamepadButtons.A, 600).Last().Action == GamepadAction.Complete,
            "gamepad a newly selected point requires release and a new full A hold");

        // X is the enlarged picture on a detail page and the collect-all hold over the
        // nearby candidate list; neither completes a point.
        run = new InputRun(Detail);
        check(run.Hold(GamepadButtons.X, 700).All(update => update.Action is null) &&
            run.Step(GamepadButtons.None).Action == GamepadAction.ExpandImage,
            "gamepad X opens the enlarged picture and never completes a point");
        run = new InputRun(List with { CanCollectAll = true });
        check(run.Hold(GamepadButtons.X, 600).Last().Action == GamepadAction.CompleteAll,
            "gamepad holding X over the completion list collects the whole group");
        run = new InputRun(List);
        check(run.Hold(GamepadButtons.X, 800).All(update => update.Action is null) &&
            run.Step(GamepadButtons.None).Action is null,
            "gamepad X without a collectable list stays silent");
        run = new InputRun(List with { CanCollectAll = true });
        check(run.Hold(GamepadButtons.X, 300).All(update => update.Action is null) &&
            run.Step(GamepadButtons.None).Action is null,
            "gamepad releasing X before the threshold collects nothing");

        // The triggers zoom the enlarged picture; every other screen still cancels on them.
        var zoomIn = Sample(GamepadButtons.None) with { RightTrigger = 255 };
        var zoomOut = Sample(GamepadButtons.None) with { LeftTrigger = 255 };
        run = new InputRun(new GamepadInputContext(GamepadInputMode.Image, "image"));
        check(run.Step(zoomOut).Action == GamepadAction.ZoomOut && run.Step(zoomIn, 100).Action == GamepadAction.ZoomIn,
            "gamepad triggers zoom the enlarged picture out and in");
        int zooms = 0;
        for (int elapsed = 0; elapsed < 400; elapsed += 50) if (run.Step(zoomIn, 50).Action == GamepadAction.ZoomIn) ++zooms;
        check(zooms > 0, "a held zoom trigger keeps zooming instead of firing once");
        check(run.Hold(GamepadButtons.A, 700).All(update => update.Action is null),
            "gamepad holding A over the enlarged picture never completes a point");

        foreach (var context in new[]
        {
            Detail with { CanComplete = false }, Map, List,
            new GamepadInputContext(GamepadInputMode.Menu, "menu", true),
            new GamepadInputContext(GamepadInputMode.Image, "image", true)
        })
        {
            run = new InputRun(context);
            check(run.Hold(GamepadButtons.A, 800).All(update => update.Action != GamepadAction.Complete),
                $"gamepad A cannot complete in {context.Mode} with eligibility {context.CanComplete}");
        }
        foreach (var interference in new[]
        {
            Sample(GamepadButtons.A | GamepadButtons.X), Sample(GamepadButtons.A | GamepadButtons.B),
            Sample(GamepadButtons.A | GamepadButtons.Up), Sample(GamepadButtons.A) with { LeftX = 15000 },
            Sample(GamepadButtons.A) with { RightY = -15000 }, Sample(GamepadButtons.A) with { LeftTrigger = 255 }
        })
        {
            run = new InputRun(Detail);
            run.Hold(GamepadButtons.A, 300);
            var cancelled = run.Step(interference);
            check(cancelled.Action is null && cancelled.HoldProgress == 0 && cancelled.WaitingForRelease &&
                run.Hold(GamepadButtons.A, 700).All(update => update.Action != GamepadAction.Complete),
                "gamepad mixed buttons, stick movement or trigger cancel completion until neutral");
        }
        run = new InputRun(Detail);
        run.Hold(GamepadButtons.A, 300);
        run.Context = Detail with { CanComplete = false };
        check(run.Step(GamepadButtons.A).WaitingForRelease,
            "gamepad losing completion eligibility cancels partial hold immediately");
        run.Context = Detail;
        check(run.Hold(GamepadButtons.A, 700).All(update => update.Action != GamepadAction.Complete),
            "gamepad restored completion eligibility cannot reuse the existing A hold");
        run.Step(GamepadButtons.None);
        check(run.Hold(GamepadButtons.A, 600).Last().Action == GamepadAction.Complete,
            "gamepad restored completion eligibility accepts a fresh full gesture");

        run = new InputRun(Detail);
        run.Hold(GamepadButtons.A, 300);
        run.Step(Sample(GamepadButtons.A) with { RightX = 16000, LeftY = -16000 });
        run.Step(Sample(GamepadButtons.None) with { RightX = 16000 });
        check(run.Hold(GamepadButtons.A, 700).All(update => update.Action != GamepadAction.Complete),
            "gamepad releasing A with a stick still displaced does not rearm completion");
        run.Step(GamepadButtons.None);
        check(run.Hold(GamepadButtons.A, 600).Last().Action == GamepadAction.Complete,
            "gamepad completion rearms only after both buttons and axes are neutral");
    }

    private static void VerifyReleasedActions(Action<bool, string> check)
    {
        foreach (var (context, button, expected) in new[]
        {
            (List, GamepadButtons.A, GamepadAction.Accept),
            (Detail, GamepadButtons.B, GamepadAction.Back),
            (Detail, GamepadButtons.X, GamepadAction.ExpandImage),
            (Detail, GamepadButtons.LB, GamepadAction.PreviousPage),
            (Detail, GamepadButtons.RB, GamepadAction.NextPage)
        })
        {
            var run = new InputRun(context);
            check(run.Hold(button, 700).All(update => update.Action is null) &&
                run.Step(GamepadButtons.None).Action == expected && run.Step(GamepadButtons.None).Action is null,
                $"gamepad {button} emits one {expected} on release only");
            run.Step(button);
            run.Step(button | GamepadButtons.Up);
            check(run.Step(GamepadButtons.None).Action is null,
                $"gamepad a mixed {button} gesture cancels its release action");
            run.Step(button);
            run.Step(Sample(button) with { LeftY = short.MinValue });
            check(run.Step(GamepadButtons.None).Action is null,
                $"gamepad stick movement cancels a pending {button} action");
            run.Step(button);
            check(run.Step(Sample(GamepadButtons.None) with { RightX = 15000 }).Action is null &&
                run.Step(GamepadButtons.None).Action is null,
                $"gamepad releasing {button} with a displaced stick cannot emit a delayed action on centering");
        }
        // 已退役的路线菜单入口不再在候选列表或攻略详情页由 Y 短按触发；详情页不可完成时 A 也保持静默。
        foreach (var (silentCtx, silentBtn) in new[]
        {
            (List, GamepadButtons.Y),
            (Detail, GamepadButtons.Y),
            (Detail with { CanComplete = false }, GamepadButtons.A)
        })
        {
            var silentRun = new InputRun(silentCtx);
            check(silentRun.Hold(silentBtn, 700).All(update => update.Action is null) &&
                silentRun.Step(GamepadButtons.None).Action is null,
                $"gamepad {silentBtn} stays silent in {silentCtx.Mode}");
        }
        var changing = new InputRun(Detail);
        changing.Step(GamepadButtons.B);
        changing.Context = List;
        check(changing.Step(GamepadButtons.None).Action is null,
            "gamepad B held across a page transition cannot close the next page");
    }

    private static void VerifyCancellationBoundaries(Action<bool, string> check)
    {
        foreach (string boundary in new[] { "focus loss", "scene change", "disconnect", "controller change", "sampling pause", "clock rollback" })
        {
            // A is the completion hold, so a boundary has to cancel its progress.
            var run = new InputRun(Detail);
            run.Hold(GamepadButtons.A, 300);
            GamepadInputUpdate cancelled;
            switch (boundary)
            {
                case "focus loss":
                    run.Context = new(GamepadInputMode.Disabled, "unfocused");
                    cancelled = run.Step(GamepadButtons.A);
                    run.Context = Detail;
                    break;
                case "scene change":
                    run.Context = Detail with { Token = "scene:new:point:same" };
                    cancelled = run.Step(GamepadButtons.A);
                    break;
                case "disconnect":
                    cancelled = run.Step(Sample(GamepadButtons.A) with { Connected = false });
                    break;
                case "controller change":
                    run.DeviceId = 1;
                    cancelled = run.Step(GamepadButtons.A);
                    break;
                case "sampling pause": cancelled = run.Step(GamepadButtons.A, 251); break;
                default: cancelled = run.Step(GamepadButtons.A, -1); break;
            }
            check(cancelled.Action is null && cancelled.WaitingForRelease && cancelled.HoldProgress == 0 &&
                run.Hold(GamepadButtons.A, 700).All(update => update.Action is null),
                $"gamepad {boundary} cancels a partly completed hold and requires release");
            run.Step(GamepadButtons.None);
            check(run.Hold(GamepadButtons.A, 600).Last().Action == GamepadAction.Complete,
                $"gamepad a fresh full gesture works after {boundary} recovery");
        }
        var reset = new InputRun(List);
        reset.Step(GamepadButtons.A);
        reset.Interpreter.Reset();
        check(reset.Step(GamepadButtons.None).Action is null,
            "gamepad service reset discards a pending accept action");
        check(Sample(GamepadButtons.None) with { LeftX = short.MinValue, RightY = short.MinValue } is { AxesNeutral: false },
            "gamepad minimum signed stick values are safely recognized as non-neutral");
    }

    private static void VerifyDirectionalRepeat(Action<bool, string> check)
    {
        var diagonal = new InputRun(List);
        var right = Sample(GamepadButtons.None) with { LeftX = 26000, LeftY = 11999 };
        check(diagonal.Step(right).Action == GamepadAction.Right &&
            diagonal.Step(right with { LeftY = 12000 }, 20).Action is null &&
            diagonal.Step(right, 20).Action is null,
            "minor-axis drift never emits extra menu directions");
        check(diagonal.Step(right with { LeftX = 10000, LeftY = 0 }, 20).Action is null &&
            diagonal.Step(right, 20).Action is null, "a brief dip below engage does not rearm the axis");
        check(diagonal.Step(right with { LeftX = 12000, LeftY = 25000 }).Action == GamepadAction.Up &&
            diagonal.Step(right with { Buttons = GamepadButtons.Down }).Action == GamepadAction.Down,
            "deliberate vertical turns and explicit d-pad presses override the locked axis");

        var run = new InputRun(List);
        check(run.Step(GamepadButtons.Down).Action == GamepadAction.Down,
            "gamepad directional navigation responds immediately to a fresh press");
        check(run.Step(GamepadButtons.Down, 100).Action is null && run.Step(GamepadButtons.Down, 100).Action is null &&
            run.Step(GamepadButtons.Down, 100).Action is null && run.Step(GamepadButtons.Down, 79).Action is null &&
            run.Step(GamepadButtons.Down, 1).Action == GamepadAction.Down,
            "gamepad first directional repeat waits 380 milliseconds");
        check(run.Step(GamepadButtons.Down, 129).Action is null && run.Step(GamepadButtons.Down, 1).Action == GamepadAction.Down,
            "gamepad subsequent directional repeats wait 130 milliseconds");
        run.Step(GamepadButtons.None);
        check(run.Step(GamepadButtons.Down).Action == GamepadAction.Down,
            "gamepad release restores immediate directional response");

        var scrolling = new InputRun(Detail);
        var rightStick = Sample(GamepadButtons.None) with { RightY = 20000 };
        check(scrolling.Step(rightStick).Action == GamepadAction.ScrollUp &&
            scrolling.Step(rightStick, 69).Action is null && scrolling.Step(rightStick, 1).Action == GamepadAction.ScrollUp,
            "gamepad right stick detail scrolling repeats at 70 milliseconds");
    }

    // 路线列表页 LT/RT（PlayStation L2/R2）模拟扳机过阈值即切 + 滞回解锁状态机回归验证。
    private static void VerifyToolsSubPageTriggers(Action<bool, string> check)
    {
        var routesCtx = new GamepadInputContext(GamepadInputMode.Tools, "tools:routes:c0", CanSwitchSubPage: true);
        var run = new InputRun(routesCtx);

        // 1) 轻搭未达触发阈值（0 → 90 → 0）：绝不误切合集。
        check(run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 90 }).Action is null &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 0 }).Action is null,
            "tools LT light brush below latch threshold never switches collection");

        // 2) 缓慢压入跨过 31..149 过渡带，到达 155 瞬间立即触发一次；长按与松开回正绝不重复触发。
        check(run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 60 }).Action is null &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 120 }).Action is null &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 155 }).Action == GamepadAction.PreviousSubPage &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 255 }).Action is null &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 255 }, 200).Action is null &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 90 }).Action is null &&
            run.Step(Sample(GamepadButtons.None) with { LeftTrigger = 20 }).Action is null &&
            run.Step(Sample(GamepadButtons.None)).Action is null,
            "tools slow LT ramp fires once immediately at threshold, never repeats while held, and unlocks silently on release");

        // 3) RT 对称验证按下过阈值立即触发 NextSubPage，松开不重复。
        check(run.Step(Sample(GamepadButtons.None) with { RightTrigger = 180 }).Action == GamepadAction.NextSubPage &&
            run.Step(Sample(GamepadButtons.None) with { RightTrigger = 0 }).Action is null &&
            run.Step(Sample(GamepadButtons.None)).Action is null,
            "tools RT full pull fires NextSubPage immediately once");

        // 4) 过渡带内混按取消（LT+RT、LT+A、LT+LB、方向+RT、摇杆+LT）直到全回正前绝不触发。
        foreach (var mixed in new[]
        {
            Sample(GamepadButtons.None) with { LeftTrigger = 100, RightTrigger = 180 },
            Sample(GamepadButtons.A) with { LeftTrigger = 100 },
            Sample(GamepadButtons.LB) with { LeftTrigger = 100 },
            Sample(GamepadButtons.Down) with { LeftTrigger = 100 },
            Sample(GamepadButtons.None) with { LeftTrigger = 100, LeftX = 18000 }
        })
        {
            var r = new InputRun(routesCtx);
            r.Step(Sample(GamepadButtons.None) with { LeftTrigger = 100 });
            check(r.Step(mixed).WaitingForRelease &&
                r.Step(Sample(GamepadButtons.None) with { LeftTrigger = 200 }).Action is null &&
                r.Step(Sample(GamepadButtons.None)).Action is null,
                "tools mixed input with LT cancels trigger gesture until full neutral");
        }

        // 5) 先按住 A 再压 LT：取消双方手势。
        var aThenLt = new InputRun(routesCtx);
        aThenLt.Step(GamepadButtons.A);
        check(aThenLt.Step(Sample(GamepadButtons.A) with { LeftTrigger = 180 }).WaitingForRelease &&
            aThenLt.Step(Sample(GamepadButtons.None)).Action is null,
            "tools pressing LT while A is pending cancels both gestures");

        // 6) 带扳机进入 Tools：必须先回正才能接受新手势。
        var heldEntry = new InputRun(routesCtx, initiallyNeutral: false);
        check(heldEntry.Step(Sample(GamepadButtons.None) with { RightTrigger = 220 }).WaitingForRelease &&
            heldEntry.Step(Sample(GamepadButtons.None)).Action is null &&
            heldEntry.Step(Sample(GamepadButtons.None) with { RightTrigger = 220 }).Action == GamepadAction.NextSubPage &&
            heldEntry.Step(Sample(GamepadButtons.None)).Action is null,
            "tools entering with RT held discards until neutral then accepts fresh immediate gesture");

        // 7) CanSwitchSubPage=false（如非路线页或进入管理态）仍维持通用取消行为。
        var disabledSub = new InputRun(routesCtx with { CanSwitchSubPage = false });
        check(disabledSub.Step(Sample(GamepadButtons.None) with { RightTrigger = 220 }).WaitingForRelease &&
            disabledSub.Step(Sample(GamepadButtons.None)).Action is null,
            "tools trigger stays cancelled when CanSwitchSubPage is false");

        // 8) 精确滞回边界校验：30 中立、31 未触发、149 松回 30 不触发、150 立即触发后退到 31 再压 200 不重触发、退回 30 后解锁可再切。
        var boundary = new InputRun(routesCtx);
        check(boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 30 }) == default,
            "trigger 30 remains strictly neutral");
        check(boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 31 }).Action is null &&
            boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 149 }).Action is null &&
            boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 30 }).Action is null,
            "trigger peaking at 149 and returning to 30 never fires sub-page switch");
        check(boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 150 }).Action == GamepadAction.NextSubPage &&
            boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 31 }).Action is null &&
            boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 200 }).Action is null &&
            boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 30 }).Action is null &&
            boundary.Step(Sample(GamepadButtons.None) with { RightTrigger = 160 }).Action == GamepadAction.NextSubPage,
            "trigger fires at 150, stays latched above 30 hysteresis band, and rearms once returning to 30");

        // 9) 同一解释器顺序切换 Map -> Tools(CanSwitchSubPage=true) -> Tools(CanSwitchSubPage=false) -> Image，
        //    确认 LT/RT 各自行为互不串味且大图连续缩放不受影响。
        var chain = new InputRun(Map);
        check(chain.Step(Sample(GamepadButtons.None) with { RightTrigger = 200 }).WaitingForRelease &&
            chain.Step(Sample(GamepadButtons.None)).Action is null,
            "chain: Map cancels RT until neutral");
        chain.Context = routesCtx;
        check(chain.Step(Sample(GamepadButtons.None)).Action is null &&
            chain.Step(Sample(GamepadButtons.None) with { LeftTrigger = 180 }).Action == GamepadAction.PreviousSubPage &&
            chain.Step(Sample(GamepadButtons.None)).Action is null,
            "chain: Tools(CanSwitchSubPage=true) triggers PreviousSubPage immediately on LT pull");
        chain.Context = routesCtx with { CanSwitchSubPage = false, Token = "tools:routes:manage" };
        check(chain.Step(Sample(GamepadButtons.None) with { RightTrigger = 200 }).WaitingForRelease &&
            chain.Step(Sample(GamepadButtons.None)).Action is null,
            "chain: Tools(CanSwitchSubPage=false) cancels RT");
        chain.Context = new GamepadInputContext(GamepadInputMode.Image, "image:1");
        check(chain.Step(Sample(GamepadButtons.None)).Action is null &&
            chain.Step(Sample(GamepadButtons.None) with { RightTrigger = 220 }).Action == GamepadAction.ZoomIn &&
            chain.Step(Sample(GamepadButtons.None) with { LeftTrigger = 220 }, 100).Action == GamepadAction.ZoomOut,
            "chain: Image mode retains continuous LT/RT zoom after Tools sub-page trigger usage");

        // 10) 扳机在过渡带未触发期间若合集 Token 变化，继续压入绝不触发旧手势，需先回正。
        var tokenShift = new InputRun(routesCtx with { Token = "tools:routes:order1:a,b" });
        check(tokenShift.Step(Sample(GamepadButtons.None) with { RightTrigger = 90 }).Action is null,
            "tokenShift: RT enters mid-band before collection order changes");
        tokenShift.Context = routesCtx with { Token = "tools:routes:order2:b,a" };
        check(tokenShift.Step(Sample(GamepadButtons.None) with { RightTrigger = 200 }).WaitingForRelease &&
            tokenShift.Step(Sample(GamepadButtons.None)).Action is null,
            "P2-02: collection token change while trigger is displaced cancels gesture until neutral");
    }

    // 分级按下即触发（ImmediateButtons）、按压态透传（PressedButton）与 110ms 长按起环静默期回归验证。
    private static void VerifyImmediateButtonsAndGraceWindow(Action<bool, string> check)
    {
        var toolsCtx = new GamepadInputContext(GamepadInputMode.Tools, "tools:filter:1",
            ImmediateButtons: GamepadButtons.A | GamepadButtons.LB | GamepadButtons.RB | GamepadButtons.X | GamepadButtons.Y);
        var run = new InputRun(toolsCtx);

        // 1) ImmediateButtons 上升沿即触发、按住不连发、松开即可无缝接方向键。
        var hitA = run.Step(GamepadButtons.A);
        check(hitA.Action == GamepadAction.Accept && hitA.PressedButton == GamepadButtons.A,
            "immediate A fires Accept on press with PressedButton feedback");
        check(run.Hold(GamepadButtons.A, 400).All(u => u.Action is null && u.PressedButton == GamepadButtons.A),
            "holding immediate A never repeats");
        check(run.Step(GamepadButtons.Down).Action == GamepadAction.Down,
            "releasing immediate A directly into Down preserves fluid rollover");
        run.Step(GamepadButtons.None);

        // 2) 非 ImmediateButtons（如顶层返回游戏的 B）保持弹起生效且按下瞬间透传 PressedButton。
        var pressB = run.Step(GamepadButtons.B);
        check(pressB.Action is null && pressB.PressedButton == GamepadButtons.B &&
            run.Step(GamepadButtons.None).Action == GamepadAction.Back,
            "non-immediate B emits PressedButton on press and fires Back on release");

        // 3) 跨上下文（例如按 A 打开模态弹窗）仍强制回正门禁，按住 A 绝不误确认弹窗。
        check(run.Step(GamepadButtons.A).Action == GamepadAction.Accept, "immediate A triggers before modal opens");
        run.Context = new GamepadInputContext(GamepadInputMode.Menu, "tools:modal:delete");
        check(run.Step(GamepadButtons.A).WaitingForRelease && run.Step(GamepadButtons.None).Action is null,
            "holding immediate A across modal open cannot confirm modal");

        // 4) 同页仅 ImmediateButtons 变化（如从 tool:pan 移焦到 tool:point）不打断方向键长按连发。
        var railCtx = new GamepadInputContext(GamepadInputMode.Tools, "tools:route:0", ImmediateButtons: GamepadButtons.LB | GamepadButtons.RB);
        var railRun = new InputRun(railCtx);
        check(railRun.Step(GamepadButtons.Right).Action == GamepadAction.Right, "initial Right moves off tool:pan");
        railRun.Context = railCtx with { ImmediateButtons = GamepadButtons.LB | GamepadButtons.RB | GamepadButtons.A };
        check(railRun.Step(GamepadButtons.Right, 200).Action is null &&
            railRun.Step(GamepadButtons.Right, 180).Action == GamepadAction.Right,
            "updating ImmediateButtons on same page never breaks directional hold repeat");

        // 5) 双功能长按前 110ms 静默期：HoldProgress 保持 0 且透传 PressedButton，跨过 110ms 开始平滑起环，提前松手回落短按。
        var clearCtx = new GamepadInputContext(GamepadInputMode.Tools, "tools:route:selected", CanCollectAll: true,
            ImmediateButtons: GamepadButtons.LB | GamepadButtons.RB | GamepadButtons.A | GamepadButtons.Y);
        var holdRun = new InputRun(clearCtx);
        var t0 = holdRun.Step(GamepadButtons.X, 20);
        var t80 = holdRun.Step(GamepadButtons.X, 80);
        var t140 = holdRun.Step(GamepadButtons.X, 60);
        check(t0.Action is null && t0.HoldProgress == 0 && t0.PressedButton == GamepadButtons.X &&
            t80.HoldProgress == 0 && t140.HoldProgress is > 0 and < 1 && t140.HoldAction == GamepadAction.ToolsSecondaryHold,
            "dual-use X suppresses hold ring during 110ms tap grace window then ramps smoothly");
        check(holdRun.Step(GamepadButtons.None).Action == GamepadAction.ToolsSecondary,
            "early X release falls back to short-press Undo");
    }

    private static void VerifyConfiguration(string root, Action<bool, string> check)
    {
        string path = Path.Combine(root, "gamepad-runtime.json");
        File.WriteAllText(path, "{\"StatusBarEnabled\":false,\"MapUpdateCycle\":95}");
        var store = new RuntimeConfigurationStore(path);
        check(store.Read() is { GamepadEnabled: false, GamepadControllerIndex: -1, GamepadEntryButton: GamepadButtons.LB,
            StatusBarEnabled: false, MapUpdateCycle: 95 },
            "legacy settings default to LB with gamepad disabled and automatic controller choice while preserving preferences");
        string previousGamepadPath = Path.Combine(root, "gamepad-runtime-legacy-enabled.json");
        File.WriteAllText(previousGamepadPath, "{\"GamepadEnabled\":true,\"GamepadControllerIndex\":2,\"StatusBarEnabled\":false,\"MapUpdateCycle\":95}");
        check(new RuntimeConfigurationStore(previousGamepadPath).Read() is
            { GamepadEnabled: true, GamepadControllerIndex: 2, GamepadEntryButton: GamepadButtons.LB, StatusBarEnabled: false, MapUpdateCycle: 95 },
            "existing enabled gamepad settings gain LB entry without resetting controller or other preferences");
        foreach (int controller in new[] { -1, 0, 1, 2, 3 })
        {
            var expected = store.Update(old => old with { GamepadEnabled = true, GamepadControllerIndex = controller });
            check(new RuntimeConfigurationStore(path).Read() == expected,
                $"gamepad enabled setting and controller {controller} persist across reload");
        }
        var saved = store.Read();
        string bytes = File.ReadAllText(path);
        foreach (int controller in new[] { -2, 4, int.MinValue, int.MaxValue })
        {
            bool rejected = false;
            try { store.Update(old => old with { GamepadControllerIndex = controller, GamepadEnabled = false }); }
            catch (ArgumentException) { rejected = true; }
            check(rejected && store.Read() == saved && File.ReadAllText(path) == bytes,
                $"invalid gamepad controller {controller} rejects the entire settings update");
        }
        var disabled = store.Update(old => old with { GamepadEnabled = false });
        check(!new RuntimeConfigurationStore(path).Read().GamepadEnabled && disabled.GamepadControllerIndex == 3,
            "gamepad disable persists without forgetting the selected controller");
        foreach (var entryButton in new[] { GamepadButtons.RB, GamepadButtons.LB })
        {
            var expected = store.Update(old => old with { GamepadEnabled = true, GamepadEntryButton = entryButton });
            check(new RuntimeConfigurationStore(path).Read() == expected && expected.GamepadControllerIndex == 3 &&
                !expected.StatusBarEnabled && expected.MapUpdateCycle == 95,
                $"gamepad {entryButton} entry persists across reload and preserves device and unrelated preferences");
        }
        saved = store.Read(); bytes = File.ReadAllText(path);
        foreach (var invalidEntry in new[] { GamepadButtons.None, GamepadButtons.L3, GamepadButtons.R3, GamepadButtons.A,
            GamepadButtons.LB | GamepadButtons.RB, (GamepadButtons)1024, (GamepadButtons)ushort.MaxValue })
        {
            bool rejected = false;
            try { store.Update(old => old with { GamepadEntryButton = invalidEntry, GamepadEnabled = false, MapEnabled = false }); }
            catch (ArgumentException) { rejected = true; }
            check(rejected && store.Read() == saved && File.ReadAllText(path) == bytes,
                $"invalid gamepad entry {invalidEntry} rejects the entire settings update atomically");
        }
    }

    private static GamepadSample Sample(GamepadButtons buttons) => new(true, 0, buttons);

    private sealed class InputRun
    {
        public GamepadInputInterpreter Interpreter { get; } = new();
        public GamepadInputContext Context { get; set; }
        public int DeviceId { get; set; }
        private long now;

        public InputRun(GamepadInputContext context, bool initiallyNeutral = true)
        {
            Context = context;
            if (initiallyNeutral) Interpreter.Update(Sample(GamepadButtons.None), context, now);
        }

        public GamepadInputUpdate Step(GamepadButtons buttons, int elapsed = 50) =>
            Step(Sample(buttons) with { DeviceId = DeviceId }, elapsed);

        public GamepadInputUpdate Step(GamepadSample sample, int elapsed = 50)
        {
            now += elapsed;
            return Interpreter.Update(sample, Context, now);
        }

        public List<GamepadInputUpdate> Hold(GamepadButtons buttons, int duration)
        {
            var updates = new List<GamepadInputUpdate> { Step(buttons) };
            for (int elapsed = 0; elapsed < duration; elapsed += 50)
                updates.Add(Step(buttons, Math.Min(50, duration - elapsed)));
            return updates;
        }
    }
}
