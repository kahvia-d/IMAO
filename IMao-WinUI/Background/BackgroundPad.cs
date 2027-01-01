#nullable enable
using IMao_WinUI.Models;
using System.Text.Json;

namespace IMao_WinUI.Services;

// Same device, neutral barrier, release gestures and toggle latch as the
// foreground. The toggle stays live even when there is no game context.
internal sealed class BackgroundPad
{
    private readonly GamepadInputInterpreter input = new();
    private readonly ExplorationChordLatch toggle = new();
    private readonly GuideFocusToggleLatch focus = new();
    private readonly GuideWorldChordLatch chord = new();
    // 长按完成/跳过已在 600ms 瞬间提交落盘；此处仅追踪仍被按住的 A/Y 键位，
    // 一旦该键松开（不要求摇杆静止，允许边推摇杆跑路）立刻发送 FinishCommittedHold 关闭窗口并干净归还游戏焦点。
    private GamepadButtons pendingHoldCloseButton;
    private GamepadAction? pendingHoldCloseAction;
    private long pendingHoldCloseAt;
    private ulong guideToken, guideForeground;
    private int guideDevice = -1;
    private long lastGuideSample;
    internal double Progress { get; private set; }
    // 透传当前正在充能的具体动作（Complete / SkipGuideStop / CompleteAll），避免攻略窗把长按 A 错画到跳过条上。
    internal GamepadAction? HoldAction { get; private set; }
    private GamepadInputContext cached;
    private JsonElement previous;
    private ulong window;

    internal (bool Toggle, GamepadAction? Action) Observe(GamepadSample sample, JsonElement context, ulong foreground, long now)
    {
        bool fired = toggle.Observe(sample.Connected ? sample.Buttons : GamepadButtons.None);
        Progress = 0;
        HoldAction = null;
        if (sample.Connected && context.ValueKind == JsonValueKind.Object &&
            context.TryGetProperty("nativeGuide", out var guide))
        {
            var hwnd = guide.GetProperty("hwnd").GetUInt64();
            var id = guide.GetProperty("token").GetUInt64();
            bool own = foreground == hwnd;
            if (!own && foreground != context.GetProperty("gameHwnd").GetUInt64())
            {
                guideToken = 0;
                input.Reset();
                return (fired, null);
            }
            if (guideToken != id || guideForeground != foreground || guideDevice != sample.DeviceId ||
                now - lastGuideSample > 250 || fired)
            {
                guideToken = id;
                guideDevice = sample.DeviceId;
                guideForeground = foreground;
                focus.Prime(sample.Buttons);
                chord.Reset();
                pendingHoldCloseButton = GamepadButtons.None;
                pendingHoldCloseAction = null;
                input.Reset();
            }
            lastGuideSample = now;
            bool list = guide.TryGetProperty("list", out var listing) && listing.GetBoolean();
            bool assistant = guide.TryGetProperty("assistant", out var fromMap) && fromMap.GetBoolean();
            if (list || assistant)
            {
                if (!own)
                {
                    pendingHoldCloseButton = GamepadButtons.None;
                    pendingHoldCloseAction = null;
                    guideToken = 0;
                    input.Reset();
                    return (fired, null);
                }
                if (list)
                {
                    bool collect = guide.GetProperty("collect").GetBoolean();
                    // 收集候选窗 A 连续完成不关窗允许按下即生效；顶层 B 退回游戏与打开攻略切窗 A 保持弹起防穿透。
                    GamepadButtons immediate = collect ? GamepadButtons.A : GamepadButtons.None;
                    var request = input.Update(sample, new(GamepadInputMode.List, $"list:{id}",
                        CanCollectAll: collect,
                        ImmediateButtons: immediate), now);
                    Progress = request.HoldProgress;
                    HoldAction = request.HoldAction;
                    return (fired, request.Action);
                }
            }
            if (!assistant && focus.Observe(sample.Buttons))
            {
                chord.Reset();
                input.Reset();
                pendingHoldCloseButton = GamepadButtons.None;
                pendingHoldCloseAction = null;
                return (fired, GamepadAction.ToggleGuideFocus);
            }
            if (!assistant && chord.Observe(sample) is { } world)
            {
                input.Reset();
                pendingHoldCloseButton = GamepadButtons.None;
                pendingHoldCloseAction = null;
                return (fired, world == GamepadAction.ToggleGuide ? GamepadAction.CloseGuide : world);
            }
            if (!own) return (fired, null);
            if (pendingHoldCloseButton != GamepadButtons.None)
            {
                // 已完成提交的长按操作不再因推摇杆或晃动而作废：仅等对应 A/Y 键松开（或 2 秒兜底）即触发干净关窗还焦点。
                if ((sample.Buttons & pendingHoldCloseButton) == 0 || now - pendingHoldCloseAt >= 2000)
                {
                    pendingHoldCloseButton = GamepadButtons.None;
                    pendingHoldCloseAction = null;
                    Progress = 0;
                    HoldAction = null;
                    return (fired, GamepadAction.FinishCommittedHold);
                }
                Progress = 1;
                HoldAction = pendingHoldCloseAction;
                return (fired, null);
            }
            bool isPicture = guide.GetProperty("picture").GetBoolean();
            bool canSkip = guide.GetProperty("canSkip").GetBoolean();
            bool isCompleted = guide.TryGetProperty("completed", out var comp) && comp.GetBoolean();
            var mode = isPicture ? GamepadInputMode.Image : GamepadInputMode.Detail;
            // 独立攻略窗（非助手）需保留 LB 弹起触发，以与 LB+B / LB+X 世界和弦消歧；
            // RB 下一张、X 放大图、大图内 B 退回详情、以及助手攻略内 LB/B 均可按下即生效。
            GamepadButtons guideImmediate = GamepadButtons.RB;
            if (isPicture)
            {
                guideImmediate |= GamepadButtons.B;
                if (assistant) guideImmediate |= GamepadButtons.LB;
            }
            else
            {
                guideImmediate |= GamepadButtons.X;
                if (assistant) guideImmediate |= GamepadButtons.LB | GamepadButtons.B;
            }
            var result = input.Update(sample, new(mode, id.ToString(), CanComplete: true,
                CanSkip: canSkip, ImmediateButtons: guideImmediate), now);
            Progress = result.HoldProgress;
            HoldAction = result.HoldAction;
            // 600ms 蓄满瞬间立即发射业务提交动作：
            // - 撤销完成（isCompleted == true）本身不关窗不还焦点，直接生效无需等松键；
            // - 标记完成（!isCompleted）与跳过目标立即提交落盘并显示绿色已完成态，同时锁存待松键位防残余 A/Y 漏进游戏。
            if (result.Action == GamepadAction.SkipGuideStop ||
                (result.Action == GamepadAction.Complete && !isCompleted))
            {
                pendingHoldCloseButton = result.Action == GamepadAction.Complete ? GamepadButtons.A : GamepadButtons.Y;
                pendingHoldCloseAction = result.Action;
                pendingHoldCloseAt = now;
                Progress = 1;
                HoldAction = result.Action;
                input.Reset();
                return (fired, result.Action);
            }
            return (fired, result.Action);
        }
        guideToken = 0;
        if (!context.Equals(previous))
        {
            previous = context;
            cached = default;
            if (context.ValueKind == JsonValueKind.Object && context.GetProperty("available").GetBoolean())
            {
                window = context.GetProperty("gameHwnd").GetUInt64();
                var token = $"{context.GetProperty("contextGeneration")}:{context.GetProperty("profileId")}:{window}";
                if (context.GetProperty("bigMap").GetBoolean()) cached = new(GamepadInputMode.Map, token);
                else if (context.GetProperty("gameplay").GetBoolean()) cached = new(GamepadInputMode.Gameplay, token, CanComplete: true);
            }
        }
        var update = input.Update(sample, window != 0 && window == foreground ? cached : default, now);
        return (fired, update.Action);
    }
}
