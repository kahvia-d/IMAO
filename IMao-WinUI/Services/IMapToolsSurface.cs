#nullable enable
using IMao_WinUI.Models;

namespace IMao_WinUI.Services;

// Shared by the desktop view and the game-only HWND. All route mutations,
// canvas fencing, controller sampling and loan restoration stay in one controller.
internal interface IMapToolsSurface
{
    string Page { get; }
    string CanvasTool { get; }
    string HandRouteName { get; }
    bool HandFarmDialogOpen { get; }
    bool EditingEnemy { get; }
    void SetEnemyPadFeedback(EnemyPadFeedback feedback);
    long SelectionVersion => 0;
    bool IsAnimating { get; }
    bool IsClosed { get; }
    bool CanInteract { get; }
    nint Handle { get; }
    event Action? GeometryChanged;
    void Prepare(nint gameWindow);
    Task<GamepadWindowActivationResult> ActivateAsync(nint game, CancellationToken token);
    void ShowPage(string page);
    void SetCanvas(string tool);
    void SetBusy(bool value);
    void SetNotice(string message);
    void SetReturnFailed(string message);
    void RenderRoute(RoutePlanningState next);
    void RenderRoutes(RoutePlanningState next, bool active, string name, int count);
    Task<bool?> ChooseFarmAsync();
    Task<bool> ConfirmDailyAsync(AutomaticRoute route);
    void HandleHandFarmGamepad(GamepadAction action);
    Task HandleGamepadAsync(GamepadAction action);
    void FocusCurrent();
    bool LayoutForGame();
    object PhysicalBounds();
    Task AnimateAsync(bool expanding,CancellationToken token);
    void Close();
}
