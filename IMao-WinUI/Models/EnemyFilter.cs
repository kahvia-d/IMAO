using System.Text.Json;
using IMao_WinUI.Core.Helpers;

namespace IMao_WinUI.Models;

internal enum EnemyFacet { Set, Cost, Material }

internal enum EnemyPadPhase { Idle, HoldingReset, ResetDone, PressingApply, Applied }

internal readonly record struct EnemyPadFeedback(EnemyPadPhase Phase, double Progress = 0)
{
    public bool Confirmed => Phase is EnemyPadPhase.ResetDone or EnemyPadPhase.Applied;
}

internal sealed record EnemyOption(EnemyFacet Facet, string Id, string Name, string? Icon)
{
    public string Key => $"{Facet}:{Id}";
    public string Label(bool english) => english ? GameText.InEnglish(Name) : Name;
}

internal sealed record EnemyTags(string[] Sets, string[] Costs, string[] Materials)
{
    public string[] Values(EnemyFacet facet) => facet switch
    {
        EnemyFacet.Set => Sets,
        EnemyFacet.Cost => Costs,
        EnemyFacet.Material => Materials,
        _ => throw new ArgumentOutOfRangeException(nameof(facet))
    };

    public static EnemyTags Read(string id, JsonElement item, List<string> warnings)
    {
        string[] ReadList(string field)
        {
            if (!item.TryGetProperty(field, out var list)) return [];
            var result = new HashSet<string>(StringComparer.Ordinal);
            if (list.ValueKind == JsonValueKind.Array)
            {
                foreach (var value in list.EnumerateArray())
                {
                    string? key = value.ValueKind == JsonValueKind.String ? value.GetString() : null;
                    if (!string.IsNullOrEmpty(key) && key.All(char.IsAsciiDigit)) result.Add(key);
                    else Warn();
                }
            }
            else Warn();
            return result.ToArray();

            void Warn() => warnings.Add(UiText.Get("敌人筛选数据异常：") + id + "/" + field);
        }

        var materials = ReadList("growUpList");
        // Kuro's six gladiators have rounded, concatenated drop IDs. They are lossy:
        // two different drops can have identical raw text. Only correct exact known
        // pairs so a repaired upstream record takes precedence automatically.
        if (materials is [var raw])
        {
            materials = (id, raw) switch
            {
                ("SP_IconMonsterHead_32036_UI", "411000244110004000000000") => ["41100014", "41100024", "41100054"],
                ("SP_IconMonsterHead_32037_UI", "4110001441100020") => ["41100014", "41100024"],
                ("SP_IconMonsterHead_32038_UI", "411000144110002000000000") => ["41100014", "41100024", "41100044"],
                ("SP_IconMonsterHead_32039_UI", "411000244110004000000000") => ["41100024", "41100044", "41100054"],
                ("SP_IconMonsterHead_32040_UI", "411000144110002000000000") => ["41100014", "41100024", "41100054"],
                ("SP_IconMonsterHead_32041_UI", "41100014411000200000000000000000") => ["41100014", "41100024", "41100044", "41100054"],
                _ => materials
            };
        }
        return new(ReadList("groupList"), ReadList("costList"), materials);
    }
}

// Per-window browsing state. Never stored in the map selection or route snapshot.
internal sealed class EnemyFilter
{
    public const string CategoryKey = "category:敌人";
    private readonly HashSet<EnemyOption> selected = [];
    public int Count => selected.Count;
    public bool Contains(EnemyOption option) => selected.Contains(option);
    public void Toggle(EnemyOption option)
    {
        if (!selected.Remove(option)) selected.Add(option);
    }
    public void Clear() => selected.Clear();
    public EnemyFilter Copy()
    {
        var result = new EnemyFilter();
        result.selected.UnionWith(selected);
        return result;
    }
    public bool Matches(MapFilterItem item)
    {
        if (Count == 0) return true;
        if (item.Enemy is not { } tags) return false;
        int required = 0, matched = 0;
        foreach (var option in selected)
        {
            int bit = 1 << (int)option.Facet;
            required |= bit;
            if (tags.Values(option.Facet).Contains(option.Id)) matched |= bit;
        }
        return required == matched;
    }

    public static string Heading(EnemyFacet facet, bool english) => facet switch
    {
        EnemyFacet.Set => english ? "Sonata Effects" : "声骸套装",
        EnemyFacet.Material => english ? "Upgrade materials" : "养成材料",
        _ => "COST"
    };

    public static IReadOnlyList<EnemyOption> Options(IEnumerable<MapFilterItem> items, List<string> warnings)
    {
        var enemies = items.Select(i => i.Enemy).OfType<EnemyTags>().ToArray();
        if (enemies.Length == 0) return [];
        string root = Path.Combine(AppContext.BaseDirectory, "Views", "EnemyFilters");
        Dictionary<string, Dictionary<string, string>> labels = [];
        try
        {
            labels = JsonSerializer.Deserialize<Dictionary<string, Dictionary<string, string>>>(
                File.ReadAllText(Path.Combine(root, "labels.json"))) ?? throw new JsonException();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException)
        {
            warnings.Add(UiText.Get("敌人筛选名称读取失败：") + ex.Message);
        }
        var result = new List<EnemyOption>();
        foreach (var facet in Enum.GetValues<EnemyFacet>())
        {
            var ids = enemies.SelectMany(t => t.Values(facet)).ToHashSet(StringComparer.Ordinal);
            if (facet == EnemyFacet.Cost)
            {
                foreach (string cost in ids.OrderByDescending(c => c.Length).ThenByDescending(c => c, StringComparer.Ordinal))
                    result.Add(new(facet, cost, "COST " + cost, null));
                continue;
            }
            string group = facet == EnemyFacet.Set ? "groupTag" : "growUpTag";
            foreach (var (id, label) in labels.GetValueOrDefault(group) ?? [])
            {
                if (string.IsNullOrWhiteSpace(label) || !ids.Remove(id)) continue;
                string path = Path.Combine(root, $"{group}-{id}.png");
                bool available = File.Exists(path);
                if (!available) warnings.Add(UiText.Get("缺少敌人筛选图标：") + label);
                result.Add(new(facet, id, label, available ? path : null));
            }
            if (ids.Count > 0)
                warnings.Add(UiText.Get("无法识别的敌人筛选标签：") + group + " " + string.Join(", ", ids));
        }
        return result.AsReadOnly();
    }
}
