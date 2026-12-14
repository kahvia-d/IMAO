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
        JsonElement Guide(int id, bool picture = false) => JsonSerializer.SerializeToElement(new
        {
            available = true, gameHwnd = 42, contextGeneration = 7, profileId = "local",
            nativeGuide = new { hwnd = 47, token = id, picture, canSkip = true }
        });
        var guide = Guide(2);
        check(Read(GamepadButtons.L3, guide).Action == null, "opening while holding LS does not steal focus");
        Read(0, guide);
        Read(GamepadButtons.LB, guide);
        check(Read(0, guide).Action == null, "a passive guide leaves shoulder taps to the game");
        check(Read(GamepadButtons.L3, guide).Action == GamepadAction.ToggleGuideFocus, "LS switches to the guide");
        Read(0, guide, 47);
        Read(GamepadButtons.RB, guide, 47);
        check(Read(0, Guide(2), 47).Action == GamepadAction.NextPage, "a refreshed snapshot keeps page ownership");
        Read(GamepadButtons.X, guide, 47);
        check(Read(0, guide, 47).Action == GamepadAction.ExpandImage, "X opens the picture");
        var picture = Guide(3, true);
        Read(0, picture, 47);
        Read(GamepadButtons.B, picture, 47);
        check(Read(0, picture, 47).Action == GamepadAction.Back, "B returns from the picture");
        Read(0, guide, 47);
        for (int i = 0; i < 44; i++)
            check(Read(GamepadButtons.A, guide, 47).Action == null, "held completion waits for release");
        check(Read(0, guide, 47).Action == GamepadAction.Complete, "the same selected guide completes on release");
        Read(0, guide, 47);
        for (int i = 0; i < 44; i++) Read(GamepadButtons.Y, guide, 47);
        check(Read(0, Guide(4), 47).Action == null, "a late release never skips a replacement target");
        Read(0, guide);
        Read(GamepadButtons.LB | GamepadButtons.X, guide);
        check(Read(0, guide).Action == GamepadAction.CloseGuide, "close a passive guide without requesting another one");
    }
}
