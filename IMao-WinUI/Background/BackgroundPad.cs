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
    private GamepadAction? held;
    private ulong guideToken, guideForeground;
    private int guideDevice = -1;
    private long lastGuideSample;
    internal double Progress { get; private set; }
    private GamepadInputContext cached;
    private JsonElement previous;
    private ulong window;

    internal (bool Toggle, GamepadAction? Action) Observe(GamepadSample sample, JsonElement context, ulong foreground, long now)
    {
        bool fired = toggle.Observe(sample.Connected ? sample.Buttons : GamepadButtons.None);
        Progress = 0;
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
                held = null;
                input.Reset();
            }
            lastGuideSample = now;
            bool list = guide.TryGetProperty("list", out var listing) && listing.GetBoolean();
            bool assistant = guide.TryGetProperty("assistant", out var fromMap) && fromMap.GetBoolean();
            if (list || assistant)
            {
                if (!own) { held = null; guideToken = 0; input.Reset(); return (fired, null); }
                if (list)
                {
                    var page = guide.GetProperty("menu").GetBoolean() ? GamepadInputMode.Menu : GamepadInputMode.List;
                    var request = input.Update(sample, new(page, $"list:{id}",
                        CanCollectAll: guide.GetProperty("collect").GetBoolean()), now);
                    Progress = request.HoldProgress;
                    return (fired, request.Action);
                }
            }
            if (!assistant && focus.Observe(sample.Buttons))
            {
                chord.Reset();
                input.Reset();
                held = null;
                return (fired, GamepadAction.ToggleGuideFocus);
            }
            if (!assistant && chord.Observe(sample) is { } world)
            {
                input.Reset();
                held = null;
                return (fired, world == GamepadAction.ToggleGuide ? GamepadAction.CloseGuide : world);
            }
            if (!own) return (fired, null);
            if (held is { } pending)
            {
                if (sample.Neutral)
                {
                    held = null;
                    return (fired, pending);
                }
                if (sample.Buttons != (pending == GamepadAction.Complete ? GamepadButtons.A : GamepadButtons.Y) ||
                    !sample.AxesNeutral) held = null;
                Progress = held == null ? 0 : 1;
                return (fired, null);
            }
            var mode = guide.GetProperty("picture").GetBoolean() ? GamepadInputMode.Image : GamepadInputMode.Detail;
            var result = input.Update(sample, new(mode, id.ToString(), CanComplete: true,
                CanSkip: guide.GetProperty("canSkip").GetBoolean()), now);
            Progress = result.HoldProgress;
            // Do not return focus to the game with A or Y still pressed.
            if (result.Action is GamepadAction.Complete or GamepadAction.SkipGuideStop)
            {
                held = result.Action;
                input.Reset();
                return (fired, null);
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
