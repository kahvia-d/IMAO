#nullable enable
using IMao_WinUI.Core.Helpers;
using System.Globalization;

namespace IMao_WinUI.Core.Updates;

// Read before the first XAML resource lookup. Children resume the same language even if
// a new preference was written while the current CoreHost was parked.
public static class UiLanguage
{
    // Applying a preference replaces CurrentUICulture for this process.
    private static readonly string SystemCulture = CultureInfo.CurrentUICulture.Name;
    public const string SessionVariable = "IMAO_UI_LANGUAGE";
    public static string PreferencePath => Path.Combine(Environment.GetFolderPath(
        Environment.SpecialFolder.LocalApplicationData), "IMao-WinUI", "language.txt");
    public static string Preference { get; private set; } = "system";
    public static string Session { get; private set; } = "";
    public static bool English => Session == "en-US";
    public static string Resolve(string preference) => Resolve(preference, SystemCulture);
    public static bool RequiresRestart(string preference) => Resolve(preference) != Session;

    public static string Resolve(string preference, string system) =>
        preference is "zh-CN" or "en-US" ? preference :
        system.Equals("zh", StringComparison.OrdinalIgnoreCase) || system.StartsWith("zh-", StringComparison.OrdinalIgnoreCase)
            ? "zh-CN" : "en-US";

    public static string Read(string path, Action<string>? diagnostic = null)
    {
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);
            if (stream.Length <= 32)
            {
                using var reader = new StreamReader(stream);
                var value = reader.ReadToEnd().Trim();
                if (value is "system" or "en-US" or "zh-CN") return value;
            }
            diagnostic?.Invoke("language-invalid-preference");
        }
        catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException) { }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        { diagnostic?.Invoke("language-read-failed " + e.GetType().Name); }
        return "system";
    }

    public static void Save(string preference, string path)
    {
        if (preference is not ("system" or "en-US" or "zh-CN")) throw new ArgumentOutOfRangeException(nameof(preference));
        AtomicFile.WriteAllText(path, preference);
        Preference = preference;
    }

    public static void Initialize(bool resume, Action<string> diagnostic) =>
        Initialize(resume, diagnostic, PreferencePath);

    public static void Initialize(bool resume, Action<string> diagnostic, string preferencePath)
    {
        Preference = Read(preferencePath, diagnostic);
        var inherited = resume ? Environment.GetEnvironmentVariable(SessionVariable) : null;
        Apply(inherited is "en-US" or "zh-CN" ? inherited : Resolve(Preference));
    }

    public static void Apply(string language)
    {
        if (language is not ("zh-CN" or "en-US")) throw new ArgumentOutOfRangeException(nameof(language));
        Session = language;
        CultureInfo.CurrentUICulture = CultureInfo.DefaultThreadCurrentUICulture = CultureInfo.GetCultureInfo(language);
        Environment.SetEnvironmentVariable(SessionVariable, language);
    }
}
