using System.Text.Json;

namespace IMao_WinUI.Helpers;

/// <summary>大世界（stateId = 8）区域地理锚点。</summary>
internal readonly record struct OverworldRegionAnchor(double X, double Y, string RegionId);

/// <summary>
/// 负责将库街区点位解析到 IMao 首页展示的子区域。
/// 大世界点位统一按全图锚点坐标归属，避免上游 countryId 误标导致跨国度串区。
/// </summary>
internal static class RegionalMapRegionResolver
{
    /// <summary>统一规范官方收集物 ID（与 MapFilterCatalog 保持一致）。</summary>
    public static string NormalizeOfficialId(string id) => id switch
    {
        "sx·qq" => "sx_qq",
        "sx·lgn" => "sx_lgn",
        _ => id
    };

    /// <summary>
    /// 从 country.json 加载全大世界（stateId = 8）的二级与三级子区域坐标锚点。
    /// 三级子区域（children）的 mapState 常为空串，因此统一继承所属二级区域的 RegionId。
    /// </summary>
    public static IReadOnlyList<OverworldRegionAnchor> LoadOverworldAnchors(string countryJsonPath)
    {
        var anchors = new List<OverworldRegionAnchor>();
        if (!File.Exists(countryJsonPath)) return anchors;

        try
        {
            using var doc = JsonDocument.Parse(File.ReadAllBytes(countryJsonPath));
            if (doc.RootElement.ValueKind != JsonValueKind.Array) return anchors;

            foreach (var country in doc.RootElement.EnumerateArray())
            {
                if (!country.TryGetProperty("countrys", out var areas) || areas.ValueKind != JsonValueKind.Array) continue;
                foreach (var area in areas.EnumerateArray())
                {
                    int sid = area.TryGetProperty("stateId", out var sEl) && sEl.TryGetInt32(out int sv) ? sv : 0;
                    if (sid != 8) continue;

                    string ms = area.TryGetProperty("mapState", out var mEl) ? mEl.GetString() ?? "" : "";
                    string regId = MapStateToRegionId(ms);
                    if (TryReadPosition(area, out double ax, out double ay))
                    {
                        anchors.Add(new OverworldRegionAnchor(ax, ay, regId));
                    }

                    if (!area.TryGetProperty("children", out var children) || children.ValueKind != JsonValueKind.Array) continue;
                    foreach (var child in children.EnumerateArray())
                    {
                        int csid = child.TryGetProperty("stateId", out var csEl) && csEl.TryGetInt32(out int csv) ? csv : 0;
                        if (csid != 8) continue;
                        if (TryReadPosition(child, out double cx, out double cy))
                        {
                            anchors.Add(new OverworldRegionAnchor(cx, cy, regId));
                        }
                    }
                }
            }
        }
        catch { }

        return anchors;
    }

    /// <summary>根据 stateId、坐标及全局大世界锚点解析点位所属区域。</summary>
    public static string ResolveRegionId(
        string normalizedTypeId,
        int stateId,
        int countryId,
        double x,
        double y,
        IReadOnlyList<OverworldRegionAnchor> overworldAnchors)
    {
        if (stateId != 8)
        {
            return stateId switch
            {
                900 => "tethys",
                902 => "lowervault",
                903 => "avinoleum",
                905 => "fabricatorium",
                906 => "lahai",
                909 => "darkplain",
                910 => "timeriftruins",
                912 => "mengshutianluo",
                _ => "jinzhou"
            };
        }

        // 大世界点位直接基于全图锚点做最近邻归属，不按上游易误标的 countryId 分桶。
        if (overworldAnchors.Count > 0)
        {
            string bestRegion = overworldAnchors[0].RegionId;
            double bestDistance = double.MaxValue;
            foreach (var anchor in overworldAnchors)
            {
                double dx = anchor.X - x;
                double dy = anchor.Y - y;
                double dist = dx * dx + dy * dy;
                if (dist < bestDistance)
                {
                    bestDistance = dist;
                    bestRegion = anchor.RegionId;
                }
            }
            return bestRegion;
        }

        // 仅在缺少 country.json 锚点表时退回按分类与 countryId 兜底。
        if (normalizedTypeId == "sx_lgn") return "laguna";
        if (normalizedTypeId == "sx_qq") return "qiqiu";

        return countryId switch
        {
            900 => "blackshores",
            3 => "laguna",
            4 => "roysurface",
            5 => "buffalo",
            _ => "jinzhou"
        };
    }

    private static string MapStateToRegionId(string mapState) => mapState switch
    {
        "1" => "jinzhou",
        "8" => "mengzhou",
        "3" => "laguna",
        "4" => "qiqiu",
        "6" => "roysurface",
        "9" => "buffalo",
        _ => "blackshores"
    };

    private static bool TryReadPosition(JsonElement element, out double x, out double y)
    {
        x = 0;
        y = 0;
        return element.TryGetProperty("xPosition", out var xEl) && xEl.TryGetDouble(out x) &&
               element.TryGetProperty("yPosition", out var yEl) && yEl.TryGetDouble(out y);
    }
}
