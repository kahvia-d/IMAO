#nullable enable
using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace IMao_WinUI.Core.Helpers;

// Display-only. No translated label is used to resolve a marker or write a profile.
// The native guide consumes the same files. An exact digest of the text, not the
// point ID, prevents reusing instructions when the online guide changes.
public static class GameText
{
    private static readonly Lazy<Dictionary<string, string>> Terms = new(() => Read("terms"));
    private static readonly Lazy<Dictionary<string, string>> Guides = new(() => Read("guides"));
    public static Action<string> Diagnostic { get; set; } = line => System.Diagnostics.Trace.WriteLine(line);
    private static bool English => CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "en";

    private static Dictionary<string, string> Read(string name)
    {
        try
        {
            using var input = File.OpenRead(Path.Combine(AppContext.BaseDirectory, "Languages", "en-US", name + ".json"));
            return JsonSerializer.Deserialize<Dictionary<string, string>>(input) ?? throw new InvalidDataException(name);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException or InvalidDataException)
        {
            Diagnostic($"english-{name}-unavailable {error.GetType().Name}");
            return new(StringComparer.Ordinal);
        }
    }

    public static string InEnglish(string original) =>
        Terms.Value.TryGetValue(original, out var label) && !string.IsNullOrWhiteSpace(label) ? label : original;
    public static string Display(string original) => English ? InEnglish(original) : original;
    public static string? Guide(string source)
    {
        if (!English || string.IsNullOrWhiteSpace(source)) return null;
        var normalized = source.Trim(' ', '\t', '\r', '\n', '\f', '\v').Replace("\r\n", "\n").Replace('\r', '\n');
        var digest = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(normalized)));
        return Guides.Value.TryGetValue(digest, out var text) && !string.IsNullOrWhiteSpace(text) ? text : null;
    }
}
