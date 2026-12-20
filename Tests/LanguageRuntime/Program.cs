using IMao_WinUI.Models;
using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Core.Updates;
using System.Text.Json;
using IMao_WinUI.Helpers;
using IMao_WinUI.StringItems;

static void Check(bool valid, string behavior)
{
    if (!valid) throw new InvalidOperationException(behavior);
    Console.WriteLine($"PASS {behavior}");
}

var chest = new MapFilterItem(new("qzx_03", "qzx_03", "Chest"), "精密奇藏箱", "收集物", null);
Check(chest.Matches("advanced supply") && chest.Matches("奇藏箱") && chest.Matches("qzx_03"),
    "Search a resource-updated marker by English, official Chinese or stable ID");
Check(!new MapFilterItem(new("qzx_03", "qzx_03", "Chest"), "已更名", "收集物", null).Matches("advanced supply"),
    "Never apply obsolete names to a renamed marker");
Check(UiLanguage.Resolve("system", "zh-TW") == "zh-CN" && UiLanguage.Resolve("system", "en-GB") == "en-US" &&
      UiLanguage.Resolve("system", "pt-BR") == "en-US", "System mode selects one of two complete languages");
var systemTarget = UiLanguage.Resolve("system");
var scratch = Directory.CreateTempSubdirectory("imao-language-");
try
{
    string path = Path.Combine(scratch.FullName, "language.txt");
    UiLanguage.Save("zh-CN", path);
    Check(UiLanguage.Resolve(UiLanguage.Read(path), "en-US") == "zh-CN", "Manual choice persists across sessions");
    UiLanguage.Save("en-US", path);
    Check(UiLanguage.Resolve(UiLanguage.Read(path), "zh-CN") == "en-US", "Explicit English overrides Chinese Windows");
    UiLanguage.Apply("zh-CN");
    UiLanguage.Initialize(true, message => throw new Exception(message), path);
    Check(!UiLanguage.English && UiLanguage.RequiresRestart("en-US") && UiLanguage.Preference == "en-US",
        "The parked shell keeps the active language and remembers a deferred preference");
    UiLanguage.Initialize(false, message => throw new Exception(message), path);
    Check(UiLanguage.English && !UiLanguage.RequiresRestart("en-US") &&
        Environment.GetEnvironmentVariable(UiLanguage.SessionVariable) == "en-US",
        "A fresh launch ignores the previous session and passes English to CoreHost");
    UiLanguage.Save("zh-CN", path);
    UiLanguage.Initialize(true, message => throw new Exception(message), path);
    Check(UiLanguage.English && UiLanguage.RequiresRestart("zh-CN"), "A resumed English shell keeps its language");
    UiLanguage.Initialize(false, message => throw new Exception(message), path);
    Check(!UiLanguage.English && UiLanguage.Read(path) == "zh-CN", "A restart restores the saved Chinese preference");
    UiLanguage.Save("system", path);
    UiLanguage.Apply(systemTarget == "en-US" ? "zh-CN" : "en-US");
    Check(UiLanguage.Resolve("system") == systemTarget && UiLanguage.RequiresRestart("system"),
        "The restart prompt uses the original Windows language even after applying a manual preference");
    UiLanguage.Apply(systemTarget);
    Check(!UiLanguage.RequiresRestart("system"), "Matching the current language needs no restart prompt");
    Check(UiLanguage.Read(path) == "system", "System mode clears manual override");
    File.WriteAllText(path, "unsupported");
    var warning = "";
    Check(UiLanguage.Read(path, message => warning = message) == "system" && warning.Length > 0,
        "Invalid preference falls back with a diagnostic");
}
finally { scratch.Delete(true); }
UiLanguage.Apply("en-US");
Check(GameText.Display("龙衔珠") == "Gemberry" && GameText.Display("蚀夜幽兰") == "Erodorchid" &&
      GameText.Display("暗鬃狼") == "Havoc Dreadmane" && GameText.Display("岩蛛S4型") == "Geospider S4" &&
      GameText.Display("梦枢天罗") == "Simulacrum Nexus", "Game item, enemy and region names match the English glossary");
Check(GameText.Display("精密奇藏箱") == "Advanced Supply Chest" && GameText.Display("未收录的活动") == "未收录的活动",
    "Localized names use the supplied catalog with original-text fallback");
Check(GameText.Guide("可直接采集") is { Length: > 0 } && GameText.Guide("可直接采集，已更改") == null,
    "Guide lookup invalidates translations when upstream text changes");
Check(GameText.Guide("在标点附近与山顶的小机器人互动后开始挑战")?.Contains("robot", StringComparison.OrdinalIgnoreCase) == true,
      "The summit challenge keeps the instruction to interact with the robot");
Check(GameText.Guide("纪闻任务“今夜无人应答”奖励")?.Contains("No Response Tonight", StringComparison.Ordinal) == true,
      "The reward guide uses the in-game quest name");
UiLanguage.Apply("zh-CN");
Check(GameText.Display("精密奇藏箱") == "精密奇藏箱" && GameText.Guide("可直接采集") == null, "Chinese UI preserves original content");

var root = Path.GetFullPath(args.FirstOrDefault() ?? Directory.GetCurrentDirectory());
var map = Path.Combine(root, "Assets", "KuroMap");
ResourceSessionPaths.UseServiceRoots(map, map, true);
var strings = new StringItem();
strings.LoadString("zh-CN");
var catalog = MapFilterCatalog.Load(strings.itemsDatas.SelectMany(group => group.ItemDatas
    .Select(item => new MapFilterSourceItem(item.Id, item.Name_SpecifiedLanguage, group.Category))));
var presets = catalog.CharacterGroups.Concat(catalog.WeaponGroups).ToArray();
var ids = catalog.Items.Select(i => i.Id).ToArray();
UiLanguage.Apply("en-US");
bool Han(string text) => text.Any(c => c is >= '\u3400' and <= '\u9fff');
var failed = catalog.Items.Where(i => Han(i.EnglishName) || i.EnglishName == i.Id || !i.Matches(i.OfficialName) ||
    !i.Matches(i.EnglishName) || !i.Matches(i.Id)).Select(i => i.OfficialName).ToArray();
Check(catalog.Items.Count > 0 && failed.Length == 0, $"English names and bilingual search for {ids.Length} filters. Missing {string.Join(", ", failed)}");
Check(catalog.EnemyOptions.Count > 0 && catalog.EnemyOptions.All(o => !Han(o.Label(true)) &&
    (o.Facet == EnemyFacet.Cost || File.Exists(o.Icon))), $"English names and offline icons for {catalog.EnemyOptions.Count} enemy filters");
Check(presets.Length > 0 && presets.All(p => !Han(p.DisplayName) && p.Matches(p.DisplayName) && p.Matches(p.Name)),
    $"Bilingual search for {presets.Length} character and weapon presets");
var distinct = new HashSet<string>();
int descriptions = 0;
foreach (var file in Directory.EnumerateFiles(Path.Combine(map, "states"), "state-*.json"))
{
    using var document = JsonDocument.Parse(File.ReadAllBytes(file));
    foreach (var group in document.RootElement.EnumerateArray())
    foreach (var point in group.GetProperty("location").EnumerateArray())
    {
        if (!point.TryGetProperty("description", out var property) || string.IsNullOrWhiteSpace(property.GetString())) continue;
        string original = property.GetString()!;
        descriptions++;
        distinct.Add(original.Trim().ReplaceLineEndings("\n"));
        if (GameText.Guide(original) is not { Length: > 0 } translated || translated == original ||
            translated != GameText.Guide(" \t" + original.ReplaceLineEndings("\r\n") + "\r\n"))
            throw new InvalidDataException($"Missing or invalid translation at {file} / {point.GetProperty("id")}");
    }
}
Check(descriptions > 0 && distinct.Count < descriptions, $"{descriptions} point descriptions use {distinct.Count} distinct texts");
UiLanguage.Apply("zh-CN");
Check(presets.All(p => p.DisplayName == p.Name) && ids.SequenceEqual(catalog.Items.Select(i => i.Id)),
    "Switching languages preserves all filter identities and original labels");
