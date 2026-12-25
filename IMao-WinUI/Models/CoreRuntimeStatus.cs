using IMao_WinUI.Core.Helpers;
using System.Text.Json.Serialization;

namespace IMao_WinUI.Models;

public sealed class CoreRuntimeStatus
{
    [JsonPropertyName("ocrBackend")]
    public OcrBackendStatus? OcrBackend { get; init; }

    [JsonPropertyName("diagnosticCapture")]
    public DiagnosticCaptureStatus? DiagnosticCapture { get; init; }

    [JsonPropertyName("resourceSnapshotId")]
    public string ResourceSnapshotId { get; init; } = "";

    [JsonPropertyName("resourcesReady")]
    public bool ResourcesReady { get; init; }

    [JsonPropertyName("sequence")]
    public long Sequence { get; init; }

    [JsonPropertyName("coreVersion")]
    public string CoreVersion { get; init; } = "-";

    [JsonPropertyName("coreState")]
    public string CoreState { get; init; } = "connecting";

    [JsonPropertyName("gameState")]
    public string GameState { get; init; } = "unknown";

    [JsonPropertyName("localization")]
    public string Localization { get; init; } = "waiting";

    [JsonPropertyName("quality")]
    public string Quality { get; init; } = string.Empty;

    [JsonPropertyName("message")]
    public string Message { get; init; } = UiText.Get("正在连接核心");

    [JsonPropertyName("minimapMarkers")]
    public int MinimapMarkers { get; init; }

    [JsonPropertyName("mapMarkers")]
    public int MapMarkers { get; init; }

    [JsonPropertyName("frameMilliseconds")]
    public int FrameMilliseconds { get; init; }

    [JsonPropertyName("lastGoodAgeMilliseconds")]
    public int LastGoodAgeMilliseconds { get; init; }

    [JsonPropertyName("minimapRawKeypoints")]
    public int MinimapRawKeypoints { get; init; }

    [JsonPropertyName("minimapRetainedKeypoints")]
    public int MinimapRetainedKeypoints { get; init; }

    [JsonPropertyName("minimapDynamicMaskPercent")]
    public int MinimapDynamicMaskPercent { get; init; }

    [JsonPropertyName("gameFocused")]
    public bool GameFocused { get; init; }

    [JsonPropertyName("statusBarEnabled")]
    public bool StatusBarEnabled { get; init; } = true;

    [JsonPropertyName("mapStatusBarEnabled")]
    public bool MapStatusBarEnabled { get; init; } = true;

    [JsonPropertyName("statusBallEnabled")]
    public bool StatusBallEnabled { get; init; }

    [JsonPropertyName("directionMode")]
    public int DirectionMode { get; init; }

    // 只有 CoreHost 确认叠加已经启动后，首页才切换到“停止”。
    // 资源加载或纯管道连接不能被误显示为“正在运行”。
    public bool IsRunning => CoreState is "running" or "startingOverlay" or "stopping";

    public string DisplayState => CoreState switch
    {
        "connecting" => UiText.Get("正在连接核心"),
        "ready" => UiText.Get("核心已就绪"),
        "waitingForGame" => UiText.Get("等待游戏窗口"),
        "startingOverlay" => UiText.Get("正在启动叠加层"),
        "loading" => UiText.Get("正在加载资源"),
        "running" => UiText.Get("正在运行"),
        "recovering" => UiText.Get("正在恢复定位"),
        "stopping" => UiText.Get("正在停止"),
        "stopped" => UiText.Get("核心已停止"),
        "faulted" => UiText.Get("核心故障"),
        _ => CoreState
    };
}

public sealed class OcrBackendStatus
{
    [JsonPropertyName("requested")]
    public string Requested { get; init; } = "";
    [JsonPropertyName("backend")]
    public string Backend { get; init; } = "waiting";
    [JsonPropertyName("adapter")]
    public int Adapter { get; init; }
    [JsonPropertyName("fallback")]
    public string Fallback { get; init; } = "";

    public string DisplayText => Backend switch
    {
        "waiting" => UiText.Get("坐标识别：等待初始化"),
        "failed" => UiText.Format($"坐标识别：不可用 · {Fallback}"),
        _ => Requested == "cloud" ? UiText.Get("坐标识别：云游戏增强（就绪）") : UiText.Get("坐标识别：默认通用（就绪）")
    };
}

public sealed class DiagnosticCaptureStatus
{
    [JsonPropertyName("state")]
    public string State { get; init; } = "idle";
    [JsonPropertyName("directory")]
    public string Directory { get; init; } = "";
    [JsonPropertyName("elapsedMs")]
    public long ElapsedMs { get; init; }
    [JsonPropertyName("captureElapsedMs")]
    public long? CaptureElapsedMs { get; init; }
    [JsonPropertyName("peakQueuedBytes")]
    public long PeakQueuedBytes { get; init; }
    [JsonPropertyName("acceptedImages")]
    public long AcceptedImages { get; init; }
    [JsonPropertyName("durationMs")]
    public long DurationMs { get; init; } = 180000;
    [JsonPropertyName("savedImages")]
    public long SavedImages { get; init; }
    [JsonPropertyName("missingImages")]
    public long MissingImages { get; init; }
    [JsonPropertyName("queuedBytes")]
    public long QueuedBytes { get; init; }
    [JsonPropertyName("diskBytes")]
    public long DiskBytes { get; init; }
    [JsonPropertyName("error")]
    public string Error { get; init; } = "";
}
