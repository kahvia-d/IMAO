using System.Globalization;
using System.Text.RegularExpressions;
using System.Xml.Linq;
using IMao_WinUI.Core.Helpers;

static void Require(bool condition, string message)
{
    if (!condition) throw new InvalidOperationException(message);
}

const string name = "自己的路线 {0}";
CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("en-US");
Require(UiText.Get("路线导航") == "Routes", "English navigation");
Require(UiText.Format($"合集「{name}」") == $"Collection “{name}”", "Preserve user-supplied names and braces");
Require(UiText.Get(name) == name, "Unknown strings must pass through");
Require(UiText.Get("地图资源离线包 (*.zip)\0*.zip\0\0") == "Offline map pack (*.zip)\0*.zip\0\0", "File picker delimiters");

int labels = 0;
foreach (var file in Directory.EnumerateFiles(Path.Combine(AppContext.BaseDirectory, "Views"), "*.xaml", SearchOption.AllDirectories))
{
    foreach (var attr in XDocument.Load(file).Descendants().Attributes())
    {
        const string prefix = "{loc:Localized Source='";
        if (!attr.Value.StartsWith(prefix, StringComparison.Ordinal)) continue;
        var key = attr.Value[prefix.Length..^2];
        Require(UiText.Get(key) != key, $"No English text for {key} in {file}");
        labels++;
    }
}
Require(labels > 300, "Localized XAML labels were not loaded");

string[] Placeholders(string s) => Regex.Matches(s, @"\{[0-9]+[^{}]*\}").Select(m => m.Value).Order().ToArray();
foreach (var (source, english) in UiText.English)
{
    Require(!string.IsNullOrWhiteSpace(english), $"Empty translation of {source}");
    Require(Placeholders(source).SequenceEqual(Placeholders(english)), $"Missing or modified placeholder in {source}");
    if (Placeholders(source).Length != 0) _ = System.Text.CompositeFormat.Parse(english);
}

CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("zh-CN");
foreach (var key in UiText.English.Keys) Require(UiText.Get(key) == key, $"Chinese mismatch for {key}");
Require(UiText.Format($"合集「{name}」") == $"合集「{name}」", "Chinese template");
Console.WriteLine($"Validated {labels} XAML labels and {UiText.English.Count} bilingual entries.");
