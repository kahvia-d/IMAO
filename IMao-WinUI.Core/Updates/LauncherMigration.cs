#nullable enable
using System.Diagnostics;
using System.Text.Json;

namespace IMao_WinUI.Core.Updates;

/// <summary>One-time handoff from a protocol-1 launcher without shared session leases.</summary>
public sealed class LauncherMigration : IDisposable
{
    internal const string Executable = "IMao-Launcher.exe";
    private const string Receipt = "launcher-build-info.json";
    private readonly Process worker;
    private LauncherMigration(Process worker) => this.worker = worker;

    public static async Task<LauncherMigration?> PrepareAsync(string appDirectory, CancellationToken ct)
    {
        if (!ProgramLaunchSession.IsManaged || !string.IsNullOrEmpty(Environment.GetEnvironmentVariable("IMAO_LAUNCH_SESSION_LEASE")))
            return null;
        var root = ProgramUpdateStore.FindInstallRoot(appDirectory);
        if (Path.TrimEndingDirectorySeparator(appDirectory).Equals(root, StringComparison.OrdinalIgnoreCase)) return null;
        using var stream = typeof(LauncherMigration).Assembly.GetManifestResourceStream("trusted-keys.json")
            ?? throw new InvalidDataException("Missing embedded launcher trust registry.");
        var registry = await JsonSerializer.DeserializeAsync<TrustedUpdateKeys>(stream, UpdateJson.Options, ct);
        var store = new ProgramUpdateStore(root, registry!.Keys, "");
        var id = ActiveVersion(store, appDirectory, allowTrial: true);
        using var parent = LegacyParent(store);
        using var image = await OpenVerifiedAsync(store, id, ct);
        // Create the helper BEFORE the UI joins the legacy kill-on-close job. Do not enable
        // breakaway in that job: the UI, core and all their descendants still need its protection.
        return StartWorker(new ProcessStartInfo(image.Name, "--migrate-launcher") { WorkingDirectory = appDirectory });
    }

    internal static string ActiveVersion(ProgramUpdateStore store, string directory, bool allowTrial)
    {
        var state = store.ReadState();
        var id = allowTrial ? state.Trial ?? state.Current : state.Current;
        if (id.Length == 0 || !Path.TrimEndingDirectorySeparator(Path.GetFullPath(directory))
            .Equals(store.AppDirectory(id), StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Launcher is outside the active signed application directory.");
        return id;
    }

    internal static Process LegacyParent(ProgramUpdateStore store)
    {
        if (!int.TryParse(Environment.GetEnvironmentVariable("IMAO_LAUNCH_PARENT"), out var pid) ||
            !long.TryParse(Environment.GetEnvironmentVariable("IMAO_LAUNCH_PARENT_START"), out var ticks) ||
            !string.IsNullOrEmpty(Environment.GetEnvironmentVariable("IMAO_LAUNCH_SESSION_LEASE")))
            throw new InvalidOperationException("Missing legacy launcher identity.");
        var parent = Process.GetProcessById(pid);
        try
        {
            if (parent.StartTime.ToUniversalTime().Ticks != ticks ||
                !string.Equals(parent.MainModule?.FileName, Path.Combine(store.InstallRoot, Executable), StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("Legacy launcher identity differs.");
            return parent;
        }
        catch { parent.Dispose(); throw; }
    }

    // Keep the executable pinned against writes and replacement from validation through Process.Start.
    internal static async Task<FileStream> OpenVerifiedAsync(ProgramUpdateStore store, string id, CancellationToken ct)
    {
        var release = await store.ReadSignedReleaseAsync(id, ct);
        var file = release.Package!.Files.Single(f => f.Path == Executable);
        var path = Path.Combine(store.AppDirectory(id), Executable);
        UpdateStorage.RejectLink(path);
        var pinned = File.OpenRead(path);
        try
        {
            await UpdateStorage.VerifyFileAsync(path, file, ct);
            return pinned;
        }
        catch { pinned.Dispose(); throw; }
    }

    internal static LauncherMigration StartWorker(ProcessStartInfo start)
    {
        start.UseShellExecute = false;
        start.CreateNoWindow = true;
        start.RedirectStandardInput = start.RedirectStandardOutput = start.RedirectStandardError = true;
        return new LauncherMigration(Process.Start(start) ?? throw new IOException("Could not start launcher migration."));
    }

    public async Task WaitForReadyAsync(CancellationToken ct)
    {
        if (await worker.StandardOutput.ReadLineAsync(ct).AsTask().WaitAsync(TimeSpan.FromSeconds(15), ct) != "ready" || worker.HasExited)
            throw new IOException("Launcher migration helper did not acknowledge readiness.");
    }

    public void RequestRestart()
    {
        worker.StandardInput.WriteLine("restart");
        worker.StandardInput.Flush();
    }

    public void Dispose()
    {
        worker.StandardInput.Dispose();
        worker.Dispose();
    }

    internal static async Task<bool> WaitForHandoffAsync(Process parent)
    {
        // GetProcessById alone does not keep the process object alive. Retain its
        // handle before signalling readiness so even a fast exit leaves a readable exit code.
        _ = parent.Handle;
        Console.WriteLine("ready");
        Console.Out.Flush();
        // EOF means startup failed, the user closed the UI, or shutdown did not finish.
        // None of those are permission to restart it.
        if (Console.ReadLine() != "restart") return false;
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(60));
        await parent.WaitForExitAsync(deadline.Token);
        return parent.ExitCode == 0;
    }

    internal static async Task PromoteAsync(ProgramUpdateStore store, string id)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromMinutes(2));
        var ct = timeout.Token;
        UpdateStorage.RejectLink(store.Root);
        using var lifetime = File.Open(Path.Combine(store.Root, "launcher.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        using var running = File.Open(Path.Combine(store.Root, "running.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        await using var gate = await UpdateStorage.LockAsync(store.Root, ct);
        var state = store.ReadState();
        if (id.Length == 0 || state.Current != id || state.Trial != null || state.Pending != null || state.Restart)
            throw new InvalidOperationException("Launcher handoff no longer matches the confirmed version.");
        var release = (await store.ValidateInstalledAsync(id, ct))!;
        var files = release.Package!.Files;
        var image = files.Single(f => f.Path == Executable);
        var receipt = files.Single(f => f.Path == Receipt);
        var target = Path.Combine(store.InstallRoot, Executable);
        var metadata = Path.Combine(store.InstallRoot, Receipt);
        var backup = Path.Combine(store.Root, Executable + ".previous");
        var oldMetadata = Path.Combine(store.Root, Receipt + ".previous");
        foreach (var path in new[] { target, metadata, backup, oldMetadata }) UpdateStorage.RejectLink(path);
        var temp = Path.Combine(store.Root, "launcher-" + Guid.NewGuid().ToString("N"));
        var stagedImage = temp + ".exe";
        var stagedMetadata = temp + ".json";
        try
        {
            File.Copy(Path.Combine(store.AppDirectory(id), Executable), stagedImage);
            File.Copy(Path.Combine(store.AppDirectory(id), Receipt), stagedMetadata);
            await UpdateStorage.VerifyFileAsync(stagedImage, image, ct);
            await UpdateStorage.VerifyFileAsync(stagedMetadata, receipt, ct);
            using var doc = JsonDocument.Parse(await File.ReadAllBytesAsync(stagedMetadata, ct));
            if (!string.Equals(doc.RootElement.GetProperty("launcherSha256").GetString(), image.Sha256, StringComparison.OrdinalIgnoreCase) ||
                doc.RootElement.GetProperty("appVersion").GetString() != release.Version ||
                doc.RootElement.GetProperty("sourceCommit").GetString() != release.Package.SourceCommit)
                throw new InvalidDataException("Launcher receipt differs from its signed release.");
            // Never truncate the old shortcut target. Replace the executable atomically, last.
            var hadMetadata = File.Exists(metadata);
            if (hadMetadata) await UpdateStorage.RenameAsync(() => File.Replace(stagedMetadata, metadata, oldMetadata), ct);
            else File.Move(stagedMetadata, metadata);
            try { await UpdateStorage.RenameAsync(() => File.Replace(stagedImage, target, backup), ct); }
            catch
            {
                if (hadMetadata) await UpdateStorage.RenameAsync(() => File.Move(oldMetadata, metadata, true), CancellationToken.None);
                else File.Delete(metadata);
                throw;
            }
        }
        finally { File.Delete(stagedImage); File.Delete(stagedMetadata); }
    }
}
