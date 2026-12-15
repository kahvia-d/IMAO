using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Core.Updates;

namespace IMao_WinUI.Helpers;

/// <summary>Fixed before any map-dependent service is constructed; never changed during a session.</summary>
internal static class ResourceSessionPaths
{
    public static ResourceSnapshotService? Snapshots { get; private set; }
    private static string? serviceMap, serviceIcons;
    private static bool serviceStrict;
    internal static bool Updated => Snapshots?.Current.Bundled == false || serviceStrict;
    // Only read the immutable roots selected by the authenticated parent. The
    // service doesn't participate in update checks, commit or rollback.
    internal static void UseServiceRoots(string map, string icons, bool strict)
    {
        if (Snapshots != null || serviceMap != null || !Path.IsPathFullyQualified(map) || !Path.IsPathFullyQualified(icons))
            throw new InvalidOperationException(UiText.Get("无法确认后台地图资源"));
        serviceMap = map;
        serviceIcons = icons;
        serviceStrict = strict;
    }
    public static string MapDataRoot => serviceMap ?? Snapshots?.Current.MapDataRoot ?? Path.Combine(AppContext.BaseDirectory, "Assets", "KuroMap");
    /// <summary>An empty snapshot root means the icons are still inside the map-data root.</summary>
    public static string MapIconRoot => Snapshots?.Current.MapIconRoot is { Length: > 0 } root ? root : serviceIcons ?? MapDataRoot;
    public static void Initialize(ResourceSnapshotService snapshots)
    {
        if (Snapshots is not null) throw new InvalidOperationException(UiText.Get("资源会话已经初始化，请重启后切换。"));
        Snapshots = snapshots;
    }
}
