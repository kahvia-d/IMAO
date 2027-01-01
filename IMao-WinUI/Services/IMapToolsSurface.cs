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
    /// <summary>当前页面是否允许长按 X 触发清空（例如选点规划且已选至少 1 个点）。</summary>
    bool CanHoldClear => false;
    /// <summary>当前是否处于可由 LT/RT（L2/R2）切换合集的路线列表主状态。</summary>
    bool CanSwitchSubPage => false;
    /// <summary>当前界面允许按下上升沿（On-Press）直接触发的手柄离散按键掩码。</summary>
    GamepadButtons ImmediatePadButtons => GamepadButtons.None;
    /// <summary>当前工具台最后一次交互是否来自手柄，用于决定打开原生攻略时的输入模式。</summary>
    bool UsingGamepadInput => false;
    void SetEnemyPadFeedback(EnemyPadFeedback feedback);
    /// <summary>更新底栏「长按 X 清空」的香槟金外环充能进度（0~1）。</summary>
    void SetClearHoldProgress(double progress) { }
    /// <summary>同步手柄当前按住的离散键，供工具台立刻渲染按键/按钮压沉微反馈。</summary>
    void SetPadPressedButton(GamepadButtons button) { }
    long SelectionVersion => 0;
    bool IsAnimating { get; }
    bool IsClosed { get; }
    bool CanInteract { get; }
    nint Handle { get; }
    event Action? GeometryChanged;
    void Prepare(nint gameWindow, bool viaPointer = false);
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
    Task<bool> ConfirmDeleteAsync(AutomaticRoute route);
    /// <summary>删除已保存路线确认弹窗（附带地图、点数、类型与短 ID，避免同名路线混淆）。</summary>
    Task<bool> ConfirmDeleteSavedAsync(SavedAutomaticRoute route) =>
        ConfirmDeleteAsync(new AutomaticRoute
        {
            Id = route.Id,
            Name = route.Name,
            SceneId = route.SceneId,
            SceneName = route.SceneName,
            HandDrawn = route.HandDrawn,
            RouteCategory = route.RouteCategory
        });
    /// <summary>手绘路线放弃未保存修改的安全默认确认弹窗（默认实现 fail-safe 拒绝放弃）。</summary>
    Task<bool> ConfirmHandDiscardAsync(bool editingExisting, int pointCount) => Task.FromResult(false);
    void HandleHandFarmGamepad(GamepadAction action);
    Task HandleGamepadAsync(GamepadAction action);
    void FocusCurrent();
    bool LayoutForGame();
    object PhysicalBounds();
    Task AnimateAsync(bool expanding,CancellationToken token);
    void Close();
}
