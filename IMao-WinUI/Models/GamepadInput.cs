namespace IMao_WinUI.Models;

public enum GamepadInputMode { Disabled, Map, List, Detail, Menu, Image, Gameplay,
    EnemyFilter,
    /// <summary>大地图黑曜石测绘工作台模式：支持 LB/RB 顶栏切签、Y 主动作、X 短按次动作与长按清空。</summary>
    Tools }
public readonly record struct GamepadInputContext(GamepadInputMode Mode, string Token, bool CanComplete = false,
    GamepadButtons EntryButton = GamepadButtons.LB, bool CanCollectAll = false, bool CanSkip = false,
    bool CanSwitchSubPage = false, GamepadButtons ImmediateButtons = GamepadButtons.None);
public enum GamepadAction
{
    OpenAssistant, Up, Down, Left, Right, Accept, Back, PreviousPage, NextPage,
    Complete, ScrollUp, ScrollDown, ScrollLeft, ScrollRight,
    OpenToolbar, CompleteCurrent, ToggleGuide, SkipGuideStop,
    // 攻略页长按完成/跳过已在 600ms 瞬间落盘生效，检测到该键松开后立即发送本指令关闭浮窗并干净归还游戏焦点。
    FinishCommittedHold,
    // 手柄开出的攻略窗口与游戏之间切换聚焦（LS 单击）。
    ToggleGuideFocus,
    // 攻略开着时单击 LB+X：收起这份攻略（大地图上的 LB 工具台入口只在大地图生效）。
    CloseGuide,
    // The nearby completion list: hold to collect every listed point; the guide detail
    // page: one press enlarges the picture; the enlarged picture: trigger zoom.
    CompleteAll, ExpandImage, ZoomIn, ZoomOut, ResetEnemyFilters, ApplyEnemyFilters,
    // 黑曜石测绘工作台直达动作：Y 触发主推进，X 短按触发次操作，X 长按触发防误触清空
    ToolsPrimary, ToolsSecondary, ToolsSecondaryHold,
    // 路线列表页 LT/RT（PlayStation L2/R2）单次轻扣切换合集
    PreviousSubPage, NextSubPage
}

[Flags]
public enum GamepadButtons : ushort
{
    None = 0, Up = 1, Down = 2, Left = 4, Right = 8, Menu = 16, View = 32,
    L3 = 64, R3 = 128, LB = 256, RB = 512, A = 4096, B = 8192, X = 16384, Y = 32768
}

/// <summary>
/// 「开始探索 / 停止探索」的手柄和弦：**LB + Start（Windows.Gaming.Input 里叫 Menu）**。
///
/// 它刻意**不走状态机**：状态机只有在核心给出游戏上下文时才工作，而工具被停掉之后上下文就不存在了——
/// 于是"手柄只能停、不能开"（2026-09-21 实测）。这个闩锁只看原始按键样本，因此在没有核心上下文时
/// 依然有效；上升沿触发一次，按住不放不会反复开关。
/// </summary>
public sealed class ExplorationChordLatch
{
    public const GamepadButtons Chord = GamepadButtons.LB | GamepadButtons.Menu;

    private bool latched;

    /// <summary>返回 true 表示"这一帧刚凑齐和弦"，调用方应当在此时执行一次切换。</summary>
    public bool Observe(GamepadButtons buttons)
    {
        var complete = (buttons & Chord) == Chord;
        var fired = complete && !latched;
        latched = complete;
        return fired;
    }
}

/// <summary>
/// LS（左摇杆按下）在手柄开出的攻略窗口与游戏之间切换聚焦：单击一次切换一次，按住不放只算一次。
///
/// 攻略打开时先用 <see cref="Prime"/> 记下"这一刻 LS 是不是已经按着"：玩家要是握着摇杆按出攻略，
/// 开窗瞬间不该白送一次切换。<see cref="Observe"/> 只看上升沿，与探索和弦同样的边沿语义。
/// </summary>
public sealed class GuideFocusToggleLatch
{
    public const GamepadButtons Button = GamepadButtons.L3;

    private bool latched;

    /// <summary>把当前按键状态当作基线：按着 LS 也不会触发一次切换，必须先松开再按。</summary>
    public void Prime(GamepadButtons buttons) => latched = (buttons & Button) != 0;

    /// <summary>返回 true 表示"这一刻刚按下 LS"，调用方应当切换一次聚焦。</summary>
    public bool Observe(GamepadButtons buttons)
    {
        var down = (buttons & Button) != 0;
        var fired = down && !latched;
        latched = down;
        return fired;
    }
}

/// <summary>
/// 攻略开着时的两条世界手柄和弦：**LB+B 完成附近点位**、**LB+X 开关这份攻略**。
///
/// 为什么必须在这里认：攻略窗口自己在前台时游戏不在前台，原生那条世界快捷键收不到；而游戏在前台
/// （被动）时攻略又不解释手柄。两条路都指望不上，只能在原始样本上认。
///
/// 规则与世界里的和弦一致：LB 先按（或同一帧齐按），补上 B/X 后松开生效；反向按、补别的键、
/// 中途换键、松开时还按着扳机都作废。**单独按一下 LB 什么都不做**（攻略详情页的"上一张"仍由
/// 解释器负责，它遇到这种混合按键会自行取消，两者不冲突）。
/// </summary>
public sealed class GuideWorldChordLatch
{
    private enum Stage { Idle, Pending, Armed, Barrier }

    private Stage stage = Stage.Idle;
    private GamepadAction? armed;

    /// <summary>攻略一打开就取一次基线：此刻按着的键不算一次和弦。</summary>
    public void Reset() { stage = Stage.Idle; armed = null; }

    /// <summary>返回本刻要执行的动作；一次和弦只返回一次，其余时候为 null。</summary>
    public GamepadAction? Observe(GamepadSample sample)
    {
        var buttons = sample.Buttons;
        switch (stage)
        {
            case Stage.Armed:
                if (buttons == GamepadButtons.None)
                {
                    // 松开时扳机也要回正：混合输入一律作废（与世界里的和弦同一条规则）。
                    var action = sample.LeftTrigger <= 30 && sample.RightTrigger <= 30 ? armed : null;
                    Reset();
                    return action;
                }
                // 允许先松 LB 或先松 B/X，只要还按着的是这个和弦里的键。
                if (buttons != GamepadButtons.None &&
                    (buttons & (GamepadButtons.LB | GamepadButtons.B | GamepadButtons.X)) == buttons) return null;
                stage = Stage.Barrier;
                return null;
            case Stage.Pending:
                if (buttons == GamepadButtons.LB) return null;
                if (Arm(buttons)) return null;
                stage = buttons == GamepadButtons.None ? Stage.Idle : Stage.Barrier;
                return null;
            case Stage.Barrier:
                if (buttons == GamepadButtons.None) stage = Stage.Idle;
                return null;
            default:
                if (buttons == GamepadButtons.LB) { stage = Stage.Pending; return null; }
                if (Arm(buttons)) return null;
                if (buttons != GamepadButtons.None) stage = Stage.Barrier;
                return null;
        }
    }

    private bool Arm(GamepadButtons buttons)
    {
        if (buttons == (GamepadButtons.LB | GamepadButtons.B))
        { stage = Stage.Armed; armed = GamepadAction.CompleteCurrent; return true; }
        if (buttons == (GamepadButtons.LB | GamepadButtons.X))
        { stage = Stage.Armed; armed = GamepadAction.ToggleGuide; return true; }
        return false;
    }
}

public readonly record struct GamepadSample(bool Connected, int DeviceId, GamepadButtons Buttons,
    byte LeftTrigger = 0, byte RightTrigger = 0, short LeftX = 0, short LeftY = 0,
    short RightX = 0, short RightY = 0)
{
    public const int DeadZone = 12000;
    public bool AxesNeutral => LeftTrigger <= 30 && RightTrigger <= 30 &&
        Math.Abs((int)LeftX) < DeadZone && Math.Abs((int)LeftY) < DeadZone &&
        Math.Abs((int)RightX) < DeadZone && Math.Abs((int)RightY) < DeadZone;
    public bool Neutral => Buttons == GamepadButtons.None && AxesNeutral;
}

public readonly record struct GamepadInputUpdate(GamepadAction? Action = null, double HoldProgress = 0,
    bool WaitingForRelease = false, GamepadAction? HoldAction = null,
    GamepadButtons PressedButton = GamepadButtons.None);

// Pure state machine: an input belongs to one device and one UI/point context.
// It never emits keyboard events, changes completion records, or claims to block the game.
public sealed class GamepadInputInterpreter
{
    public const int HoldMilliseconds = 600;
    // 同键复用短按/长按的视觉起环静默期：前 110ms 仅显示按键压沉态不画进度环，杜绝短按闪弧噪音。
    public const int HoldGraceMilliseconds = 110;
    // 路线合集切换模拟扳机滞回阈值：压过 150 立即切合集一次，回落至 30 以下解锁下次触发，31..149 过渡带不连发不误取消。
    public const byte TriggerReleaseThreshold = 30;
    public const byte TriggerLatchThreshold = 150;
    private GamepadInputContext previousContext;
    private int previousDevice = -1;
    private long lastSample = -1;
    private bool waiting = true;
    private GamepadButtons pendingRelease;
    private GamepadButtons latchedImmediate;
    private GamepadButtons gameplayChord;
    private GamepadAction? holdAction;
    private long holdStarted;
    private GamepadAction? repeating;
    private long repeatAt;
    // LT/RT 单次扳机手势状态：0=空闲，1=左扳机，2=右扳机；triggerFired 表示本次已触发，回正 <=30 后解锁。
    private byte triggerSide;
    private bool triggerFired;

    public void Reset()
    {
        waiting = true; pendingRelease = GamepadButtons.None; latchedImmediate = GamepadButtons.None;
        gameplayChord = GamepadButtons.None; holdAction = null;
        repeating = null; triggerSide = 0; triggerFired = false;
        lastSample = -1; previousDevice = -1; previousContext = default;
    }

    public GamepadInputUpdate Update(GamepadSample sample, GamepadInputContext context, long now)
    {
        // Retained in saved settings for compatibility; map entry now has fixed LB/RB roles.
        context = context with { EntryButton = GamepadButtons.LB };
        // 同页移动焦点仅改变当前项的 ImmediateButtons 掩码时，不视作上下文切换，避免打断方向键长按连发。
        bool contextChanged = (context with { ImmediateButtons = GamepadButtons.None }) !=
            (previousContext with { ImmediateButtons = GamepadButtons.None });
        bool changed = sample.DeviceId != previousDevice || contextChanged ||
            (lastSample >= 0 && (now < lastSample || now - lastSample > 250));
        previousDevice = sample.DeviceId; previousContext = context; lastSample = now;
        if (!sample.Connected || context.Mode == GamepadInputMode.Disabled || changed)
        {
            waiting = true; pendingRelease = GamepadButtons.None; latchedImmediate = GamepadButtons.None;
            gameplayChord = GamepadButtons.None;
            holdAction = null; repeating = null; triggerSide = 0; triggerFired = false;
        }
        if (!sample.Connected || context.Mode == GamepadInputMode.Disabled)
            return new(WaitingForRelease: true);
        if (waiting)
        {
            if (context.Mode == GamepadInputMode.Gameplay ? GameplayReleased(sample) : sample.Neutral) waiting = false;
            return new(WaitingForRelease: waiting);
        }

        if (context.Mode == GamepadInputMode.Map)
            return MapEntry(sample);
        if (context.Mode == GamepadInputMode.Gameplay)
            return Gameplay(sample, context.CanComplete);

        // The enlarged guide picture zooms with the triggers, which repeat while held.
        // Every other screen keeps treating a trigger press as "cancel the gesture".
        if (context.Mode == GamepadInputMode.Image)
        {
            if (sample.LeftTrigger > 30) return Repeat(GamepadAction.ZoomOut, now);
            if (sample.RightTrigger > 30) return Repeat(GamepadAction.ZoomIn, now);
        }

        // 工具台路线列表页专属 LT/RT（PS 为 L2/R2）滞回触发状态机：
        // 压入跨过 150 阈值瞬间立即切换一次合集，随后锁存直到回落至 <= 30 解锁，杜绝慢松延迟与长按连发；
        // 中途混按按键/摇杆/双扳机立即取消至全回正。
        if (context.Mode == GamepadInputMode.Tools && context.CanSwitchSubPage)
        {
            bool ltDown = sample.LeftTrigger > TriggerReleaseThreshold;
            bool rtDown = sample.RightTrigger > TriggerReleaseThreshold;
            if (triggerSide != 0 || ltDown || rtDown)
            {
                bool hasOtherInput = sample.Buttons != GamepadButtons.None || !SticksNeutral(sample) ||
                    pendingRelease != GamepadButtons.None || latchedImmediate != GamepadButtons.None ||
                    holdAction != null || repeating != null;
                if (hasOtherInput || (ltDown && rtDown))
                    return CancelGesture();

                if (triggerSide == 0)
                {
                    triggerSide = ltDown ? (byte)1 : (byte)2;
                    byte initialValue = ltDown ? sample.LeftTrigger : sample.RightTrigger;
                    if (initialValue >= TriggerLatchThreshold)
                    {
                        triggerFired = true;
                        return new(triggerSide == 1 ? GamepadAction.PreviousSubPage : GamepadAction.NextSubPage);
                    }
                    triggerFired = false;
                    return default;
                }

                byte activeValue = triggerSide == 1 ? sample.LeftTrigger : sample.RightTrigger;
                bool oppositeDown = triggerSide == 1 ? rtDown : ltDown;
                if (oppositeDown) return CancelGesture();

                if (activeValue <= TriggerReleaseThreshold)
                {
                    triggerSide = 0;
                    triggerFired = false;
                    return default;
                }
                if (!triggerFired && activeValue >= TriggerLatchThreshold)
                {
                    triggerFired = true;
                    return new(triggerSide == 1 ? GamepadAction.PreviousSubPage : GamepadAction.NextSubPage);
                }
                return default;
            }
        }

        if (sample.LeftTrigger > 30 || sample.RightTrigger > 30 ||
            (sample.Buttons & (GamepadButtons.Menu | GamepadButtons.View | GamepadButtons.L3 | GamepadButtons.R3)) != 0)
        {
            return CancelGesture();
        }

        if (latchedImmediate != GamepadButtons.None)
        {
            if ((sample.Buttons & latchedImmediate) != 0)
            {
                // 已在上升沿立即触发过的按键按住期间绝不重复触发；若同时混按其它键则取消至全回正。
                if (sample.Buttons != latchedImmediate) return CancelGesture();
                return new(PressedButton: latchedImmediate);
            }
            latchedImmediate = GamepadButtons.None;
        }

        // 攻略详情页的「长按 A 完成」与「长按 Y 跳过」均为纯粹长按动作：未蓄满 600ms 提前松手即静默反悔
        // （ReleaseAction 返回 null），同时借用 pendingRelease 守卫确保中途混按或误推摇杆必须全回正才重装，
        // 绝不再发出空 Accept 或误弹已退役的「路线操作」菜单。
        if (sample.AxesNeutral && sample.Buttons == GamepadButtons.A &&
            context.Mode == GamepadInputMode.Detail && context.CanComplete &&
            pendingRelease is GamepadButtons.None or GamepadButtons.A)
        { pendingRelease = GamepadButtons.A; repeating = null; return Hold(GamepadAction.Complete, GamepadButtons.A, now); }
        if (sample.AxesNeutral && sample.Buttons == GamepadButtons.Y &&
            context.Mode == GamepadInputMode.Detail && context.CanSkip &&
            pendingRelease is GamepadButtons.None or GamepadButtons.Y)
        { pendingRelease = GamepadButtons.Y; repeating = null; return Hold(GamepadAction.SkipGuideStop, GamepadButtons.Y, now); }
        if (sample.AxesNeutral && sample.Buttons == GamepadButtons.X &&
            context.Mode == GamepadInputMode.List && context.CanCollectAll)
        { pendingRelease = GamepadButtons.X; repeating = null; return Hold(GamepadAction.CompleteAll, GamepadButtons.X, now); }
        // Unlike a guide action, an early release of X in the filter has no tap fallback.
        if (context.Mode == GamepadInputMode.EnemyFilter && sample.AxesNeutral &&
            sample.Buttons == GamepadButtons.X && pendingRelease is GamepadButtons.None or GamepadButtons.X)
        { pendingRelease = GamepadButtons.X; repeating = null; return Hold(GamepadAction.ResetEnemyFilters, GamepadButtons.X, now); }
        // 测绘工作台允许长按 X 清空（600ms 充能），提前松手仍回落为短按 X（撤销）
        if (context.Mode == GamepadInputMode.Tools && context.CanCollectAll && sample.AxesNeutral &&
            sample.Buttons == GamepadButtons.X && pendingRelease is GamepadButtons.None or GamepadButtons.X)
        { pendingRelease = GamepadButtons.X; repeating = null; return Hold(GamepadAction.ToolsSecondaryHold, GamepadButtons.X, now); }
        holdAction = null;

        // 离散按键按上下文能力分层：
        // - 在 ImmediateButtons 掩码内（纯窗内无冲突/不还焦点的操作）：按下上升沿即触发，锁存至该键松开；
        // - 其余按键（跨窗还焦点、高危确认、和弦消歧）：保持弹起触发，并透传 PressedButton 供 UI 即刻渲染按压态。
        // X joins them on a detail page, where one press enlarges the guide picture.
        GamepadButtons discrete = GamepadButtons.B | GamepadButtons.LB | GamepadButtons.RB;
        if (context.Mode != GamepadInputMode.Detail) discrete |= GamepadButtons.A;
        if (context.Mode is GamepadInputMode.EnemyFilter or GamepadInputMode.Tools) discrete |= GamepadButtons.Y;
        if (context.Mode is GamepadInputMode.Detail or GamepadInputMode.EnemyFilter or GamepadInputMode.Tools) discrete |= GamepadButtons.X;
        if (pendingRelease != GamepadButtons.None)
        {
            if (sample.Neutral)
            {
                var action = ReleaseAction(pendingRelease, context.Mode);
                pendingRelease = GamepadButtons.None;
                return new(action);
            }
            if (sample.Buttons != pendingRelease || !sample.AxesNeutral)
            {
                pendingRelease = GamepadButtons.None; waiting = true;
                return new(WaitingForRelease: true);
            }
            return new(PressedButton: pendingRelease);
        }
        var pressed = sample.Buttons & discrete;
        if (pressed != GamepadButtons.None)
        {
            if (sample.Buttons == pressed && sample.AxesNeutral && IsSingle(pressed))
            {
                repeating = null;
                if ((pressed & context.ImmediateButtons) != 0)
                {
                    latchedImmediate = pressed;
                    return new(ReleaseAction(pressed, context.Mode), PressedButton: pressed);
                }
                pendingRelease = pressed;
                return new(PressedButton: pressed);
            }
            waiting = true;
            repeating = null;
            return new(WaitingForRelease: true);
        }

        var direction = Direction(sample, context.Mode);
        if (direction is null) { repeating = null; return default; }
        if (repeating != direction)
        {
            repeating = direction; repeatAt = now + (IsScroll(direction.Value) ? 70 : 380);
            return new(direction);
        }
        if (now >= repeatAt)
        {
            repeatAt = now + (IsScroll(direction.Value) ? 70 : 130);
            return new(direction);
        }
        return default;
    }

    private GamepadInputUpdate MapEntry(GamepadSample sample)
    {
        if (pendingRelease != GamepadButtons.None)
        {
            if (sample.Neutral)
            {
                var action = pendingRelease == GamepadButtons.LB ? GamepadAction.OpenToolbar : GamepadAction.OpenAssistant;
                pendingRelease = GamepadButtons.None;
                return new(action);
            }
            if (sample.Buttons != pendingRelease || !sample.AxesNeutral)
                return CancelGesture();
            return default;
        }
        if (sample.Neutral) return default;
        if (sample.AxesNeutral && sample.Buttons is GamepadButtons.LB or GamepadButtons.RB)
        {
            pendingRelease = sample.Buttons;
            return default;
        }
        return CancelGesture();
    }

    private GamepadInputUpdate Gameplay(GamepadSample sample, bool canComplete)
    {
        // LB must precede B/X (or arrive in the same sample). Walking and camera
        // motion are allowed; button/trigger release delimits one fresh gesture.
        if (sample.LeftTrigger > 30 || sample.RightTrigger > 30) return CancelGesture();
        if (pendingRelease == GamepadButtons.None)
        {
            if (GameplayReleased(sample)) return default;
            if (sample.Buttons == GamepadButtons.LB)
            {
                pendingRelease = sample.Buttons;
                return default;
            }
            if (GameplayChordAction(sample.Buttons) is not null)
            {
                gameplayChord = pendingRelease = sample.Buttons;
                return default;
            }
            return CancelGesture();
        }
        if (GameplayReleased(sample))
        {
            var action = GameplayChordAction(gameplayChord);
            if (action == GamepadAction.CompleteCurrent && !canComplete) action = null;
            pendingRelease = gameplayChord = GamepadButtons.None;
            return new(action);
        }
        if (gameplayChord == GamepadButtons.None)
        {
            if (sample.Buttons == pendingRelease) return default;
            if (GameplayChordAction(sample.Buttons) is not null)
            {
                gameplayChord = pendingRelease = sample.Buttons;
                return default;
            }
            return CancelGesture();
        }
        // Either button may release first. Repressing after release started or
        // switching B/X cancels the gesture; a remaining LB never performs an action.
        if ((sample.Buttons & ~pendingRelease) != 0) return CancelGesture();
        pendingRelease = sample.Buttons;
        return default;
    }

    private GamepadInputUpdate CancelGesture()
    {
        waiting = true; pendingRelease = latchedImmediate = gameplayChord = GamepadButtons.None;
        holdAction = null; repeating = null;
        triggerSide = 0; triggerFired = false;
        return new(WaitingForRelease: true);
    }

    private static bool SticksNeutral(GamepadSample sample) =>
        Math.Abs((int)sample.LeftX) < GamepadSample.DeadZone && Math.Abs((int)sample.LeftY) < GamepadSample.DeadZone &&
        Math.Abs((int)sample.RightX) < GamepadSample.DeadZone && Math.Abs((int)sample.RightY) < GamepadSample.DeadZone;

    private static GamepadAction? GameplayChordAction(GamepadButtons buttons) => buttons switch
    {
        GamepadButtons.LB | GamepadButtons.B => GamepadAction.CompleteCurrent,
        GamepadButtons.LB | GamepadButtons.X => GamepadAction.ToggleGuide,
        _ => null
    };

    private static bool GameplayReleased(GamepadSample sample) => sample.Buttons == GamepadButtons.None &&
        sample.LeftTrigger <= 30 && sample.RightTrigger <= 30;

    private GamepadInputUpdate Hold(GamepadAction action, GamepadButtons button, long now)
    {
        if (holdAction != action) { holdAction = action; holdStarted = now; }
        long elapsed = now - holdStarted;
        if (elapsed >= HoldMilliseconds)
        {
            // The neutral sample after a completed hold clears the barrier. No tap
            // may survive it and swallow the next button (e.g. X reset then Y apply).
            pendingRelease = GamepadButtons.None;
            holdAction = null; waiting = true;
            return new(action, 1, true, action, button);
        }
        // 前 110ms 短按静默期不画进度环（仅透传 PressedButton 给按压态），避免每次短按闪出一段进度弧。
        double visualProgress = elapsed < HoldGraceMilliseconds
            ? 0.0
            : Math.Clamp((elapsed - HoldGraceMilliseconds) / (double)(HoldMilliseconds - HoldGraceMilliseconds), 0, 0.999);
        // HoldAction 必须一路带着：攻略窗口用它区分"长按 A 完成"和"长按 Y 跳过"，
        // 两者共用同一条进度通道，丢了动作就会把跳过进度画到完成条上。
        return new(HoldProgress: visualProgress, HoldAction: action, PressedButton: button);
    }

    /// <summary>An analog control used as a repeated discrete step (the zoom triggers).</summary>
    private GamepadInputUpdate Repeat(GamepadAction action, long now)
    {
        if (repeating != action) { repeating = action; repeatAt = now + 260; return new(action); }
        if (now < repeatAt) return default;
        repeatAt = now + 130;
        return new(action);
    }

    private static bool IsSingle(GamepadButtons value) => ((ushort)value & ((ushort)value - 1)) == 0;
    private static bool IsScroll(GamepadAction value) => value is GamepadAction.ScrollUp or GamepadAction.ScrollDown or
        GamepadAction.ScrollLeft or GamepadAction.ScrollRight;

    private static GamepadAction? ReleaseAction(GamepadButtons button, GamepadInputMode mode) => button switch
    {
        GamepadButtons.A when mode != GamepadInputMode.Detail => GamepadAction.Accept,
        GamepadButtons.B => GamepadAction.Back,
        GamepadButtons.Y when mode == GamepadInputMode.EnemyFilter => GamepadAction.ApplyEnemyFilters,
        GamepadButtons.X when mode == GamepadInputMode.Detail => GamepadAction.ExpandImage,
        GamepadButtons.Y when mode == GamepadInputMode.Tools => GamepadAction.ToolsPrimary,
        GamepadButtons.X when mode == GamepadInputMode.Tools => GamepadAction.ToolsSecondary,
        GamepadButtons.LB when mode is GamepadInputMode.Detail or GamepadInputMode.Image or GamepadInputMode.Tools => GamepadAction.PreviousPage,
        GamepadButtons.RB when mode is GamepadInputMode.Detail or GamepadInputMode.Image or GamepadInputMode.Tools => GamepadAction.NextPage,
        _ => null
    };

    private GamepadAction? Direction(GamepadSample sample, GamepadInputMode mode)
    {
        const GamepadButtons directions = GamepadButtons.Up | GamepadButtons.Down | GamepadButtons.Left | GamepadButtons.Right;
        if ((sample.Buttons & ~directions) != 0) return null;
        if (sample.Buttons != GamepadButtons.None)
        {
            return sample.Buttons switch
            {
                GamepadButtons.Up => GamepadAction.Up, GamepadButtons.Down => GamepadAction.Down,
                GamepadButtons.Left => GamepadAction.Left, GamepadButtons.Right => GamepadAction.Right,
                _ => null
            };
        }
        if (mode is GamepadInputMode.Detail or GamepadInputMode.Image)
        {
            if (Math.Abs((int)sample.RightY) >= GamepadSample.DeadZone)
                return sample.RightY > 0 ? GamepadAction.ScrollUp : GamepadAction.ScrollDown;
            if (Math.Abs((int)sample.RightX) >= GamepadSample.DeadZone)
                return sample.RightX > 0 ? GamepadAction.ScrollRight : GamepadAction.ScrollLeft;
        }
        // Lock to the dominant menu axis until the stick recenters or crosses a deliberate diagonal.
        int x = sample.LeftX, y = sample.LeftY;
        int ax = Math.Abs(x), ay = Math.Abs(y);
        const int enter = GamepadSample.DeadZone, release = enter * 2 / 3, margin = 4500;
        bool holdX = repeating is GamepadAction.Left or GamepadAction.Right;
        bool holdY = repeating is GamepadAction.Up or GamepadAction.Down;
        var horizontal = x > 0 ? GamepadAction.Right : GamepadAction.Left;
        var vertical = y > 0 ? GamepadAction.Up : GamepadAction.Down;
        if (holdX && repeating == horizontal && ax >= release && ay < ax + margin) return horizontal;
        if (holdY && repeating == vertical && ay >= release && ax < ay + margin) return vertical;
        if (Math.Max(ax, ay) < enter) return null;
        return ax > ay ? horizontal : vertical;
    }
}
