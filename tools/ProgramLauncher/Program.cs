using System.Reflection;
using System.Diagnostics;
using System.Security.Principal;
using System.Security.Cryptography;
using System.Runtime.InteropServices;
using System.Text.Json;
using IMao_WinUI.Core.Updates;

internal static class EntryPoint
{
    static async Task<int> Main(string[] args)
    {
        ProgramLauncher? launcher = null;
        var migrate = args is ["--migrate-launcher"];
        var manager = args is ["--manage"];
        var root = ProgramUpdateStore.FindInstallRoot(AppContext.BaseDirectory);
        if (string.Equals(Path.GetFileName(Environment.ProcessPath), "IMao.exe", StringComparison.OrdinalIgnoreCase))
            root = Path.Combine(AppContext.BaseDirectory, "App");
        try
        {
            UiLanguage.Initialize(false, message => Log(root, message));
            using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("trusted-keys.json")!;
            var keys = (await JsonSerializer.DeserializeAsync<TrustedUpdateKeys>(stream, UpdateJson.Options))!.Keys;
            if (keys.Count == 0 || keys.Any(k => k.TestOnly)) throw new InvalidDataException(UiLanguage.English ? "The launcher requires embedded production release keys." : "启动器必须内置正式发布公钥。");
            if (args.SequenceEqual(new[] { "--self-check" })) return 0;
            if (args.Length != 0 && !migrate && !manager) throw new ArgumentException(UiLanguage.English ? "The launcher cannot accept installation paths, external keys or commands." : "启动器不接受安装路径、外部公钥或执行命令参数。");
            if (OperatingSystem.IsWindows() && !new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
            {
                if (migrate || manager) throw new InvalidOperationException(UiLanguage.English ? "An internal launcher handoff cannot request elevation." : "启动器交接时不能申请管理员权限。");
                using var elevated = Process.Start(new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = true, Verb = "runas", WorkingDirectory = AppContext.BaseDirectory });
                return elevated is null ? 1 : 0;
            }
            var store = new ProgramUpdateStore(root, keys, ReadRunningVersion(root));
            if (migrate || manager)
            {
                var id = LauncherMigration.ActiveVersion(store, AppContext.BaseDirectory, allowTrial: migrate);
                using var image = await LauncherMigration.OpenVerifiedAsync(store, id, default);
                if (!image.Name.Equals(Environment.ProcessPath, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException(UiLanguage.English ? "The launcher differs from the signed update." : "启动器与签名更新不符。");
                if (migrate)
                {
                    using var parent = LauncherMigration.LegacyParent(store);
                    if (!await LauncherMigration.WaitForHandoffAsync(parent)) return 0;
                    try
                    {
                        await LauncherMigration.PromoteAsync(store, id);
                        Log(root, $"migration-confirmed version={id}");
                    }
                    catch (Exception error)
                    {
                        // A locked old shortcut must not strand a user whose UI already closed.
                        // This verified helper can own the session and retry migration on the next launch.
                        Log(root, $"migration-deferred version={id} {error}");
                    }
                }
            }
            else
            {
                var current = store.ReadState().Current;
                var parked = FindWindow("IMao.CoreHost.Background", store.AppDirectory(current));
                if (parked != 0 && PostMessage(parked, 0x8001, 0, 0)) return 0;
                if (current.Length > 0 && await TryDelegateAsync(store, current)) return 0;
            }
            launcher = new ProgramLauncher(store);
            await launcher.RunAsync();
            return 0;
        }
        catch (Exception error)
        {
            Log(root, "launcher-error " + error);
            if (migrate && launcher == null) return 1;
            // This dialog is the only artefact a player can send back, so it carries what a diagnosis needs:
            // why the child died, and where the log holding the rest of it lives. On 2026-10-12 a player
            // reported exactly this dialog for every version he tried, and the exit code behind it - the one
            // fact that identified the cause - was recoverable only by hand on his machine.
            var detail = launcher is null || launcher.LastFailure.Length == 0 ? "" : Environment.NewLine + launcher.LastFailure;
            var logLabel = UiLanguage.English ? "Diagnostic log " : "诊断日志：";
            MessageBox(IntPtr.Zero, $"{error.Message}{detail}{Environment.NewLine}{Environment.NewLine}{logLabel}{Path.Combine(root, "ProgramUpdates", "launcher.log")}",
                UiLanguage.English ? "IMao startup and updates" : "IMao 程序启动与更新", 0x10);
            return 1;
        }
    }

    // The launcher only starts installed versions and never prepares an update. The running version is
    // still reported so that a future prepare can never re-sync the sequence record from an older
    // catalog; an unreadable descriptor keeps the strict rule instead of blocking startup.
    static string ReadRunningVersion(string root)
    {
        try
        {
            var path = Path.Combine(root, "build-info.json");
            return File.Exists(path)
                ? JsonSerializer.Deserialize<BuildInfo>(File.ReadAllText(path), UpdateJson.Options)?.AppVersion ?? ""
                : "";
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException) { return ""; }
    }

    // Only the last healthy release may supply the next manager. It still uses the same stable
    // install root, lifetime lock, rollback state and protocol as a fresh manual installation.
    static async Task<bool> TryDelegateAsync(ProgramUpdateStore store, string current)
    {
        try
        {
            using var image = await LauncherMigration.OpenVerifiedAsync(store, current, default);
            var version = FileVersionInfo.GetVersionInfo(image.Name);
            // Releases predating the independent launcher version were stamped 2026.x.
            if (version.FileMajorPart != 1 || version.FileMinorPart < 1) return false;
            // Identical managers need no extra process or second full-tree verification.
            // A different manager must also have a clean directory before loading any DLLs.
            using var entry = File.OpenRead(Environment.ProcessPath!);
            if (entry.Length == image.Length)
            {
                var selfHash = await SHA256.HashDataAsync(entry);
                var installedHash = await SHA256.HashDataAsync(image);
                if (CryptographicOperations.FixedTimeEquals(selfHash, installedHash)) return false;
            }
            await store.ValidateInstalledAsync(current);
            using var next = Process.Start(new ProcessStartInfo(image.Name, "--manage")
                { UseShellExecute = false, WorkingDirectory = store.AppDirectory(current) });
            return next != null;
        }
        catch (Exception error)
        {
            // The bootstrap still performs BeginLaunchAsync and its normal recovery if an
            // installed manager is damaged or has disappeared.
            Log(store.InstallRoot, "manager-fallback " + error);
            return false;
        }
    }

    static void Log(string root, string message)
    {
        try
        {
            var path = Path.Combine(root, "ProgramUpdates", "launcher.log");
            UpdateStorage.RejectLink(path);
            File.AppendAllText(path, $"{DateTimeOffset.UtcNow:O} {message}{Environment.NewLine}");
        }
        catch (Exception error) { Trace.WriteLine(error); }
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern nint FindWindow(string name, string title);
    [DllImport("user32.dll")]
    private static extern bool PostMessage(nint window, uint message, nuint w, nint l);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int MessageBox(IntPtr window, string text, string caption, uint type);
}
