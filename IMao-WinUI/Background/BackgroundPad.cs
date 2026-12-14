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
    private GamepadInputContext cached;
    private JsonElement previous;
    private ulong window;

    internal (bool Toggle, GamepadAction? Action) Observe(GamepadSample sample, JsonElement context, ulong foreground, long now)
    {
        bool fired = toggle.Observe(sample.Connected ? sample.Buttons : GamepadButtons.None);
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
