#nullable enable
using System.Diagnostics;
using System.Globalization;

namespace IMao_WinUI.Services;

internal sealed class Measurement
{
    [System.Text.Json.Serialization.JsonInclude] public long Count { get; private set; }
    [System.Text.Json.Serialization.JsonInclude] public double Sum { get; private set; }
    public double? Mean => Count == 0 ? null : Sum / Count;
    [System.Text.Json.Serialization.JsonInclude] public double? Peak { get; private set; }
    public void Add(double? value)
    {
        if (value is not double n || !double.IsFinite(n) || n < 0) return;
        Sum += n;
        Peak = Math.Max(Peak ?? 0, n);
        Count++;
    }
    public void Merge(Measurement other)
    {
        Count += other.Count;
        Sum += other.Sum;
        if (other.Peak is double peak) Peak = Math.Max(Peak ?? 0, peak);
    }
}

internal sealed class PerformanceWindow
{
    public Measurement CaptureFps { get; init; } = new();
    public Measurement CaptureMs { get; init; } = new();
    public Measurement Readback { get; init; } = new();
    public Measurement OcrAge { get; init; } = new();
    public Measurement StaleOcrAge { get; init; } = new();
    public Measurement OcrWork { get; init; } = new();
    public Measurement Tracking { get; init; } = new();
    public Measurement Map { get; init; } = new();
    public Measurement FirstMap { get; init; } = new();
    public int Tracked { get; set; }
    public int Lost { get; set; }
    public int Reacquired { get; set; }
    public int Teleports { get; set; }
    public int MapOpened { get; set; }
    public int MapClosed { get; set; }
    public int GlobalSearches { get; set; }
    public int Errors { get; set; }
    public double? TrackingPercent => Tracking.Count > 0 ? 100d * Tracked / Tracking.Count : null;

    public void Merge(PerformanceWindow w)
    {
        CaptureFps.Merge(w.CaptureFps);
        CaptureMs.Merge(w.CaptureMs);
        Readback.Merge(w.Readback);
        OcrAge.Merge(w.OcrAge);
        OcrWork.Merge(w.OcrWork);
        StaleOcrAge.Merge(w.StaleOcrAge);
        Tracking.Merge(w.Tracking);
        Map.Merge(w.Map);
        FirstMap.Merge(w.FirstMap);
        Tracked += w.Tracked;
        Lost += w.Lost;
        Reacquired += w.Reacquired;
        Teleports += w.Teleports;
        MapOpened += w.MapOpened;
        MapClosed += w.MapClosed;
        GlobalSearches += w.GlobalSearches;
        Errors += w.Errors;
    }
}

// Consume only allow-listed numbers from the existing pipe. No log lines, paths,
// coordinates, image data or player identifiers cross the measurement boundary.
internal sealed class PerformanceEvents
{
    private readonly object gate = new();
    private PerformanceWindow pending = new();
    private bool onMap;
    private long? openedAt;

    private static ReadOnlySpan<char> Field(string details, string key)
    {
        var text = details.AsSpan();
        while (!text.IsEmpty)
        {
            var end = text.IndexOf(' ');
            var pair = end < 0 ? text : text[..end];
            if (pair.StartsWith(key, StringComparison.Ordinal)) return pair[key.Length..];
            if (end < 0) break;
            text = text[(end + 1)..];
        }
        return default;
    }

    private static double? Number(string text, string key) =>
        double.TryParse(Field(text, key), NumberStyles.Float, CultureInfo.InvariantCulture, out var n) &&
        double.IsFinite(n) && n >= 0 ? n : null;

    public void Record(string name, string details, bool error = false)
    {
        lock (gate)
        {
            if (error) pending.Errors++;
            switch (name)
            {
                case "capture-cadence":
                    pending.CaptureFps.Add(Number(details, "fps="));
                    pending.CaptureMs.Add(Number(details, "captureAvgMs="));
                    break;
                case "capture-wgc-frames":
                    pending.Readback.Add(Number(details, "winReadbackAvgMs="));
                    break;
                case "coordinate-readout-latency":
                    // Older cores have no eligibility flag. Keep those captures readable.
                    var age = Field(details, "eligible=") is "0" ? pending.StaleOcrAge : pending.OcrAge;
                    age.Add(Number(details, "captureToConsumeMs="));
                    pending.OcrWork.Add(Number(details, "submitToCompleteMs="));
                    break;
                case "visual-local-tracking-time":
                    var accepted = Field(details, "accepted=");
                    if (Number(details, "durationMs=") is double ms && (accepted is "1" or "0"))
                    {
                        pending.Tracking.Add(ms);
                        if (accepted is "1") pending.Tracked++;
                    }
                    break;
                case "game-state":
                    var state = Field(details, "state=");
                    if (state is "BigMap" && !onMap)
                    {
                        onMap = true;
                        openedAt = Stopwatch.GetTimestamp();
                        pending.MapOpened++;
                    }
                    else if (onMap && state is "Gameplay" or "Unknown")
                    {
                        onMap = false;
                        openedAt = null;
                        pending.MapClosed++;
                    }
                    break;
                case "map-viewport-result":
                    pending.Map.Add(Number(details, "durationMs="));
                    if (Field(details, "scope=") is "global") pending.GlobalSearches++;
                    if (openedAt is long start && Field(details, "accepted=") is "true")
                    {
                        pending.FirstMap.Add(Stopwatch.GetElapsedTime(start).TotalMilliseconds);
                        openedAt = null;
                    }
                    break;
                case "coordinate-recovery": pending.Lost++; break;
                case "player-location-reacquire": pending.Reacquired++; break;
                case "corehost-stopped": onMap = false; openedAt = null; break;
            }
        }
    }

    public void MarkTeleport() { lock (gate) pending.Teleports++; }
    public PerformanceWindow Take()
    {
        lock (gate)
        {
            var result = pending;
            pending = new();
            return result;
        }
    }
}
