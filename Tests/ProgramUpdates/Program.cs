using System.Diagnostics;
using System.IO.Compression;
using System.Net;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Microsoft.Win32.SafeHandles;
using IMao_WinUI.Core.Updates;

// Shared by the child fixture and the test that reads the launcher log, so the two cannot drift.
const string stderrMarker = "fixture-child-stderr-tail";

if (args.FirstOrDefault() == "benchmark-verification")
{
    await VerificationTests.Benchmark(args[1]);
    return 0;
}

if (args.FirstOrDefault() == "worker")
{
    File.WriteAllText(args[1], Environment.ProcessId.ToString());
    await Task.Delay(Timeout.Infinite);
    return 0;
}
if (args.FirstOrDefault() == "handoff-parent")
{
    Console.ReadLine();
    return int.Parse(args[1]);
}
if (args.FirstOrDefault() == "handoff-observer")
{
    using var parent = Process.GetProcessById(int.Parse(args[1]));
    Console.WriteLine(await LauncherMigration.WaitForHandoffAsync(parent) ? "restart" : "stop");
    return 0;
}
if (args.FirstOrDefault() == "migration-worker")
{
    var keys = JsonSerializer.Deserialize<TrustedUpdateKeys>(File.ReadAllText(args[2]), UpdateJson.Options)!;
    var store = new ProgramUpdateStore(args[1], keys.Keys, "", true);
    using var parent = Process.GetProcessById(int.Parse(Environment.GetEnvironmentVariable("IMAO_LAUNCH_PARENT")!));
    if (await LauncherMigration.WaitForHandoffAsync(parent))
    {
        await LauncherMigration.PromoteAsync(store, args[3]);
        File.WriteAllText(Path.Combine(args[1], "migrated"), "ok");
    }
    else File.WriteAllText(Path.Combine(args[1], "cancelled"), "ok");
    return 0;
}
if (args.FirstOrDefault() == "launcher")
{
    var registry = JsonSerializer.Deserialize<TrustedUpdateKeys>(File.ReadAllText(args[2]), UpdateJson.Options)!;
    var launcherDescriptor = Path.Combine(args[1], "build-info.json");
    var launcherVersion = File.Exists(launcherDescriptor)
        ? JsonSerializer.Deserialize<BuildInfo>(File.ReadAllText(launcherDescriptor), UpdateJson.Options)!.AppVersion : "";
    var store = new ProgramUpdateStore(args[1], registry.Keys, launcherVersion, true, (_, _) => Task.CompletedTask);
    await new ProgramLauncher(store, path =>
    {
        var start = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true };
        foreach (var value in new[] { typeof(Program).Assembly.Location, "child", path, args[3], args[2] }) start.ArgumentList.Add(value);
        return start;
    }).RunAsync();
    return 0;
}
if (args.FirstOrDefault() == "resumed-shell")
{
    using var lease = ProgramLauncher.AcquireChildLease(args[1]);
    if (args.ElementAtOrDefault(2) == "language-handoff")
    {
        UiLanguage.Initialize(true, message => throw new Exception(message), Path.Combine(args[1], "language.txt"));
        File.AppendAllText(Path.Combine(args[1], "languages.log"), $"resume {UiLanguage.Session} {UiLanguage.Preference}\n");
    }
    File.WriteAllText(Path.Combine(args[1], "resumed.pid"), Environment.ProcessId.ToString());
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(15));
    while (!File.Exists(Path.Combine(args[1], "exit-resumed"))) await Task.Delay(50, deadline.Token);
    return 0;
}
if (args.FirstOrDefault() == "child")
{
    var directory = args[1]; var mode = args[2];
    using var migration = mode.StartsWith("legacy-") ? LauncherMigration.StartWorker(new ProcessStartInfo(Environment.ProcessPath!)
    {
        ArgumentList = { typeof(Program).Assembly.Location, "migration-worker", ProgramUpdateStore.FindInstallRoot(directory), args[3], Directory.GetParent(directory)!.Name }
    }) : null;
    File.AppendAllText(Path.Combine(ProgramUpdateStore.FindInstallRoot(directory), "child-trace.log"), "Child started: " + mode + "\n");
    using var lease = ProgramLauncher.AcquireChildLease(ProgramUpdateStore.FindInstallRoot(directory));
    if (mode == "crash") return 17;
    if (mode == "crash-stderr")
    {
        // What a real child does when the runtime or the XAML stack refuses to start: it explains itself on
        // standard error and exits, which for a windowed process is the only place that explanation exists.
        Console.Error.WriteLine(stderrMarker + ": the apphost would explain itself here");
        Console.Error.Flush();
        return 17;
    }
    if (mode == "hang") { await Task.Delay(TimeSpan.FromMinutes(2)); return 0; }
    var build = JsonSerializer.Deserialize<BuildInfo>(File.ReadAllText(Path.Combine(directory, "build-info.json")), UpdateJson.Options)!;
    await ProgramLaunchSession.ReportHealthyAsync(mode == "wrong-version" ? "2000.1.1.1" : build.AppVersion, "fixture-snapshot");
    if (migration != null)
    {
        await migration.WaitForReadyAsync(default);
        if (mode == "legacy-handoff") migration.RequestRestart();
    }
    if (mode is "language-handoff" or "language-restart")
    {
        var root = ProgramUpdateStore.FindInstallRoot(directory);
        var preference = Path.Combine(root, "language.txt");
        UiLanguage.Initialize(false, message => throw new Exception(message), preference);
        File.AppendAllText(Path.Combine(root, "languages.log"), $"start {UiLanguage.Session}\n");
        if (mode == "language-handoff") UiLanguage.Save("en-US", preference);
    }
    if (mode is "handoff" or "language-handoff")
    {
        var root = ProgramUpdateStore.FindInstallRoot(directory);
        if (Environment.GetEnvironmentVariable("IMAO_LAUNCH_SESSION_LEASE") != Path.Combine(root, "ProgramUpdates", "running.lock")) return 25;
        var next = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true };
        foreach (var value in new[] { typeof(Program).Assembly.Location, "resumed-shell", root }) next.ArgumentList.Add(value);
        if (mode == "language-handoff") next.ArgumentList.Add(mode);
        using var child = Process.Start(next)!;
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(10));
        while (!File.Exists(Path.Combine(root, "resumed.pid"))) await Task.Delay(50, deadline.Token);
        File.WriteAllText(Path.Combine(root, "first.pid"), Environment.ProcessId.ToString());
    }
    if (mode == "hold")
    {
        var root = ProgramUpdateStore.FindInstallRoot(directory);
        var worker = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true };
        foreach (var value in new[] { typeof(Program).Assembly.Location, "worker", Path.Combine(root, "worker.pid") }) worker.ArgumentList.Add(value);
        using var process = Process.Start(worker)!;
        File.WriteAllText(Path.Combine(root, "child.pid"), Environment.ProcessId.ToString());
        while (!File.Exists(Path.Combine(root, "exit-child"))) await Task.Delay(50);
    }
    await Task.Delay(200);
    return 0;
}
if (args.FirstOrDefault() == "real-mirror")
{
    // Opt-in check against the live MirrorChyan service, which needs a CDK and is therefore never part of the
    // ordinary suite:
    //   ProgramUpdates real-mirror <cdk> <fromVersion> <envelope.json> <trusted-keys.json> <workdir> [download]
    // The CDK is an argument and is never echoed. It is a credential, and an integration that could only be
    // exercised by storing one in the repository would not be exercised at all.
    var mirrorCdk = args[1];
    var fromVersion = args[2];
    var realEnvelope = File.ReadAllBytes(Path.GetFullPath(args[3]));
    var mirrorKeys = JsonSerializer.Deserialize<TrustedUpdateKeys>(File.ReadAllText(Path.GetFullPath(args[4])), UpdateJson.Options)!;
    var mirrorWork = Path.GetFullPath(args[5]); Directory.CreateDirectory(mirrorWork);
    var mirrorDownload = args.Length > 6 && args[6] == "download";

    var mirrorCatalog = UpdateSignature.Verify(realEnvelope, mirrorKeys.Keys);
    var mirrorRelease = mirrorCatalog.App;
    var mirrorPackage = mirrorRelease.Package ?? throw new Exception("the signed catalog has no program package");
    var mirrorSnapshots = new ResourceSnapshotService(Path.Combine(mirrorWork, "snapshots"),
        new ResourceSnapshot { SnapshotId = "mirror-check", BaselineId = mirrorPackage.BaselineId, BaselineRoot = mirrorWork, MapDataRoot = mirrorWork, Bundled = true },
        fromVersion, (_, _) => Task.CompletedTask);
    await mirrorSnapshots.InitializeAsync();
    using var mirrorUpdater = new UpdateService(new BuildInfo { AppVersion = fromVersion, BaselineId = mirrorPackage.BaselineId },
        mirrorKeys.Keys, mirrorSnapshots, cdkProvider: () => mirrorCdk);
    Console.WriteLine($"real-mirror: asking for {mirrorRelease.Version} as a client running {fromVersion}");
    var mirrorPlan = await mirrorUpdater.ResolveMirrorChyanPackageAsync(mirrorRelease);
    if (mirrorPlan is null)
    {
        Console.WriteLine("real-mirror: no usable package (no CDK, a CDK error, a version mismatch, or unreachable)");
        return 2;
    }
    Console.WriteLine($"real-mirror: version={mirrorPlan.Version} update_type={mirrorPlan.UpdateType} whole={mirrorPlan.IsWholePackage} " +
        $"size={mirrorPlan.Size} urlHost={new Uri(mirrorPlan.Url).Host}");
    Assert(mirrorPlan.Version == mirrorRelease.Version, "a plan is only ever offered for the release the signed catalog described");
    if (!mirrorDownload)
    {
        Console.WriteLine("real-mirror: pass 'download' to also fetch it and check the supplied tree against the catalog");
        return 0;
    }
    // The whole path, end to end: the real redirect, the real archive, and the same directory check a real
    // installation has to pass before anything is allowed to run.
    var mirrorApp = Path.Combine(mirrorWork, "app");
    if (Directory.Exists(mirrorApp)) Directory.Delete(mirrorApp, true);
    Directory.CreateDirectory(mirrorApp);
    var supplied = await new MirrorChyanProgramSource(mirrorPlan, mirrorUpdater.FetchMirrorAsync, Path.Combine(mirrorWork, "scratch"))
        .SupplyAsync(mirrorPackage, mirrorApp, default);
    Console.WriteLine($"real-mirror: the package supplied {supplied.Count} of {mirrorPackage.Files.Count} files");
    if (supplied.Count == 0) { Console.WriteLine("real-mirror: nothing was usable; the shards would have done the work"); return 3; }
    var declaredPaths = mirrorPackage.Files.Select(f => f.Path).ToHashSet(StringComparer.OrdinalIgnoreCase);
    Assert(supplied.All(declaredPaths.Contains), "only paths the signed catalog declares are ever taken out of the archive");
    if (mirrorPlan.IsWholePackage)
    {
        await ProgramPackageValidation.VerifyDirectoryAsync(mirrorApp, mirrorRelease);
        Console.WriteLine("real-mirror: a whole package supplied the entire tree, and it satisfies the signed catalog exactly");
    }
    else
    {
        // An incremental package is a subset by definition: the rest comes from the shards, and the assembled
        // directory is only complete after that. What this run does show is the part that matters for reading a
        // foreign archive at all - every file it supplied was checked against the signed record as it landed.
        Assert(supplied.Count < mirrorPackage.Files.Count, "an incremental package is a subset of the tree");
        Console.WriteLine("real-mirror: the incremental subset is signed-record clean; the shards would supply the remainder");
    }
    return 0;
}
if (args.FirstOrDefault() == "real-program")
{
    // Opt-in end-to-end check against a real prepared release: the client fetches the real shard set and
    // assembles it, and a machine that already holds those bytes must download nothing at all.
    var preparedRoot = Path.GetFullPath(args[1]);
    var registry = JsonSerializer.Deserialize<TrustedUpdateKeys>(File.ReadAllText(args[2]), UpdateJson.Options)!;
    var work = Path.GetFullPath(args[3]); Directory.CreateDirectory(work);
    var realEnvelope = File.ReadAllBytes(Path.Combine(preparedRoot, "update.json"));
    var realCatalog = UpdateSignature.Verify(realEnvelope, registry.Keys, true);
    var realPackage = realCatalog.App.Package ?? throw new Exception("the prepared release has no program package");
    async Task<(ProgramUpdateStore Store, List<string> Requested)> Run(string name, bool populateFromReassembly)
    {
        var root = Path.Combine(work, name); Directory.CreateDirectory(root);
        if (populateFromReassembly)
        {
            var source = Path.Combine(preparedRoot, "program-reassembly");
            foreach (var file in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
            {
                var destination = Path.Combine(root, Path.GetRelativePath(source, file));
                Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
                File.Copy(file, destination);
            }
        }
        var store = new ProgramUpdateStore(root, registry.Keys, "", true, (_, _) => Task.CompletedTask);
        var requested = new List<string>();
        var watch = Stopwatch.StartNew();
        await store.PrepareAsync(realEnvelope, async (item, output, ct) =>
        {
            requested.Add(item.Name);
            // Archived under the published asset name, which the signed URL always ends with.
            await using var input = File.OpenRead(Path.Combine(preparedRoot, "program", Path.GetFileName(new Uri(item.Url).AbsolutePath)));
            await input.CopyToAsync(output, ct);
        });
        Console.WriteLine($"{name}: prepared in {watch.Elapsed.TotalSeconds:N1}s, fetched {requested.Count} archive(s), pending={store.ReadState().Pending}");
        var launch = await store.BeginLaunchAsync();
        await store.ConfirmHealthyAsync(launch.Id);
        Console.WriteLine($"{name}: verified and committed {store.ReadState().Current}");
        return (store, requested);
    }
    var (fresh, freshFetched) = await Run("install-fresh", false);
    if (freshFetched.Count != realPackage.Shards.Count) throw new Exception($"a fresh installation must fetch all {realPackage.Shards.Count} shards, fetched {freshFetched.Count}");
    if (fresh.ReadState().Current.Length == 0) throw new Exception("the fresh installation did not commit");
    var (reused, reusedFetched) = await Run("install-reuse", true);
    if (reusedFetched.Count != 0) throw new Exception("an installation that already holds every byte must download nothing: " + string.Join(",", reusedFetched));
    Console.WriteLine($"real program release: {realPackage.Shards.Count} shards fetched once, {realPackage.Files.Count} files reused with zero downloads.");
    return 0;
}
if (args.FirstOrDefault() == "live-program")
{
    // Opt-in check against the live channel: an installation that already runs the previous release must
    // fetch only the shards whose files differ, straight from the published URLs, and still end up with a
    // tree that passes the same verifier every installed program is checked by.
    var scratch = Path.GetFullPath(args[1]);
    var liveKeys = JsonSerializer.Deserialize<TrustedUpdateKeys>(File.ReadAllText(args[2]), UpdateJson.Options)!;
    using var liveHttp = new HttpClient();
    var liveEnvelope = await liveHttp.GetByteArrayAsync("https://raw.githubusercontent.com/kahvia-d/IMAO/main/updates/stable.json").ConfigureAwait(false);
    var liveCatalog = UpdateSignature.Verify(liveEnvelope, liveKeys.Keys); // production keys, no test fallback
    var livePackage = liveCatalog.App.Package ?? throw new Exception("the live catalog has no program package");
    var liveStore = new ProgramUpdateStore(scratch, liveKeys.Keys, "", false, (_, _) => Task.CompletedTask);
    var fetched = new List<(string Name, long Size)>();
    var liveWatch = Stopwatch.StartNew();
    await liveStore.PrepareAsync(liveEnvelope, async (item, output, ct) =>
    {
        fetched.Add((item.Name, item.Size));
        Console.WriteLine($"  fetching {item.Name} ({item.Size / (1024.0 * 1024.0):N2} MB)");
        using var response = await liveHttp.GetAsync(item.Url, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
        response.EnsureSuccessStatusCode();
        await using var input = await response.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
        await input.CopyToAsync(output, ct).ConfigureAwait(false);
    }).ConfigureAwait(false);
    var liveLaunch = await liveStore.BeginLaunchAsync().ConfigureAwait(false);
    await liveStore.ConfirmHealthyAsync(liveLaunch.Id).ConfigureAwait(false);
    Console.WriteLine($"live {liveCatalog.App.Version}: {livePackage.Shards.Count} shards published, fetched {fetched.Count} " +
        $"({fetched.Sum(f => f.Size) / (1024.0 * 1024.0):N2} MB) in {liveWatch.Elapsed.TotalSeconds:N1}s, committed {liveStore.ReadState().Current}");
    return 0;
}
var output = Path.GetFullPath(args[0]); Directory.CreateDirectory(output);
await VerificationTests.Run(output);
var passed = new List<string>();
async Task Test(string name, Func<Task> action) { await action(); passed.Add(name); Console.WriteLine("PASS " + name); }
void Assert(bool value, string reason = "assertion") { if (!value) throw new Exception(reason); }
async Task Reject(Func<Task> action) { try { await action(); } catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException or OperationCanceledException) { return; } throw new Exception("Expected rejection"); }
/// <summary>The exception an action threw, for the cases where <see cref="Reject"/> is too narrow to be useful.</summary>
async Task<Exception?> Capture(Func<Task> action) { try { await action(); } catch (Exception e) { return e; } return null; }
using var signing = ECDsa.Create(ECCurve.NamedCurves.nistP256);
var key = new TrustedUpdateKey { KeyId = "isolated-test", TestOnly = true, PublicKey = Convert.ToBase64String(signing.ExportSubjectPublicKeyInfo()) };
byte[] Sign(UpdateCatalog catalog)
{
    var payload = JsonSerializer.SerializeToUtf8Bytes(catalog, UpdateJson.Options);
    return JsonSerializer.SerializeToUtf8Bytes(new SignedUpdateEnvelope { KeyId = key.KeyId, Payload = Convert.ToBase64String(payload), Signature = Convert.ToBase64String(signing.SignData(payload, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation)) }, UpdateJson.Options);
}
var build1 = new BuildInfo { AppVersion = "2026.9.9.4", SourceCommit = new string('a', 40), BaselineId = "baseline-1" };
var build2 = build1 with { AppVersion = "2026.9.9.5", SourceCommit = new string('b', 40) };
var fixture = Path.Combine(output, "payload"); Directory.CreateDirectory(fixture);
foreach (var file in ProgramPackageValidation.RequiredFiles)
{
    var path = Path.Combine(fixture, file); Directory.CreateDirectory(Path.GetDirectoryName(path)!);
    File.WriteAllText(path, file == "build-info.json" ? JsonSerializer.Serialize(build2, UpdateJson.Options) : "fixture:" + file);
}
var archive = Path.Combine(output, "program.zip"); ZipFile.CreateFromDirectory(fixture, archive);
var package = await ProgramPackageValidation.DescribeAsync(archive, build2, "https://github.com/kahvia-d/WWMAP-TOOLS/releases/download/v2026.9.9.5/program.zip");
var catalog = new UpdateCatalog { Sequence = 4, App = new ProgramRelease { Version = build2.AppVersion, Url = "https://github.com/kahvia-d/WWMAP-TOOLS/releases/tag/v2026.9.9.5", Package = package } };
var envelope = Sign(catalog);
var publicKeysPath = Path.Combine(output, "test-public-keys.json"); File.WriteAllText(publicKeysPath, JsonSerializer.Serialize(new TrustedUpdateKeys { Keys = [key] }, UpdateJson.Options));
int serial = 0;
ProgramUpdateStore Store(Func<string, CancellationToken, Task>? preflight = null, Func<long>? space = null)
{
    var root = Path.Combine(output, "install-" + ++serial); Directory.CreateDirectory(root);
    File.WriteAllText(Path.Combine(root, "build-info.json"), JsonSerializer.Serialize(build1, UpdateJson.Options));
    File.WriteAllText(Path.Combine(root, "user-sentinel.txt"), "preserve me");
    return new(root, [key], build1.AppVersion, true, preflight ?? ((_, _) => Task.CompletedTask), space);
}
async Task Download(ProgramDownloadTarget item, Stream output, CancellationToken ct) { await using var input = File.OpenRead(archive); await input.CopyToAsync(output, ct); }
ProcessStartInfo Child(string path, string mode = "healthy")
{
    var start = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true };
    start.ArgumentList.Add(typeof(Program).Assembly.Location); start.ArgumentList.Add("child"); start.ArgumentList.Add(path); start.ArgumentList.Add(mode);
    return start;
}
/// <summary>
/// Makes a directory junction, which is a reparse point and therefore the one link the update system refuses.
/// A symbolic link would do the same job but needs a privilege this suite does not assume; a junction does not.
/// </summary>
bool MakeJunction(string linkPath, string targetPath)
{
    var start = new ProcessStartInfo("cmd.exe") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (var argument in new[] { "/c", "mklink", "/J", linkPath, targetPath }) start.ArgumentList.Add(argument);
    using var process = Process.Start(start)!;
    process.WaitForExit();
    return process.ExitCode == 0 && Directory.Exists(linkPath);
}

await Test("legacy release-page catalogs remain valid", () => { UpdateSignature.ValidateCatalog(catalog with { App = catalog.App with { Package = null } }); return Task.CompletedTask; });
await Test("English update messages preserve activation and rollback behavior", async () =>
{
    var original = UiLanguage.English ? "en-US" : "zh-CN";
    try
    {
        UiLanguage.Apply("en-US");
        var store = Store();
        await store.PrepareAsync(envelope, Download);
        Assert(store.ReadState().Notice.Contains("restart", StringComparison.OrdinalIgnoreCase));
        var trial = await store.BeginLaunchAsync();
        UiLanguage.Apply("zh-CN"); // The installed protocol-1 launcher commits a Chinese notice.
        await store.ConfirmHealthyAsync(trial.Id);
        UiLanguage.Apply("en-US");
        Assert(store.ReadState().Notice.Contains("complete", StringComparison.OrdinalIgnoreCase));
        await store.QueueRollbackAsync();
        Assert(store.ReadState().Notice.Contains("rollback", StringComparison.OrdinalIgnoreCase));
        var error = await Capture(() => store.QueueRollbackAsync());
        Assert(error?.Message.Contains("rollback", StringComparison.OrdinalIgnoreCase) == true);
    }
    finally { UiLanguage.Apply(original); }
});
await Test("production verification rejects test-signed program", () => Reject(() => { UpdateSignature.Verify(envelope, [key]); return Task.CompletedTask; }));
await Test("program payload signature tampering rejected before network", async () =>
{
    var bad = JsonSerializer.Deserialize<SignedUpdateEnvelope>(envelope, UpdateJson.Options)! with { Payload = Convert.ToBase64String("{}"u8) };
    var store = Store(); int calls = 0;
    await Reject(() => store.PrepareAsync(JsonSerializer.SerializeToUtf8Bytes(bad, UpdateJson.Options), (_, _, _) => { calls++; return Task.CompletedTask; })); Assert(calls == 0 && store.ReadState().Pending is null);
});
await Test("staging is pending; whole program and user data remain unchanged", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    Assert(store.ReadState().Current == "" && store.ReadState().Pending is not null);
    Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "user-sentinel.txt")) == "preserve me");
    Assert(JsonSerializer.Deserialize<BuildInfo>(File.ReadAllText(Path.Combine(store.InstallRoot, "build-info.json")), UpdateJson.Options) == build1);
});
await Test("disk shortage rejected before download", async () =>
{
    int calls = 0; var store = Store(space: () => 0);
    await Reject(() => store.PrepareAsync(envelope, (_, _, _) => { calls++; return Task.CompletedTask; })); Assert(calls == 0 && store.ReadState().Pending is null);
});
await Test("cancelled stream does not activate and can be retried", async () =>
{
    var store = Store(); using var stop = new CancellationTokenSource();
    await Reject(() => store.PrepareAsync(envelope, async (_, stream, ct) => { await stream.WriteAsync(new byte[10], ct); stop.Cancel(); ct.ThrowIfCancellationRequested(); }, ct: stop.Token));
    Assert(store.ReadState().Pending is null); await store.PrepareAsync(envelope, Download); Assert(store.ReadState().Pending is not null);
});
await Test("truncated archive is rejected", async () =>
{
    var store = Store(); await Reject(() => store.PrepareAsync(envelope, (_, stream, ct) => stream.WriteAsync(new byte[10], ct).AsTask())); Assert(store.ReadState().Pending is null);
});
await Test("native preflight failure leaves prior program selected", async () =>
{
    var store = Store((_, _) => throw new InvalidDataException("injected native failure")); await Reject(() => store.PrepareAsync(envelope, Download)); Assert(store.ReadState().Current == "" && store.ReadState().Pending is null);
});
await Test("unsupported launcher protocol requires manual upgrade", async () =>
{
    var store = Store(); int calls = 0;
    await Reject(() => store.PrepareAsync(Sign(catalog with { App = catalog.App with { Package = package with { LauncherProtocol = 2 } } }), (_, _, _) => { calls++; return Task.CompletedTask; })); Assert(calls == 0);
});
await Test("old and equivocated sequence rejected", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await Reject(() => store.PrepareAsync(Sign(catalog with { Sequence = 3 }), Download));
    await Reject(() => store.PrepareAsync(Sign(catalog with { App = catalog.App with { Notes = "changed" } }), Download));
});
await Test("same program version cannot change hash even under a new sequence", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await Reject(() => store.PrepareAsync(Sign(catalog with { Sequence = 5, App = catalog.App with { Package = package with { Sha256 = new string('a', 64) } } }), Download));
});
await Test("duplicate file traversal ADS reserved and conflicting paths rejected", async () =>
{
    foreach (var path in new[] { "../evil.exe", "/evil.exe", "C:/evil.exe", "Assets\\evil.exe", "a:stream", "CON.exe", "trailing./a", "ProgramUpdates/state.json", "IMao-WinUI.exe", "Assets" })
    {
        var changed = package with { Files = [.. package.Files, new ResourceFile { Path = path, Size = 0, Sha256 = new string('b', 64) }] };
        await Reject(() => { ProgramPackageValidation.Validate(changed); return Task.CompletedTask; });
    }
});
await Test("map package policy still rejects executable files", () => Reject(() => { UpdateSignature.ValidateResourceFile(package.Files.First(f => f.Path.EndsWith(".exe"))); return Task.CompletedTask; }));
ProgramShard Shard(string id, int skip, int take) => new()
{
    Id = id,
    Url = $"https://github.com/kahvia-d/WWMAP-TOOLS/releases/download/v2026.9.9.5/program-{id}.zip",
    Size = 1024,
    Sha256 = new string('c', 64),
    Files = [.. package.Files.Skip(skip).Take(take).Select(f => f.Path)],
};
var sharded = package with { Shards = [Shard("ui", 0, 4), Shard("runtime", 4, package.Files.Count - 4)] };
await Test("shard partition of the signed program file list is accepted", () => { UpdateSignature.ValidateCatalog(catalog with { App = catalog.App with { Package = sharded } }); return Task.CompletedTask; });
await Test("shards are a complete partition of the program file list or they are refused", async () =>
{
    void Bad(ProgramPackage changed) => ProgramPackageValidation.Validate(changed);
    // Missing coverage, repeated shard id, one path in two shards, a path the file list never declared,
    // an empty shard, a foreign download host, an impossible size, a malformed hash, too many shards.
    await Reject(() => { Bad(package with { Shards = [Shard("ui", 0, 4)] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [Shard("ui", 0, 4), Shard("ui", 4, package.Files.Count - 4)] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [sharded.Shards[0] with { Files = [.. sharded.Shards[0].Files, sharded.Shards[1].Files[0]] }, sharded.Shards[1]] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [sharded.Shards[0] with { Files = [.. sharded.Shards[0].Files, "Assets/NotInManifest.json"] }, sharded.Shards[1]] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [sharded.Shards[0] with { Files = [] }, sharded.Shards[1]] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [sharded.Shards[0] with { Url = "https://example.com/program-ui.zip" }, sharded.Shards[1]] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [sharded.Shards[0] with { Size = 0 }, sharded.Shards[1]] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [sharded.Shards[0] with { Sha256 = "not-a-hash" }, sharded.Shards[1]] }); return Task.CompletedTask; });
    await Reject(() => { Bad(package with { Shards = [.. Enumerable.Range(0, 17).Select(i => Shard("s" + i, 0, 1))] }); return Task.CompletedTask; });
});
await Test("shard manifest survives the signed JSON round-trip", () =>
{
    var verified = UpdateSignature.Verify(Sign(catalog with { App = catalog.App with { Package = sharded } }), [key], true);
    Assert(verified.App.Package!.Shards.Count == 2 && verified.App.Package.Shards[1].Files.Count == package.Files.Count - 4);
    return Task.CompletedTask;
});
// A shard release is assembled from whichever shards this machine still has and downloads the rest. The
// fixture packs a small program tree into four shards with a deterministic packer.
string[] shardIds = ["ui", "core", "runtime", "assets-map-data"];
var shardBuild1 = new BuildInfo { AppVersion = "2026.9.10.1", SourceCommit = new string('c', 40), BaselineId = "baseline-1" };
var shardBuild2 = shardBuild1 with { AppVersion = "2026.9.10.2" };
var shardBuild3 = shardBuild1 with { AppVersion = "2026.9.10.3" };
string ShardOf(string path) => path switch
{
    "Assets/KuroMap/points.json" => "assets-map-data",
    "System.Private.CoreLib.dll" => "runtime",
    "IMao-CoreHost.exe" => "core",
    _ => "ui",
};
Dictionary<string, byte[]> ShardTree(BuildInfo build, string marker) => new(StringComparer.OrdinalIgnoreCase)
{
    ["IMao-WinUI.exe"] = Encoding.UTF8.GetBytes("ui:" + marker),
    ["IMao-WinUI.dll"] = Encoding.UTF8.GetBytes("ui-dll:" + marker),
    ["IMao-CoreHost.exe"] = Encoding.UTF8.GetBytes("core:" + marker),
    ["IMao-Launcher.exe"] = Encoding.UTF8.GetBytes("launcher:" + marker),
    ["build-info.json"] = JsonSerializer.SerializeToUtf8Bytes(build, UpdateJson.Options),
    ["Assets/Updates/bundled-snapshot.json"] = "{\"formatVersion\":1}"u8.ToArray(),
    ["Assets/Updates/trusted-keys.json"] = JsonSerializer.SerializeToUtf8Bytes(new TrustedUpdateKeys { Keys = [key] }, UpdateJson.Options),
    ["Assets/KuroMap/points.json"] = Encoding.UTF8.GetBytes("points:" + marker),
    ["System.Private.CoreLib.dll"] = Encoding.UTF8.GetBytes("runtime:" + marker),
};
(ProgramPackage Package, Dictionary<string, string> Served, Dictionary<string, string> Names) ShardPackage(BuildInfo build, string tag, Dictionary<string, byte[]> tree)
{
    var records = tree.OrderBy(kv => kv.Key, StringComparer.Ordinal)
        .Select(kv => new ResourceFile { Path = kv.Key, Size = kv.Value.Length, Sha256 = Convert.ToHexString(SHA256.HashData(kv.Value)).ToLowerInvariant() }).ToList();
    var shards = new List<ProgramShard>();
    var served = new Dictionary<string, string>(StringComparer.Ordinal);
    var names = new Dictionary<string, string>(StringComparer.Ordinal);
    foreach (var id in shardIds)
    {
        var paths = records.Where(f => ShardOf(f.Path) == id).Select(f => f.Path).ToList();
        var path = Path.Combine(output, "shard-payload", tag, $"IMao-v{build.AppVersion}-{id}.zip");
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        // The same release is built once per test that needs it; an existing archive already holds it.
        if (!File.Exists(path))
        using (var zip = new ZipArchive(new FileStream(path, FileMode.CreateNew), ZipArchiveMode.Create))
        {
            foreach (var relative in paths)
            {
                var entry = zip.CreateEntry(relative); entry.LastWriteTime = new DateTimeOffset(2020, 1, 1, 0, 0, 0, TimeSpan.Zero);
                using var entryStream = entry.Open(); entryStream.Write(tree[relative]);
            }
        }
        var url = $"https://github.com/kahvia-d/WWMAP-TOOLS/releases/download/{tag}/IMao-v{build.AppVersion}-{id}.zip";
        served[url] = path; names[id] = url;
        shards.Add(new() { Id = id, Url = url, Size = new FileInfo(path).Length, Sha256 = Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(path))).ToLowerInvariant(), Files = paths });
    }
    return (new ProgramPackage { SourceCommit = build.SourceCommit, BaselineId = build.BaselineId, Size = 1, Sha256 = new string('d', 64),
        Url = $"https://github.com/kahvia-d/WWMAP-TOOLS/releases/download/{tag}/IMao-v{build.AppVersion}-shards.json", Files = records, Shards = shards }, served, names);
}
Func<ProgramDownloadTarget, Stream, CancellationToken, Task> Serve(Dictionary<string, string> served, List<string> requested)
{
    return async (item, outputStream, ct) =>
    {
        requested.Add(item.Url);
        await using var input = File.OpenRead(served[item.Url]);
        await input.CopyToAsync(outputStream, ct);
    };
}
UpdateCatalog ShardCatalog(BuildInfo build, string tag, ProgramPackage pkg, long sequence) =>
    new() { Sequence = sequence, App = new ProgramRelease { Version = build.AppVersion, Url = $"https://github.com/kahvia-d/WWMAP-TOOLS/releases/tag/{tag}", Package = pkg } };
/// <summary>
/// Whether a request is for the signed envelope. Every configured source serves the same envelope, so a fixture
/// that recognises only the canonical host hands the mirror a zip and the check fails parsing it as JSON.
/// </summary>
bool IsManifestUrl(string url) => url == UpdateService.StableUri.AbsoluteUri || UpdateService.ManifestMirrors.Any(mirror => mirror.AbsoluteUri == url);
async Task<ProgramUpdateStore> LegacyInstall()
{
    var store = Store();
    File.WriteAllText(Path.Combine(store.InstallRoot, "IMao-Launcher.exe"), "legacy");
    File.WriteAllText(Path.Combine(store.InstallRoot, "launcher-build-info.json"), "legacy receipt");
    var tree = ShardTree(shardBuild1, "migration");
    tree["launcher-build-info.json"] = JsonSerializer.SerializeToUtf8Bytes(new { appVersion = shardBuild1.AppVersion,
        sourceCommit = shardBuild1.SourceCommit, launcherSha256 = Convert.ToHexString(SHA256.HashData(tree["IMao-Launcher.exe"])) });
    var (pkg, served, _) = ShardPackage(shardBuild1, "migration", tree);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "migration", pkg, 10)), Serve(served, []));
    return store;
}
await Test("only a committed signed launcher can replace a legacy entry, never beside an active lease or rollback", async () =>
{
    var store = await LegacyInstall();
    var trial = await store.BeginLaunchAsync();
    await Reject(() => LauncherMigration.PromoteAsync(store, trial.Id));
    await store.ConfirmHealthyAsync(trial.Id);
    foreach (var name in new[] { "launcher.lock", "running.lock" })
    using (File.Open(Path.Combine(store.Root, name), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None))
        await Reject(() => LauncherMigration.PromoteAsync(store, trial.Id));
    var staged = Path.Combine(store.AppDirectory(trial.Id), "IMao-Launcher.exe");
    var bytes = File.ReadAllBytes(staged);
    File.AppendAllText(staged, "changed");
    await Reject(() => LauncherMigration.PromoteAsync(store, trial.Id));
    await Reject(async () => { using var invalid = await LauncherMigration.OpenVerifiedAsync(store, trial.Id, default); });
    File.WriteAllBytes(staged, bytes);
    if (OperatingSystem.IsWindows())
    {
        using var locked = File.OpenRead(Path.Combine(store.InstallRoot, "IMao-Launcher.exe"));
        var error = await Capture(() => LauncherMigration.PromoteAsync(store, trial.Id));
        Assert(error is IOException or UnauthorizedAccessException, "a locked legacy entry must prevent replacement");
        Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "launcher-build-info.json")) == "legacy receipt");
    }
    await store.QueueRollbackAsync();
    await Reject(() => LauncherMigration.PromoteAsync(store, trial.Id));
    Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "IMao-Launcher.exe")) == "legacy");
    Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "launcher-build-info.json")) == "legacy receipt");
});
if (OperatingSystem.IsWindows())
foreach (var exitCode in new[] { 0, 17 })
await Test($"handoff checks an already exited legacy parent with exit code {exitCode}", async () =>
{
    static Process StartPeer(string mode, int value) => Process.Start(new ProcessStartInfo(Environment.ProcessPath!)
    {
        UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true,
        ArgumentList = { typeof(Program).Assembly.Location, mode, value.ToString() }
    })!;
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(15));
    using var parent = StartPeer("handoff-parent", exitCode);
    using var observer = StartPeer("handoff-observer", parent.Id);
    Assert(await observer.StandardOutput.ReadLineAsync(deadline.Token) == "ready");
    // The harness must not keep the old process alive for the observer. Simulate a
    // descheduled helper reading the restart message after the original launcher is gone.
    parent.StandardInput.Close();
    await parent.WaitForExitAsync(deadline.Token);
    Assert(parent.ExitCode == exitCode);
    parent.Close();
    observer.StandardInput.WriteLine("restart");
    observer.StandardInput.Close();
    var decision = await observer.StandardOutput.ReadLineAsync(deadline.Token);
    await observer.WaitForExitAsync(deadline.Token);
    Assert(observer.ExitCode == 0 && decision == (exitCode == 0 ? "restart" : "stop"));
});
if (OperatingSystem.IsWindows())
foreach (var mode in new[] { "legacy-handoff", "legacy-close" })
await Test("migration survives old kill-on-close job and respects the explicit close decision " + mode, async () =>
{
    var store = await LegacyInstall();
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(25));
    var start = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true };
    foreach (var value in new[] { typeof(Program).Assembly.Location, "launcher", store.InstallRoot, publicKeysPath, mode }) start.ArgumentList.Add(value);
    using var parent = Process.Start(start)!;
    await parent.WaitForExitAsync(deadline.Token);
    Assert(parent.ExitCode == 0);
    var migrated = mode == "legacy-handoff";
    while (!File.Exists(Path.Combine(store.InstallRoot, migrated ? "migrated" : "cancelled"))) await Task.Delay(50, deadline.Token);
    Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "IMao-Launcher.exe")) == (migrated ? "launcher:migration" : "legacy"));
    if (migrated)
    {
        Assert(File.ReadAllText(Path.Combine(store.Root, "IMao-Launcher.exe.previous")) == "legacy");
        Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "launcher-build-info.json")) ==
               File.ReadAllText(Path.Combine(store.AppDirectory(store.ReadState().Current), "launcher-build-info.json")));
    }
    await store.QueueRollbackAsync();
    Assert((await store.BeginLaunchAsync()).Id == "", "manual rollback still works");
});
await Test("shard release downloads every shard once and assembles a verified program", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var requested = new List<string>();
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, requested));
    Assert(requested.Count == shardIds.Length && requested.Distinct().Count() == shardIds.Length, "every shard of a fresh installation is fetched exactly once");
    Assert(store.ReadState().Pending is not null && store.ReadState().Current == "");
    var install = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(install.Id);
    Assert(store.ReadState().Current == install.Id);
});
await Test("an unchanged shard is copied from the running program while only changed shards download", async () =>
{
    var store = Store(); var treeA = ShardTree(shardBuild1, "v1");
    var (pkgA, servedA, _) = ShardPackage(shardBuild1, "v1.0.1", treeA);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkgA, 10)), Serve(servedA, []));
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    // Version two changes the map data and (through build-info.json) the ui shard; core and runtime stay.
    var treeB = ShardTree(shardBuild2, "v1");
    treeB["Assets/KuroMap/points.json"] = Encoding.UTF8.GetBytes("points:v2");
    var (pkgB, servedB, namesB) = ShardPackage(shardBuild2, "v1.0.2", treeB);
    var requested = new List<string>();
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild2, "v1.0.2", pkgB, 11)), Serve(servedB, requested));
    var fetched = requested.Select(url => namesB.Single(n => n.Value == url).Key).OrderBy(x => x, StringComparer.Ordinal).ToArray();
    Assert(fetched.SequenceEqual(new[] { "assets-map-data", "ui" }.OrderBy(x => x, StringComparer.Ordinal)), "only the changed and the version-stamped shard are downloaded: " + string.Join(",", fetched));
    var second = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(second.Id);
    Assert(store.ReadState().Current == second.Id && store.ReadState().Previous == launch.Id);
});
await Test("a corrupted local copy forces that shard to download instead of being reused", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkgA, servedA, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkgA, 10)), Serve(servedA, []));
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    // Damage a file whose shard the next release would otherwise skip, without touching the other files.
    var damaged = Path.Combine(store.AppDirectory(store.ReadState().Current), "System.Private.CoreLib.dll");
    File.WriteAllBytes(damaged, "corrupted"u8.ToArray());
    var treeC = ShardTree(shardBuild3, "v1");
    var (pkgC, servedC, namesC) = ShardPackage(shardBuild3, "v1.0.3", treeC);
    var requested = new List<string>();
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild3, "v1.0.3", pkgC, 12)), Serve(servedC, requested));
    var fetched = requested.Select(url => namesC.Single(n => n.Value == url).Key).OrderBy(x => x, StringComparer.Ordinal).ToArray();
    Assert(fetched.SequenceEqual(new[] { "runtime", "ui" }.OrderBy(x => x, StringComparer.Ordinal)), "the damaged shard is downloaded again: " + string.Join(",", fetched));
    var launch2 = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch2.Id);
    Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch2.Id), "System.Private.CoreLib.dll")).AsSpan().SequenceEqual(treeC["System.Private.CoreLib.dll"]));
});
await Test("a manually installed copy without a signed manifest proves reuse by hashing", async () =>
{
    var store = Store(); var tree = ShardTree(build1, "manual");
    foreach (var file in tree)
    {
        var path = Path.Combine(store.InstallRoot, file.Key.Replace('/', Path.DirectorySeparatorChar));
        Directory.CreateDirectory(Path.GetDirectoryName(path)!); File.WriteAllBytes(path, file.Value);
    }
    var (pkg, served, _) = ShardPackage(build1, "v0.9.9", tree);
    var requested = new List<string>();
    await store.PrepareAsync(Sign(ShardCatalog(build1, "v0.9.9", pkg, 12)), (item, _, _) => { requested.Add(item.Url); return Task.FromException(new Exception("no download may be needed")); });
    Assert(requested.Count == 0 && store.ReadState().Pending is not null, "an installation that already holds every byte downloads nothing");
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
});
// A MirrorChyan package is a bag of candidate files, never a trusted archive. Only paths the signed catalog
// declares come out of it, each held to the size and digest the catalog recorded, and the signed shards stay
// the transport of record for everything the bag does not supply.
string MirrorZip(string tag, IEnumerable<KeyValuePair<string, byte[]>> entries)
{
    var path = Path.Combine(output, "mirror-payload", tag + "-" + Guid.NewGuid().ToString("N") + ".zip");
    Directory.CreateDirectory(Path.GetDirectoryName(path)!);
    using (var zip = new ZipArchive(new FileStream(path, FileMode.CreateNew), ZipArchiveMode.Create))
        foreach (var entry in entries)
        {
            var item = zip.CreateEntry(entry.Key);
            using var target = item.Open(); target.Write(entry.Value);
        }
    return path;
}
IProgramFileSupplier Mirror(string zipPath, string updateType, string version) =>
    new MirrorChyanProgramSource(
        new MirrorChyanPackage("https://mirrorchyan.com/api/resources/download/fixture", version, updateType, new FileInfo(zipPath).Length, null),
        (_, _) => Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(File.ReadAllBytes(zipPath)) }),
        Path.Combine(output, "mirror-scratch", Guid.NewGuid().ToString("N")));
await Test("MirrorChyan installs the public ZIP and the next App/ delta into the canonical tree", async () =>
{
    var store = Store();
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, _, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var entries = tree.Select(f => KeyValuePair.Create("App/" + f.Key, f.Value))
        .Append(KeyValuePair.Create("IMao.exe", tree["IMao-Launcher.exe"]));
    var full = MirrorZip("public", entries);
    var source = (MirrorChyanProgramSource)Mirror(full, "full", shardBuild1.AppVersion);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(new(), new()),
        supplier: source, catalogDownloadsAllowed: false);
    var launch = await store.BeginLaunchAsync();
    var app = store.AppDirectory(launch.Id);
    Assert(launch.Trial && source.SuppliedCount == tree.Count && store.LastCatalogDownloadCount == 0);
    Assert(!File.Exists(Path.Combine(app, "IMao.exe")) && !Directory.Exists(Path.Combine(app, "App")));
    await store.ConfirmHealthyAsync(launch.Id);

    var next = ShardTree(shardBuild2, "v1");
    var (pkgB, _, _) = ShardPackage(shardBuild2, "v1.0.2", next);
    var delta = MirrorZip("wrapped-delta", [
        KeyValuePair.Create("App/build-info.json", next["build-info.json"]),
        KeyValuePair.Create("changes.json", "{}"u8.ToArray()),
        KeyValuePair.Create("IMao.exe", "wrapper is never installed"u8.ToArray())]);
    var change = (MirrorChyanProgramSource)Mirror(delta, "incremental", shardBuild2.AppVersion);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild2, "v1.0.2", pkgB, 11)), Serve(new(), new()),
        supplier: change, catalogDownloadsAllowed: false);
    var updated = await store.BeginLaunchAsync();
    Assert(updated.Trial && change.SuppliedCount == 1 && store.LastCatalogDownloadCount == 0);
    foreach (var file in next)
        Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(updated.Id), file.Key)).SequenceEqual(file.Value));
    await store.ConfirmHealthyAsync(updated.Id);
});
await Test("MirrorChyan rejects ambiguous, corrupt or unsafe App/ entries without installing a wrapper", async () =>
{
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, _, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var flat = tree.First();
    var inner = KeyValuePair.Create("App/" + flat.Key, flat.Value);
    var corrupt = flat.Value.ToArray();
    corrupt[0] ^= 1;
    KeyValuePair<string, byte[]>[][] invalid = [
        [flat, inner], [inner, flat],
        [inner, KeyValuePair.Create("app/" + flat.Key.ToUpperInvariant(), flat.Value)],
        [inner, KeyValuePair.Create("App/../bad.txt", flat.Value)],
        [KeyValuePair.Create(inner.Key, corrupt)],
        [KeyValuePair.Create("App/" + inner.Key, flat.Value)],
        [KeyValuePair.Create("IMao.exe", tree["IMao-Launcher.exe"])]
    ];
    foreach (var entries in invalid)
    {
        var path = MirrorZip("bad-wrapped", entries);
        var source = (MirrorChyanProgramSource)Mirror(path, "incremental", shardBuild1.AppVersion);
        var root = Directory.CreateDirectory(Path.Combine(output, "wrapped-" + Guid.NewGuid().ToString("N"))).FullName;
        var used = await source.SupplyAsync(pkg, root, default);
        Assert(used.Count == 0 && source.LastRefusal.Length > 0 && !Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories).Any());
    }
});
await Test("a MirrorChyan package supplies what it carries and only the rest is downloaded", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var requested = new List<string>();
    var bag = MirrorZip("one-shard", tree.Where(kv => ShardOf(kv.Key) == "core"));
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, requested),
        supplier: Mirror(bag, "incremental", "2026.9.10.1"));
    Assert(!requested.Any(url => url.Contains("-core.zip", StringComparison.Ordinal)), "a shard the bag supplied is not downloaded: " + string.Join(",", requested));
    Assert(requested.Count == shardIds.Length - 1, "every other shard is still fetched");
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch.Id), "IMao-CoreHost.exe")).AsSpan().SequenceEqual(tree["IMao-CoreHost.exe"]));
});
await Test("a MirrorChyan package covering the whole tree needs no shard at all", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var bag = MirrorZip("whole-tree", tree);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, []),
        supplier: Mirror(bag, "incremental", "2026.9.10.1"));
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    foreach (var file in tree)
        Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch.Id), file.Key.Replace('/', Path.DirectorySeparatorChar))).AsSpan().SequenceEqual(file.Value),
            "the tree the bag supplied is the tree that ships: " + file.Key);
});
await Test("MirrorChyan's own control entries are ignored rather than refused", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var requested = new List<string>();
    // An incremental package carries changes.json to describe itself. It is not a declared program file, and
    // refusing it would make every incremental package unusable.
    var bag = MirrorZip("control", tree.Where(kv => ShardOf(kv.Key) == "core").Concat(
    [
        new KeyValuePair<string, byte[]>("changes.json", "{\"deleted\":[\"gone.exe\"]}"u8.ToArray()),
        new KeyValuePair<string, byte[]>("removelist.txt", "also-gone.exe"u8.ToArray()),
    ]));
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, requested),
        supplier: Mirror(bag, "incremental", "2026.9.10.1"));
    Assert(!requested.Any(url => url.Contains("-core.zip", StringComparison.Ordinal)), "the supplied shard is still skipped");
    Assert(store.ReadState().Pending is not null);
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
});
await Test("a MirrorChyan package is abandoned whole when its bytes fail the signed records", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var requested = new List<string>();
    // The first file is genuine and the second has the right length with the wrong content, so the failure
    // happens after something has already been written. What the bag wrote has to be undone, because the
    // shard path writes with CreateNew and would otherwise collide with the leftovers.
    var good = "Assets/KuroMap/points.json";
    var rotten = "System.Private.CoreLib.dll";
    var bag = MirrorZip("tampered", [
        new KeyValuePair<string, byte[]>(good, tree[good]),
        new KeyValuePair<string, byte[]>(rotten, "runtime:XX"u8.ToArray()),
    ]);
    Assert(tree[rotten].Length == "runtime:XX"u8.Length, "the tampered entry keeps the signed length so only the digest can reject it");
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, requested),
        supplier: Mirror(bag, "incremental", "2026.9.10.1"));
    Assert(requested.Count == shardIds.Length, "a bag that cannot be trusted supplies nothing: " + string.Join(",", requested));
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch.Id), good.Replace('/', Path.DirectorySeparatorChar))).AsSpan().SequenceEqual(tree[good]));
});
await Test("a bag that covers a shard only in part does not break the shard that completes it", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var requested = new List<string>();
    // An incremental package carries the files that changed, and a set of changed files is not a set of
    // whole shards: the shard it partly covers is still fetched, and the extractor then lands on paths the
    // bag already wrote. The same signed bytes are not a second write, so the preparation must finish;
    // refusing the colliding path instead aborts an update that had every byte it needed.
    var ui = tree.Where(kv => ShardOf(kv.Key) == "ui").ToList();
    Assert(ui.Count >= 2, "the fixture's ui shard needs at least two files for a partial bag to be possible");
    var bag = MirrorZip("partial-shard", [ui[0]]);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, requested),
        supplier: Mirror(bag, "incremental", "2026.9.10.1"));
    Assert(requested.Any(url => url.Contains("-ui.zip", StringComparison.Ordinal)),
        "a shard the bag only partly covered is still fetched: " + string.Join(",", requested));
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    foreach (var file in tree)
        Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch.Id), file.Key.Replace('/', Path.DirectorySeparatorChar))).AsSpan().SequenceEqual(file.Value),
            "the assembled tree carries the signed bytes: " + file.Key);
});
await Test("a shard the bag and the running program cover between them is never fetched", async () =>
{
    var store = Store(); var treeA = ShardTree(shardBuild1, "v1");
    // The program this installation is running, as the original manual copy: no signed manifest is stored with
    // it, so reuse is proved file by file while it copies rather than planned from prior records.
    foreach (var file in treeA)
    {
        var path = Path.Combine(store.InstallRoot, file.Key.Replace('/', Path.DirectorySeparatorChar));
        Directory.CreateDirectory(Path.GetDirectoryName(path)!); File.WriteAllBytes(path, file.Value);
    }
    // Version two changes only build-info.json, which lives in the ui shard. An incremental bag carrying the one
    // changed file therefore leaves that shard partly covered by the bag and partly covered by this machine. A
    // change set is never a set of whole shards, so fetching the shard here would download bytes that are already
    // sitting on disk - which is the only thing an incremental package exists to avoid.
    var treeB = ShardTree(shardBuild2, "v1");
    var (pkgB, servedB, _) = ShardPackage(shardBuild2, "v1.0.2", treeB);
    var requested = new List<string>();
    var bag = MirrorZip("combined", [new KeyValuePair<string, byte[]>("build-info.json", treeB["build-info.json"])]);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild2, "v1.0.2", pkgB, 11)), Serve(servedB, requested),
        supplier: Mirror(bag, "incremental", "2026.9.10.1"));
    Assert(requested.Count == 0, "nothing is fetched when the bag and this machine cover every shard: " + string.Join(",", requested));
    Assert(store.LastCatalogDownloadCount == 0, "the label has to see that GitHub served no archive at all");
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    foreach (var file in treeB)
        Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch.Id), file.Key.Replace('/', Path.DirectorySeparatorChar))).AsSpan().SequenceEqual(file.Value),
            "the assembled tree still carries the signed bytes: " + file.Key);
});
await Test("a shard address that cannot be reached falls back to the mirror's whole archive", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var requested = new List<string>();
    // The signed address for one shard is unreachable, which is the situation a player in a network that cannot
    // reach GitHub is in, while the mirror is reachable and has the whole archive.
    async Task Unreachable(ProgramDownloadTarget item, Stream output, CancellationToken token)
    {
        requested.Add(item.Url);
        if (item.Name.StartsWith("ui ", StringComparison.Ordinal)) throw new HttpRequestException("injected: shard address unreachable");
        await using var input = File.OpenRead(served[item.Url]);
        await input.CopyToAsync(output, token);
    }
    var whole = MirrorZip("whole-fallback", tree);
    var asked = 0;
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Unreachable,
        fallbackSupplier: _ => { asked++; return Task.FromResult<IProgramFileSupplier?>(Mirror(whole, "full", shardBuild1.AppVersion)); });
    Assert(asked == 1, "the whole archive is asked for once, and only after the failure");
    Assert(requested.Count == 1, "no further shard is attempted once the whole archive can cover them: " + string.Join(",", requested));
    Assert(store.LastCatalogDownloadCount == 0, "a download that failed is not counted as one that happened");
    Assert(store.ReadState().Pending is not null, "the preparation still completes");
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    foreach (var file in tree)
        Assert(File.ReadAllBytes(Path.Combine(store.AppDirectory(launch.Id), file.Key.Replace('/', Path.DirectorySeparatorChar))).AsSpan().SequenceEqual(file.Value),
            "the tree assembled from the whole archive is the tree that ships: " + file.Key);
});
await Test("a whole-archive fallback that supplies nothing leaves the original failure in place", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, _, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    Task Unreachable(ProgramDownloadTarget item, Stream output, CancellationToken token) =>
        Task.FromException(new HttpRequestException("injected: shard address unreachable"));
    // A package that claims to be the whole archive and is not gets no benefit of the doubt, so this fallback
    // contributes nothing and what the player sees has to stay the real reason.
    var partial = MirrorZip("whole-fallback-partial", [tree.First(kv => ShardOf(kv.Key) == "core")]);
    var failure = await Capture(() => store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Unreachable,
        fallbackSupplier: _ => Task.FromResult<IProgramFileSupplier?>(Mirror(partial, "full", shardBuild1.AppVersion))));
    Assert(failure is HttpRequestException, "the injected transport failure is what surfaces, not a fallback artefact: " + failure);
    Assert(store.ReadState().Pending is null, "an update that could not be assembled stays unassembled");
});
await Test("a cancelled preparation never asks the mirror for its whole archive", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, _, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    using var stop = new CancellationTokenSource();
    var asked = 0;
    async Task Cancel(ProgramDownloadTarget item, Stream output, CancellationToken token)
    {
        stop.Cancel();
        await Task.Yield();
        token.ThrowIfCancellationRequested();
    }
    await Reject(() => store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Cancel, ct: stop.Token,
        fallbackSupplier: _ => { asked++; return Task.FromResult<IProgramFileSupplier?>(null); }));
    Assert(asked == 0, "the player's cancellation is not a transport failure to route around");
    Assert(store.ReadState().Pending is null, "nothing is published by a cancelled preparation");
});
await Test("a whole-package claim that is not whole, and a hazardous entry, both fall back to the shards", async () =>
{
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var core = tree.Where(kv => ShardOf(kv.Key) == "core").ToList();
    var cases = new (string Bag, string UpdateType, string Why)[]
    {
        // "full" means the whole archive; a subset wearing that label is not worth a guess.
        (MirrorZip("claims-full", core), "full", "a package claiming to be whole must be whole"),
        // A traversal entry is refused even though nothing from it could ever be written.
        (MirrorZip("traversal", core.Concat([new KeyValuePair<string, byte[]>("../escaped.exe", [1, 2, 3])])), "incremental", "a traversal entry must be refused"),
    };
    foreach (var (bag, updateType, why) in cases)
    {
        // A fresh store per case: preparing the same version a second time finds the version already staged
        // and downloads nothing, which would make the assertion below vacuous.
        var store = Store();
        var requested = new List<string>();
        await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10)), Serve(served, requested),
            supplier: Mirror(bag, updateType, "2026.9.10.1"));
        Assert(requested.Count == shardIds.Length, why + ": " + string.Join(",", requested));
    }
});
await Test("malicious ZIP traversal duplicate extra missing and symlink entries rejected", async () =>
{
    foreach (var kind in new[] { "traversal", "duplicate", "extra", "missing", "symlink" })
    {
        var zipPath = Path.Combine(output, kind + ".zip");
        using (var zip = ZipFile.Open(zipPath, ZipArchiveMode.Create))
        {
            foreach (var file in package.Files.Skip(kind == "missing" ? 1 : 0))
            {
                var entry = zip.CreateEntry(file.Path);
                if (kind == "symlink" && file == package.Files[0]) entry.ExternalAttributes = 0xA000 << 16;
                using var target = entry.Open(); using var input = File.OpenRead(Path.Combine(fixture, file.Path)); input.CopyTo(target);
            }
            if (kind is "traversal" or "duplicate" or "extra") zip.CreateEntry(kind == "traversal" ? "../escaped.exe" : kind == "duplicate" ? package.Files[0].Path : "unexpected.exe");
        }
        await using var inputZip = File.OpenRead(zipPath);
        var changed = package with { Size = inputZip.Length, Sha256 = Convert.ToHexString(await SHA256.HashDataAsync(inputZip)) };
        await Reject(() => ProgramPackageValidation.ExtractAsync(zipPath, Path.Combine(output, "extract-" + kind), changed));
        Assert(!File.Exists(Path.Combine(output, "escaped.exe")));
    }
});
await Test("candidate activation without confirmation recovers original once", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    var first = await store.BeginLaunchAsync(); Assert(first.Trial && store.ReadState().Current == "");
    var recovered = await store.BeginLaunchAsync(); Assert(!recovered.Trial && recovered.Id == "" && store.ReadState().Pending is null);
    Assert((await store.BeginLaunchAsync()).Id == "");
});
await Test("language restart reopens the same version once without staging an update", async () =>
{
    var store = Store();
    await Reject(() => store.RequestRestartAsync());
    await store.RequestLanguageRestartAsync();
    Assert(store.ReadState().Restart && store.ReadState().Pending is null);
    var launch = await store.BeginLaunchAsync();
    Assert(!launch.Trial && launch.Id == "" && !store.ReadState().Restart);
    await store.PrepareAsync(envelope, Download);
    var pending = store.ReadState().Pending;
    await Reject(() => store.RequestLanguageRestartAsync());
    Assert(!store.ReadState().Restart && store.ReadState().Pending == pending);
    var trial = await store.BeginLaunchAsync();
    await Reject(() => store.RequestLanguageRestartAsync());
    await store.ConfirmHealthyAsync(trial.Id);
    await store.RequestLanguageRestartAsync();
    var restarted = await store.BeginLaunchAsync();
    Assert(!restarted.Trial && restarted.Id == trial.Id && !store.ReadState().Restart);
});
await Test("health confirmation commits; explicit rollback switches whole version", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download); var first = await store.BeginLaunchAsync();
    await Reject(() => store.ConfirmHealthyAsync("wrong")); await store.ConfirmHealthyAsync(first.Id);
    Assert(store.ReadState().Current == first.Id && store.ReadState().Previous == "");
    await store.QueueRollbackAsync(); Assert(store.ReadState().Current == first.Id);
    var rollback = await store.BeginLaunchAsync(); Assert(rollback.Trial && rollback.Id == "");
    await store.ConfirmHealthyAsync(rollback.Id); Assert(store.ReadState().Current == "" && store.ReadState().Previous == first.Id);
});
await Test("installed file tampering is detected before activation", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download); var pending = store.ReadState().Pending!;
    File.AppendAllText(Path.Combine(store.AppDirectory(pending), "IMao-WinUI.exe"), "tampered");
    await store.RequestRestartAsync();
    Assert((await store.BeginLaunchAsync()).Id == "" && !store.ReadState().Restart, "corrupt pending update must not relaunch fallback repeatedly");
});
await Test("cancelled BeginLaunch records timing and never starts a child", async () =>
{
    var store = Store();
    await using var gate = await UpdateStorage.LockAsync(store.Root, default);
    using var cancellation = new CancellationTokenSource(TimeSpan.FromMilliseconds(100));
    bool started = false;
    try
    {
        await new ProgramLauncher(store, path => { started = true; return Child(path); }).RunAsync(cancellation.Token);
        throw new Exception("Cancelled launch was accepted");
    }
    catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { }
    var timings = await File.ReadAllTextAsync(Path.Combine(store.Root, "launcher.log"));
    Assert(!started && timings.Contains("phase=begin-launch") && timings.Contains("phase=validation-failed") && timings.Contains("elapsed_ms="));
});
await Test("real child process handshake commits only after reporting matching health", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await new ProgramLauncher(store, path => Child(path), TimeSpan.FromSeconds(10)).RunAsync();
    Assert(store.ReadState().Current != "" && store.ReadState().Trial is null);
    var timings = await File.ReadAllTextAsync(Path.Combine(store.Root, "launcher.log"));
    Assert(timings.Contains("phase=validated") && timings.Contains("phase=child-started") && timings.Contains("phase=healthy") && timings.Contains("elapsed_ms="), "successful launches record phase timings");
});
await Test("real candidate process crash restores old program without a retry loop", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await new ProgramLauncher(store, path => Child(path, path == store.InstallRoot ? "healthy" : "crash"), TimeSpan.FromSeconds(5)).RunAsync();
    Assert(store.ReadState().Current == "" && store.ReadState().Pending is null && store.ReadState().Trial is null);
});
await Test("a child that dies before the handshake leaves its exit code and stderr in the launcher log", async () =>
{
    // The player-visible dialog is the only artefact a report carries, and the exit code is what identifies
    // the cause (a stowed XAML exception, a missing DLL, a managed exception). Both used to be discarded.
    var store = Store(); await store.PrepareAsync(envelope, Download);
    var launcher = new ProgramLauncher(store, path => Child(path, path == store.InstallRoot ? "healthy" : "crash-stderr"), TimeSpan.FromSeconds(5));
    await launcher.RunAsync();
    var log = await File.ReadAllTextAsync(Path.Combine(store.Root, "launcher.log"));
    Assert(log.Contains("exit=0x00000011"), "the child's own exit code belongs in the launcher log: " + log);
    Assert(log.Contains(stderrMarker), "the child's stderr tail belongs in the launcher log: " + log);
    Assert(log.Contains("phase=failed") && log.Contains("elapsed_ms="), "failed launches record elapsed time");
    Assert(launcher.LastFailure.Contains("0x00000011"), "the dialog detail must name the exit code: " + launcher.LastFailure);
});
await Test("a child this launcher had to kill is not reported with an exit code", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await new ProgramLauncher(store, path => Child(path, path == store.InstallRoot ? "healthy" : "hang"), TimeSpan.FromSeconds(2)).RunAsync();
    var log = await File.ReadAllTextAsync(Path.Combine(store.Root, "launcher.log"));
    Assert(log.Contains("exit=killed"), "a killed child must not be reported as if it had exited: " + log);
});
await Test("real candidate timeout kills only owned child and restores old program", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await new ProgramLauncher(store, path => Child(path, path == store.InstallRoot ? "healthy" : "hang"), TimeSpan.FromSeconds(2)).RunAsync();
    Assert(store.ReadState().Current == "" && store.ReadState().Trial is null);
});
await Test("wrong child version cannot confirm an update", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    await new ProgramLauncher(store, path => Child(path, path == store.InstallRoot ? "healthy" : "wrong-version"), TimeSpan.FromSeconds(5)).RunAsync();
    Assert(store.ReadState().Current == "");
});
await Test("running lease blocks another launcher even if parent has disappeared", async () =>
{
    var store = Store(); Directory.CreateDirectory(store.Root);
    using var lease = new FileStream(Path.Combine(store.Root, "running.lock"), FileMode.OpenOrCreate, FileAccess.Read, FileShare.Read);
    await Reject(() => new ProgramLauncher(store, path => Child(path)).RunAsync());
});
await Test("install transaction lock honors cancellation", async () =>
{
    var store = Store(); using var gate = await UpdateStorage.LockAsync(store.Root, default);
    using var stop = new CancellationTokenSource(100); await Reject(() => store.PrepareAsync(envelope, Download, ct: stop.Token));
});
await Test("online program download uses signed catalog and never downloads map packages", async () =>
{
    var store = Store(); var urls = new List<string>();
    using var network = new FixtureNetwork(request =>
    {
        var url = request.RequestUri!.AbsoluteUri;
        urls.Add(url);
        // Every manifest source serves the same envelope, as they do in production. Anything that is not a
        // manifest read is the program archive; a map package request would therefore arrive with the wrong
        // length and be refused rather than passing quietly.
        return new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(IsManifestUrl(url) ? envelope : File.ReadAllBytes(archive)) };
    });
    using var http = new HttpClient(network);
    var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"), new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = build1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture }, build1.AppVersion, (_, _) => Task.CompletedTask);
    await snapshots.InitializeAsync();
    using var updates = new UpdateService(build1, [key], snapshots, http, true);
    var check = await updates.CheckAsync(); Assert(check.AppUpdate is not null && check.Resource is null);
    await updates.PrepareProgramAsync(store);
    // Stated as a shape rather than an exact list, so the order the manifest sources are tried in stays a
    // detail this test does not have to be rewritten for.
    Assert(urls.Count(IsManifestUrl) == 1, "exactly one manifest read: " + string.Join(",", urls));
    Assert(urls[^1] == package.Url, "and then the program package: " + string.Join(",", urls));
    Assert(check.ManifestSource.Length > 0, "the check names the source that answered");
    Assert(updates.LastProgramSource == "GitHub", "a preparation with no mirror is labelled as GitHub: " + updates.LastProgramSource);
});
await Test("the selected source decides which transport carries the program", async () =>
{
    // One fixture, two services. Under GitHub the mirror package the caller passed is ignored - a stored CDK is
    // no longer a reason to touch the mirror at all - and under Mirror酱 the mirror is the transport, so both
    // labels follow from the selection rather than from whichever source happens to answer.
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var bag = MirrorZip("selected", tree);
    const string mirrorUrl = "https://mirrorchyan.com/api/resources/download/selected";
    var signed = Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10));
    var mirrorCheck = MirrorChyanChannel.BuildRequestUri("fixture-cdk", "v2026.9.10.0").AbsoluteUri;
    var mirrorAnswer = Encoding.UTF8.GetBytes(
        """{"code":0,"msg":"success","data":{"version_name":"v2026.9.10.1","update_type":"incremental","url":"https://mirrorchyan.com/api/resources/download/selected"}}""");
    async Task<(string Label, long CatalogDownloads, int ManifestReads, bool MirrorAsked)> PrepareAsync(bool mirrorSource)
    {
        var store = Store();
        var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"),
            new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = shardBuild1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture },
            shardBuild1.AppVersion, (_, _) => Task.CompletedTask);
        await snapshots.InitializeAsync();
        var asked = 0;
        var manifests = 0;
        using var network = new FixtureNetwork(request =>
        {
            var url = request.RequestUri!.AbsoluteUri;
            if (url == mirrorCheck) asked++;
            if (IsManifestUrl(url)) manifests++;
            return new HttpResponseMessage(HttpStatusCode.OK)
            {
                Content = new ByteArrayContent(url switch
                {
                    var manifest when IsManifestUrl(manifest) => signed,
                    var check when check == mirrorCheck => mirrorAnswer,
                    var download when download == mirrorUrl => File.ReadAllBytes(bag),
                    // Every shard stays routable: a regression shows up as the wrong label or a stray request
                    // rather than as a fixture that cannot answer at all.
                    var shard => File.ReadAllBytes(served[shard]),
                })
            };
        });
        using var http = new HttpClient(network);
        // The running build has to look older than the catalog, or preparing the release is refused outright.
        using var updates = new UpdateService(shardBuild1 with { AppVersion = "2026.9.10.0" }, [key], snapshots, http, true,
            cdkProvider: mirrorSource ? () => "fixture-cdk" : null);
        var check = await updates.CheckAsync();
        Assert(mirrorSource ? check.MirrorVersion == shardBuild1.AppVersion : check.MirrorVersion.Length == 0,
            "the check names a mirror version only when the mirror was the one asked: " + check.MirrorVersion);
        var plan = new MirrorChyanPackage(mirrorUrl, shardBuild1.AppVersion, "incremental", new FileInfo(bag).Length, null);
        await updates.PrepareProgramAsync(store, ct: default, mirror: plan);
        return (updates.LastProgramSource, store.LastCatalogDownloadCount, manifests, asked > 0);
    }
    var mirror = await PrepareAsync(mirrorSource: true);
    Assert(mirror.Label == "Mirror酱", "under the mirror source the mirror carries the update: " + mirror.Label);
    Assert(mirror.CatalogDownloads == 0, "and not one archive is fetched from the addresses the catalog names");
    Assert(mirror.ManifestReads == 1, "the signed catalog is still read, because it is what the files are checked against");
    var signedSource = await PrepareAsync(mirrorSource: false);
    Assert(signedSource.Label == "GitHub", "under GitHub a mirror package is ignored, not used as a fallback: " + signedSource.Label);
    Assert(!signedSource.MirrorAsked, "and the mirror is not even asked whether it could serve this release");
});
await Test("a mirror that saved the transfer is not credited with a download it did not cause", async () =>
{
    // The mirror's package covers the changed file and this machine covers the rest, so nothing at all is
    // fetched - and under the mirror source the signed addresses are not an option anyway. Saying
    // "GitHub" here would name a download that never happened; saying just "Mirror酱" would credit it with
    // bytes the local copy supplied.
    var store = Store();
    var treeA = ShardTree(shardBuild1, "v1");
    foreach (var file in treeA)
    {
        var path = Path.Combine(store.InstallRoot, file.Key.Replace('/', Path.DirectorySeparatorChar));
        Directory.CreateDirectory(Path.GetDirectoryName(path)!); File.WriteAllBytes(path, file.Value);
    }
    var treeB = ShardTree(shardBuild2, "v1");
    var (pkgB, servedB, _) = ShardPackage(shardBuild2, "v1.0.2", treeB);
    var signedB = Sign(ShardCatalog(shardBuild2, "v1.0.2", pkgB, 11));
    var bag = MirrorZip("labelled-part", [new KeyValuePair<string, byte[]>("build-info.json", treeB["build-info.json"])]);
    const string mirrorUrl = "https://mirrorchyan.com/api/resources/download/labelled-part";
    var mirrorCheck = MirrorChyanChannel.BuildRequestUri("fixture-cdk", "v" + shardBuild1.AppVersion).AbsoluteUri;
    var mirrorAnswer = Encoding.UTF8.GetBytes(
        """{"code":0,"msg":"success","data":{"version_name":"v2026.9.10.2","update_type":"incremental","url":"https://mirrorchyan.com/api/resources/download/labelled-part"}}""");
    var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"),
        new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = shardBuild1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture },
        shardBuild1.AppVersion, (_, _) => Task.CompletedTask);
    await snapshots.InitializeAsync();
    using var network = new FixtureNetwork(request => new HttpResponseMessage(HttpStatusCode.OK)
    {
        Content = new ByteArrayContent(request.RequestUri!.AbsoluteUri switch
        {
            var url when IsManifestUrl(url) => signedB,
            var url when url == mirrorCheck => mirrorAnswer,
            var url when url == mirrorUrl => File.ReadAllBytes(bag),
            var url => File.ReadAllBytes(servedB[url]),
        })
    });
    using var http = new HttpClient(network);
    using var updates = new UpdateService(shardBuild1, [key], snapshots, http, true, cdkProvider: () => "fixture-cdk");
    await updates.CheckAsync();
    await updates.PrepareProgramAsync(store, ct: default,
        mirror: new MirrorChyanPackage(mirrorUrl, shardBuild2.AppVersion, "incremental", new FileInfo(bag).Length, null));
    Assert(updates.LastProgramSource == "Mirror酱 + 本机已有文件", "the label names what actually carried the bytes: " + updates.LastProgramSource);
    Assert(store.LastCatalogDownloadCount == 0, "the mirror source never reaches for the signed addresses");
    Assert(updates.LastProgramMirrorRefusal.Length == 0, "a package that supplied files has no refusal to report: " + updates.LastProgramMirrorRefusal);
});
await Test("neither download source ever reaches for the other one's transport", async () =>
{
    // The audit this whole setting exists for, stated as traffic rather than as intent: under GitHub not one
    // request may go to MirrorChyan, and under Mirror酱 not one signed archive may be fetched. The signed catalog
    // is read by both modes, and that is the only request they share - it is what every file is checked against,
    // and reading it downloads nothing a player would notice.
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var bag = MirrorZip("audit", tree);
    const string mirrorUrl = "https://mirrorchyan.com/api/resources/download/audit";
    var signed = Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10));
    var mirrorCheck = MirrorChyanChannel.BuildRequestUri("audit-cdk", "v2026.9.10.0").AbsoluteUri;
    var mirrorAnswer = Encoding.UTF8.GetBytes(
        """{"code":0,"msg":"success","data":{"version_name":"v2026.9.10.1","update_type":"incremental","url":"https://mirrorchyan.com/api/resources/download/audit"}}""");
    async Task<List<string>> TrafficAsync(bool mirrorSource)
    {
        var store = Store();
        var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"),
            new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = shardBuild1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture },
            shardBuild1.AppVersion, (_, _) => Task.CompletedTask);
        await snapshots.InitializeAsync();
        var urls = new List<string>();
        // Every fixture serves everything both sources could ask for, so a cross-source request shows up as an
        // extra entry in the record instead of as a fixture that cannot answer.
        using var network = new FixtureNetwork(request =>
        {
            var url = request.RequestUri!.AbsoluteUri;
            urls.Add(url);
            var body = url switch
            {
                var manifest when IsManifestUrl(manifest) => signed,
                var check when check == mirrorCheck => mirrorAnswer,
                var download when download == mirrorUrl => File.ReadAllBytes(bag),
                var shard when served.ContainsKey(shard) => File.ReadAllBytes(served[shard]),
                var unknown => throw new InvalidOperationException("unexpected request: " + unknown),
            };
            return new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(body) };
        });
        using var http = new HttpClient(network);
        using var updates = new UpdateService(shardBuild1 with { AppVersion = "2026.9.10.0" }, [key], snapshots, http, true,
            cdkProvider: mirrorSource ? () => "audit-cdk" : null);
        await updates.CheckAsync();
        await updates.PrepareProgramAsync(store, ct: default,
            mirror: new MirrorChyanPackage(mirrorUrl, shardBuild1.AppVersion, "incremental", new FileInfo(bag).Length, null));
        return urls;
    }
    var gitHub = await TrafficAsync(mirrorSource: false);
    Assert(!gitHub.Any(url => url.Contains("mirrorchyan.com", StringComparison.OrdinalIgnoreCase)),
        "under GitHub nothing may reach the mirror: " + string.Join(",", gitHub.Where(url => url.Contains("mirrorchyan"))));
    Assert(gitHub.Any(served.ContainsKey), "the signed archives are what carried it: " + string.Join(",", gitHub));
    Assert(gitHub.Count(IsManifestUrl) == 1, "and the catalog was read once: " + string.Join(",", gitHub));
    var mirror = await TrafficAsync(mirrorSource: true);
    Assert(!mirror.Any(served.ContainsKey), "under Mirror酱 no signed archive may be fetched: " + string.Join(",", mirror));
    Assert(mirror.Any(url => url.StartsWith(MirrorChyanChannel.Endpoint.AbsoluteUri, StringComparison.Ordinal)),
        "the mirror was the one asked: " + string.Join(",", mirror));
    Assert(mirror.Count(IsManifestUrl) == 1, "and the catalog is still read once on this side too: " + string.Join(",", mirror));
});
await Test("a difference package that cannot cover the tree asks the mirror for its whole archive", async () =>
{
    // The difference package and this machine together do not cover every file. On the mirror source the signed
    // addresses are not a fallback, so the only other place to look is the mirror's own whole archive - asked for
    // only after the player has agreed to the gigabyte, and still held to the same signed per-file records.
    var store = Store();
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var partial = MirrorZip("partial-coverage", [tree.First(kv => ShardOf(kv.Key) == "core")]);
    var complete = MirrorZip("whole-coverage", tree);
    const string partialUrl = "https://mirrorchyan.com/api/resources/download/partial-coverage";
    const string wholeUrl = "https://mirrorchyan.com/api/resources/download/whole-coverage";
    var signed = Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10));
    var asked = new List<string>();
    using var network = new FixtureNetwork(request =>
    {
        var url = request.RequestUri!.AbsoluteUri;
        asked.Add(url);
        var body = url switch
        {
            var manifest when IsManifestUrl(manifest) => signed,
            var check when check.Contains("current_version", StringComparison.Ordinal) =>
                Encoding.UTF8.GetBytes("""{"code":0,"msg":"success","data":{"version_name":"v2026.9.10.1","update_type":"incremental","url":"https://mirrorchyan.com/api/resources/download/partial-coverage"}}"""),
            var check when check.Contains("/api/resources/IMAO/latest", StringComparison.Ordinal) =>
                Encoding.UTF8.GetBytes("""{"code":0,"msg":"success","data":{"version_name":"v2026.9.10.1","update_type":"full","url":"https://mirrorchyan.com/api/resources/download/whole-coverage"}}"""),
            var url_ when url_ == partialUrl => File.ReadAllBytes(partial),
            var url_ when url_ == wholeUrl => File.ReadAllBytes(complete),
            // Nothing may be fetched from the addresses the catalog names while the mirror is the source.
            var shard when served.ContainsKey(shard) => throw new InvalidOperationException("the mirror source fetched a signed archive: " + shard),
            var unknown => throw new InvalidOperationException("unexpected request: " + unknown),
        };
        return new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(body) };
    });
    using var http = new HttpClient(network);
    var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"),
        new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = shardBuild1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture },
        shardBuild1.AppVersion, (_, _) => Task.CompletedTask);
    await snapshots.InitializeAsync();
    using var updates = new UpdateService(shardBuild1 with { AppVersion = "2026.9.10.0" }, [key], snapshots, http, true, cdkProvider: () => "fixture-cdk");
    var check = await updates.CheckAsync();
    Assert(check.AppUpdate is not null && check.MirrorBehind == false, "the mirror has the version the signed catalog describes");
    var confirmations = new List<string>();
    await updates.PrepareProgramAsync(store, ct: default,
        mirror: new MirrorChyanPackage(partialUrl, shardBuild1.AppVersion, "incremental", new FileInfo(partial).Length, null),
        confirmWholePackage: question => { confirmations.Add(question); return Task.FromResult(true); });
    Assert(confirmations.Count == 1 && confirmations[0].Contains("完整程序包"), "the whole archive is a question, not a surprise: " + string.Join("|", confirmations));
    Assert(store.LastCatalogDownloadCount == 0, "and it is still the mirror that carried every byte: " + string.Join(",", asked));
    Assert(updates.LastProgramSource == "Mirror酱（完整程序包）", "the label names the archive that actually produced the tree: " + updates.LastProgramSource);
    Assert(updates.LastProgramMirrorRefusal.Length > 0, "and why the difference package was not enough is written down: " + updates.LastProgramMirrorRefusal);
    var pending = store.ReadState().Pending;
    Assert(pending is not null && await store.ValidateInstalledAsync(pending, default) is not null, "the assembled tree satisfies the signed catalog exactly");
});

await Test("the whole archive is asked for by naming no version, and an incremental answer is not one", async () =>
{
    // MirrorChyan answers a whole archive only to a client that does not say which version it runs, so the request
    // must not carry one - and an incremental answer, however good a difference package it is, cannot stand in
    // for a shard. The check itself asks the version question (that is what the mirror source is for), so the
    // assertion is about the request that asks for an archive rather than about every request made.
    var store = Store();
    var tree = ShardTree(shardBuild1, "v1");
    var (pkg, _, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    var signed = Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10));
    var asked = new List<string>();
    using var network = new FixtureNetwork(request =>
    {
        var url = request.RequestUri!.AbsoluteUri;
        if (IsManifestUrl(url)) return new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(signed) };
        asked.Add(url);
        return new HttpResponseMessage(HttpStatusCode.OK)
        {
            Content = new ByteArrayContent(Encoding.UTF8.GetBytes(
                """{"code":0,"msg":"success","data":{"version_name":"v2026.9.10.1","update_type":"incremental","url":"https://mirrorchyan.com/api/resources/download/fixture","filesize":10}}"""))
        };
    });
    using var http = new HttpClient(network);
    var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"),
        new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = shardBuild1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture },
        shardBuild1.AppVersion, (_, _) => Task.CompletedTask);
    await snapshots.InitializeAsync();
    using var updates = new UpdateService(shardBuild1 with { AppVersion = "2026.9.10.0" }, [key], snapshots, http, true, cdkProvider: () => "fixture-cdk");
    await updates.CheckAsync();
    var whole = await updates.ResolveMirrorChyanWholePackageAsync(updates.LastCheckResult!.AppUpdate!);
    Assert(whole is null, "an incremental answer is refused as a whole archive");
    Assert(asked.Count(url => !url.Contains("current_version", StringComparison.Ordinal)) == 1,
        "the whole archive is asked for by naming no version: " + string.Join(",", asked));
    Assert(!asked[^1].Contains("current_version", StringComparison.Ordinal), "and it is the last question asked: " + asked[^1]);
    Assert(updates.LastWholePackageRefusal.Length > 0, "and why it was refused is written down: " + updates.LastWholePackageRefusal);
});
await Test("the GitHub connectivity probe follows the archive address the catalog names", async () =>
{
    // The settings row is about where program bytes come from, so once a check has named this release's archive
    // the probe asks that address. "GitHub is reachable" and "this release is reachable" are different questions.
    var store = Store();
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", ShardTree(shardBuild1, "v1"));
    var signed = Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 10));
    var snapshots = new ResourceSnapshotService(Path.Combine(store.InstallRoot, "resource-state"),
        new ResourceSnapshot { SnapshotId = "bundled", Bundled = true, BaselineId = shardBuild1.BaselineId, BaselineRoot = fixture, MapDataRoot = fixture },
        shardBuild1.AppVersion, (_, _) => Task.CompletedTask);
    await snapshots.InitializeAsync();
    var mirrorCheck = MirrorChyanChannel.BuildRequestUri(null, "v" + shardBuild1.AppVersion).AbsoluteUri;
    var mirrorAnswer = Encoding.UTF8.GetBytes("""{"code":0,"msg":"success","data":{"version_name":"v2026.9.25.1"}}""");
    using var network = new FixtureNetwork(request => new HttpResponseMessage(HttpStatusCode.OK)
    {
        Content = new ByteArrayContent(request.RequestUri!.AbsoluteUri switch
        {
            var url when IsManifestUrl(url) => signed,
            var url when url == mirrorCheck => mirrorAnswer,
            // The archive address this release publishes. The probe reads response headers only, so the body is
            // never the point here.
            var url when url == pkg.Url => [],
            var url when served.ContainsKey(url) => File.ReadAllBytes(served[url]),
            var url => throw new InvalidOperationException("unexpected request in this fixture: " + url),
        })
    });
    using var http = new HttpClient(network);
    using var updates = new UpdateService(shardBuild1, [key], snapshots, http, true);
    // The check is what gives the service a catalog to read the archive address from; whether it also reports a
    // newer program is beside the point here.
    await updates.CheckAsync();
    var probes = await updates.ProbeSourcesAsync();
    Assert(probes.Count == 2 && probes[0].Name == "GitHub" && probes[1].Name == "Mirror酱", "the row covers the two download sources");
    Assert(probes[0].Reachable == true, "the archive address answers: " + probes[0].Detail);
    Assert(probes[0].Detail.Contains("能下载这一版的更新"), "the detail names what was actually probed: " + probes[0].Detail);
    Assert(probes[1].Reachable is null, "no CDK is neither a pass nor a fail");
});
await Test("launcher crash terminates both application and its native-style descendant", async () =>
{
    var store = Store();
    var start = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true };
    foreach (var value in new[] { typeof(Program).Assembly.Location, "launcher", store.InstallRoot, publicKeysPath, "hold" }) start.ArgumentList.Add(value);
    using var parent = Process.Start(start)!;
    try
    {
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(20));
        while (!File.Exists(Path.Combine(store.InstallRoot, "worker.pid"))) { if (parent.HasExited) throw new Exception("launcher fixture exited"); await Task.Delay(50, deadline.Token); }
        using var app = Process.GetProcessById(int.Parse(File.ReadAllText(Path.Combine(store.InstallRoot, "child.pid"))));
        using var worker = Process.GetProcessById(int.Parse(File.ReadAllText(Path.Combine(store.InstallRoot, "worker.pid"))));
        await Reject(() => new ProgramLauncher(store, path => Child(path)).RunAsync());
        parent.Kill(); await parent.WaitForExitAsync(deadline.Token);
        await app.WaitForExitAsync(deadline.Token); await worker.WaitForExitAsync(deadline.Token);
        Assert(app.HasExited && worker.HasExited);
        await new ProgramLauncher(store, path => Child(path), TimeSpan.FromSeconds(10)).RunAsync();
    }
    finally { if (!parent.HasExited) parent.Kill(true); }
});
if (OperatingSystem.IsWindows())
await Test("background keeps the launcher job and install lease across shell replacement", async () =>
{
    var store = Store();
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(20));
    var running = new ProgramLauncher(store, path => Child(path, "handoff"), TimeSpan.FromSeconds(10)).RunAsync(deadline.Token);
    while (!File.Exists(Path.Combine(store.InstallRoot, "first.pid"))) await Task.Delay(50, deadline.Token);
    using var first = Process.GetProcessById(int.Parse(File.ReadAllText(Path.Combine(store.InstallRoot, "first.pid"))));
    await first.WaitForExitAsync(deadline.Token);
    await Task.Delay(500, deadline.Token);
    Assert(!running.IsCompleted, "launcher closed the job after the first shell exited");
    using var resumed = Process.GetProcessById(int.Parse(File.ReadAllText(Path.Combine(store.InstallRoot, "resumed.pid"))));
    Assert(!resumed.HasExited);
    await Reject(() => new ProgramLauncher(store, path => Child(path)).RunAsync());
    File.WriteAllText(Path.Combine(store.InstallRoot, "exit-resumed"), "exit");
    await running.WaitAsync(deadline.Token);
});
if (OperatingSystem.IsWindows())
await Test("a parked session keeps Chinese until a single restart applies English", async () =>
{
    var store = Store();
    var preference = Path.Combine(store.InstallRoot, "language.txt");
    var trace = Path.Combine(store.InstallRoot, "languages.log");
    var release = Path.Combine(store.InstallRoot, "exit-resumed");
    File.WriteAllText(preference, "zh-CN");
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(20));
    int starts = 0;
    var running = new ProgramLauncher(store, path =>
    {
        var child = Child(path, ++starts == 1 ? "language-handoff" : "language-restart");
        child.Environment[UiLanguage.SessionVariable] = "zh-CN";
        return child;
    }, TimeSpan.FromSeconds(10)).RunAsync(deadline.Token);
    try
    {
        while (!File.Exists(Path.Combine(store.InstallRoot, "first.pid")))
        {
            if (running.IsCompleted) { await running; throw new Exception("Shell exited before language handoff"); }
            await Task.Delay(50, deadline.Token);
        }
        await store.RequestLanguageRestartAsync();
        await Task.Delay(600, deadline.Token);
        Assert(!running.IsCompleted && starts == 1 && File.ReadAllText(trace) == "start zh-CN\nresume zh-CN en-US\n");
    }
    finally { File.WriteAllText(release, "exit"); }
    await running.WaitAsync(deadline.Token);
    Assert(starts == 2 && File.ReadAllText(trace).EndsWith("start en-US\n") &&
        UiLanguage.Read(preference) == "en-US" && !store.ReadState().Restart && store.ReadState().Pending is null);
});
await Test("user-requested restart waits for old app exit before activating", async () =>
{
    var store = Store();
    var running = new ProgramLauncher(store, path => Child(path, path == store.InstallRoot ? "hold" : "healthy"), TimeSpan.FromSeconds(10)).RunAsync();
    using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(20));
    while (!File.Exists(Path.Combine(store.InstallRoot, "worker.pid"))) await Task.Delay(50, deadline.Token);
    await store.PrepareAsync(envelope, Download); await store.RequestRestartAsync();
    Assert(store.ReadState().Current == "");
    File.WriteAllText(Path.Combine(store.InstallRoot, "exit-child"), "exit");
    await running.WaitAsync(deadline.Token);
    Assert(store.ReadState().Current != "" && !store.ReadState().Restart);
});
await Test("current signed program tampering falls back to preserved bootstrap", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download); var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    File.Delete(Path.Combine(store.AppDirectory(launch.Id), "IMao-WinUI.dll")); Assert((await store.BeginLaunchAsync()).Id == "");
});
// 2026-10-01, C:\Dapps\IMao: the overlay writes its window layout (imgui.ini) into whatever
// directory it runs from - the version's app directory - and no manifest can declare a file no
// release ships. The next launch validated that directory against the manifest, called the program
// damaged, rolled back to a kept version, and every later update attempt failed the same way, so the
// 梦枢天罗 release could not be installed at all. The file is inert (Dear ImGui reads window geometry
// out of it and nothing else) and the overlay now writes it under %LOCALAPPDATA%, so the walk
// tolerates exactly these names and keeps refusing everything else.
await Test("a program the installation has run stays launchable after it wrote its own files", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    File.WriteAllText(Path.Combine(store.AppDirectory(launch.Id), "imgui.ini"), "[Window][Debug##Default]\nPos=60,60\n");
    var again = await store.BeginLaunchAsync();
    Assert(again.Id == launch.Id, "the overlay's layout file must not turn the installed program into a damaged one");
    // ... and the tolerance is exactly that name: anything else is still corruption.
    File.WriteAllText(Path.Combine(store.AppDirectory(launch.Id), "stray.dll"), "not part of any release");
    Assert((await store.BeginLaunchAsync()).Id != launch.Id, "a file no release ships must still end the version");
});
await Test("window placement settings are not permitted inside the signed program directory", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download);
    var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    File.WriteAllText(Path.Combine(store.AppDirectory(launch.Id), "main-window-placement.json"), "{}");
    Assert((await store.BeginLaunchAsync()).Id != launch.Id,
        "new user settings must stay outside the payload, not expand the runtime artifact exemption");
});
await Test("damaged current and predecessor still retain the original bootstrap", async () =>
{
    var store = Store(); await store.PrepareAsync(envelope, Download); var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
    File.Delete(Path.Combine(store.AppDirectory(launch.Id), "IMao-WinUI.dll"));
    var state = store.ReadState(); state.Previous = "missing-predecessor";
    await UpdateStorage.WriteAsync(Path.Combine(store.Root, "state.json"), state, default);
    Assert((await store.BeginLaunchAsync()).Id == "");
});
// 2026-10-09, C:\Dapps\IMao: state.json names Current, Previous, Pending and Trial, and nothing else ever
// consulted a version directory - nothing enumerated versions/ for any purpose at all. Six versions of one
// installation had accumulated to 8.60 GB, and four of them were unreachable from every record. Committing a
// version is the moment the one it replaced stops being selectable, so that is where the leftover is collected.
await Test("a version no record can select is pruned once its replacement commits", async () =>
{
    var store = Store(); var ids = new List<string>();
    for (var i = 0; i < 3; i++)
    {
        var build = i switch { 0 => shardBuild1, 1 => shardBuild2, _ => shardBuild3 };
        var tree = ShardTree(build, "v1");
        tree["Assets/KuroMap/points.json"] = Encoding.UTF8.GetBytes("points:v" + i);
        var (pkg, served, _) = ShardPackage(build, "v1.0." + i, tree);
        await store.PrepareAsync(Sign(ShardCatalog(build, "v1.0." + i, pkg, 20 + i)), Serve(served, []));
        var launch = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(launch.Id);
        ids.Add(launch.Id);
    }
    Assert(store.ReadState().Current == ids[2] && store.ReadState().Previous == ids[1], "the state names the two newest versions");
    Assert(Directory.Exists(store.AppDirectory(ids[2])) && Directory.Exists(store.AppDirectory(ids[1])), "the running version and the fallback a rollback would select are kept");
    Assert(!Directory.Exists(Path.GetDirectoryName(store.AppDirectory(ids[0]))!), "the version no record names is gone");
    Assert(File.ReadAllText(Path.Combine(store.InstallRoot, "user-sentinel.txt")) == "preserve me", "the installation root is not under versions/ and is never a candidate");
});
await Test("a commit prunes only the versions no state slot names", async () =>
{
    var store = Store();
    string Plant(string id)
    {
        var directory = Path.Combine(store.Root, "versions", id);
        Directory.CreateDirectory(Path.Combine(directory, "app"));
        File.WriteAllText(Path.Combine(directory, "app", "marker.txt"), id);
        return id;
    }
    var running = Plant("2026.1.1.1-aaaaaaaaaaaaaaaa");
    var trial = Plant("2026.1.1.2-bbbbbbbbbbbbbbbb");
    var pending = Plant("2026.1.1.3-cccccccccccccccc");
    var stale = Plant("2026.1.1.4-dddddddddddddddd");
    var state = store.ReadState();
    state.Current = running; state.Trial = trial; state.Pending = pending;
    await UpdateStorage.WriteAsync(Path.Combine(store.Root, "state.json"), state, default);
    await store.ConfirmHealthyAsync(trial);
    var committed = store.ReadState();
    Assert(committed.Current == trial && committed.Previous == running && committed.Pending == pending, "the commit re-points Current and Previous and leaves Pending alone");
    foreach (var id in new[] { running, trial, pending })
        Assert(File.Exists(Path.Combine(store.Root, "versions", id, "app", "marker.txt")), "a version the state still names must survive: " + id);
    Assert(!Directory.Exists(Path.Combine(store.Root, "versions", stale)), "the version no slot names is the only one removed");
});
await Test("a leftover another process still holds does not fail the commit", async () =>
{
    var store = Store(); var tree = ShardTree(shardBuild1, "v1");
    var (pkg, served, _) = ShardPackage(shardBuild1, "v1.0.1", tree);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkg, 30)), Serve(served, []));
    var launch = await store.BeginLaunchAsync();
    var stale = Path.Combine(store.Root, "versions", "2026.1.1.9-eeeeeeeeeeeeeeee");
    Directory.CreateDirectory(stale);
    var held = Path.Combine(stale, "held.bin"); File.WriteAllText(held, "a scanner or a closing child still has this");
    using (new FileStream(held, FileMode.Open, FileAccess.Read, FileShare.None))
    {
        await store.ConfirmHealthyAsync(launch.Id);
        Assert(store.ReadState().Current == launch.Id, "pruning is best effort and must never fail the commit");
        Assert(Directory.Exists(stale), "a leftover that cannot be removed is left for the next commit");
    }
});
// 2026-10-10: a version cost a full copy of everything it did not change - measured at 1,914 MB of pure
// duplication across three versions of one installation. The update already knew which files those were, because
// the two signed manifests say so; now it says it with the filesystem instead of with a byte-for-byte copy.
await Test("a changed shard retains verified siblings and replaces damaged or changed files", async () =>
{
    var store = Store();
    var (a, servedA, _) = ShardPackage(shardBuild1, "v1.0.1", ShardTree(shardBuild1, "v1"));
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", a, 40)), Serve(servedA, []));
    var first = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(first.Id);
    var old = store.AppDirectory(first.Id);
    File.WriteAllText(Path.Combine(old, "IMao-WinUI.exe"), "ui:xx");
    var next = ShardTree(shardBuild2, "v1");
    var (b, servedB, names) = ShardPackage(shardBuild2, "v1.0.2", next);
    var requests = new List<string>();
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild2, "v1.0.2", b, 41)), Serve(servedB, requests));
    var second = await store.BeginLaunchAsync();
    var app = store.AppDirectory(second.Id);
    Assert(requests.SequenceEqual(new[] { names["ui"] }), "fetch only the mixed UI shard once");
    Assert(File.ReadAllText(Path.Combine(old, "IMao-WinUI.exe")) == "ui:xx", "do not write through a shared file");
    Assert(File.ReadAllText(Path.Combine(app, "IMao-WinUI.exe")) == "ui:v1", "replace same-length corruption");
    Assert(HardLinkProbe.Links(Path.Combine(app, "build-info.json")) == 1, "new build metadata stays independent");
    Assert(HardLinkProbe.Links(Path.Combine(app, "IMao-WinUI.dll")) == 2, "reuse the intact DLL in the downloaded shard");
});
await Test("a file this release does not change is shared with the running version, not copied", async () =>
{
    var store = Store(); var treeA = ShardTree(shardBuild1, "v1");
    var (pkgA, servedA, _) = ShardPackage(shardBuild1, "v1.0.1", treeA);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkgA, 40)), Serve(servedA, []));
    var first = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(first.Id);
    // Version two changes the map data and, through build-info.json, the ui shard; the runtime shard is identical.
    var treeB = ShardTree(shardBuild2, "v1");
    treeB["Assets/KuroMap/points.json"] = Encoding.UTF8.GetBytes("points:v2");
    var (pkgB, servedB, _) = ShardPackage(shardBuild2, "v1.0.2", treeB);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild2, "v1.0.2", pkgB, 41)), Serve(servedB, []));
    var second = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(second.Id);
    var shared = Path.Combine(store.AppDirectory(second.Id), "System.Private.CoreLib.dll");
    var running = Path.Combine(store.AppDirectory(first.Id), "System.Private.CoreLib.dll");
    Assert(HardLinkProbe.Links(shared) == 2 && HardLinkProbe.Links(running) == 2, $"an unchanged file is one file with two names (links={HardLinkProbe.Links(shared)})");
    Assert(HardLinkProbe.Links(Path.Combine(store.AppDirectory(second.Id), "build-info.json")) == 1, "a file this release changed is its own copy");
    Assert(File.ReadAllBytes(shared).AsSpan().SequenceEqual(treeB["System.Private.CoreLib.dll"]), "the shared bytes are still the release's bytes");
});
// The whole point of the sharing is that it is invisible to every check the update system already had. A
// version holding shared files has to be indistinguishable from one holding copies - otherwise an installation
// that has already updated could not start, and no update could repair it.
await Test("a version holding shared files still passes the verification the launcher runs", async () =>
{
    var store = Store(); var treeA = ShardTree(shardBuild1, "v1");
    var (pkgA, servedA, _) = ShardPackage(shardBuild1, "v1.0.1", treeA);
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild1, "v1.0.1", pkgA, 42)), Serve(servedA, []));
    var first = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(first.Id);
    var (pkgB, servedB, _) = ShardPackage(shardBuild2, "v1.0.2", ShardTree(shardBuild2, "v1"));
    await store.PrepareAsync(Sign(ShardCatalog(shardBuild2, "v1.0.2", pkgB, 43)), Serve(servedB, []));
    var second = await store.BeginLaunchAsync(); await store.ConfirmHealthyAsync(second.Id);
    Assert(HardLinkProbe.Links(Path.Combine(store.AppDirectory(second.Id), "System.Private.CoreLib.dll")) == 2, "this case is only meaningful while files really are shared");
    // ValidateInstalledAsync is what every launch runs before a version may execute: signature, the complete
    // file list, and every digest. A shared file satisfies all of it; the link count is the only difference.
    var release = await store.ValidateInstalledAsync(second.Id);
    Assert(release is not null && release.Version == shardBuild2.AppVersion, "a version whose files are shared must still be launchable");
    UpdateStorage.RejectLink(Path.Combine(store.AppDirectory(second.Id), "System.Private.CoreLib.dll")); // must not throw
    // The other half of the contract, and the reason the check is a reparse-point test rather than a link count:
    // a junction redirects to somewhere this installation does not own and stays refused.
    var junction = Path.Combine(store.InstallRoot, "junction-probe");
    if (!MakeJunction(junction, Path.Combine(store.InstallRoot, "ProgramUpdates"))) throw new Exception("this suite needs a junction to lock both halves of the link contract");
    await Reject(() => { UpdateStorage.RejectLink(Path.Combine(junction, "state.json")); return Task.CompletedTask; });
    Directory.Delete(junction);
});
await Test("refusing to share is reported, never thrown, and leaves nothing behind", async () =>
{
    var store = Store(); var directory = Path.Combine(store.InstallRoot, "link-probe"); Directory.CreateDirectory(directory);
    var original = Path.Combine(directory, "source.bin"); File.WriteAllText(original, "shared bytes");
    var linked = Path.Combine(directory, "linked.bin");
    Assert(UpdateStorage.TryHardLink(linked, original), "a hard link on the same volume must succeed");
    Assert(HardLinkProbe.Links(original) == 2 && File.ReadAllText(linked) == "shared bytes", "the link is a second name for the same bytes");
    UpdateStorage.RejectLink(linked); // and the guard every verification uses must accept it
    // A source that is not there - a different volume, a filesystem without hard links - is a decision to copy,
    // which is why this reports rather than throws.
    Assert(!UpdateStorage.TryHardLink(Path.Combine(directory, "missing.bin"), Path.Combine(directory, "nothing.bin")), "an impossible link is reported, not thrown");
    Assert(!File.Exists(Path.Combine(directory, "missing.bin")), "a refused link must not leave a file behind");
});
File.WriteAllText(Path.Combine(output, "report.json"), JsonSerializer.Serialize(new { passed = passed.Count, checks = passed }, UpdateJson.Options));
Console.WriteLine($"Program update checks: {passed.Count} passed.");
return 0;

sealed class FixtureNetwork(Func<HttpRequestMessage, HttpResponseMessage> respond) : HttpMessageHandler
{
    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken ct) => Task.FromResult(respond(request));
}

/// <summary>
/// Reads a file's hard-link count. The suite asserts that reuse shares bytes instead of duplicating them, and
/// "the staged file has two names" is that claim in a form that cannot pass by accident - the sizes and digests
/// of a shared file and a copied one are identical, so nothing else in the tree can tell them apart.
/// </summary>
static class HardLinkProbe
{
    [StructLayout(LayoutKind.Sequential)]
    private struct ByHandleFileInformation
    {
        public uint FileAttributes, CreationTimeLow, CreationTimeHigh, LastAccessTimeLow, LastAccessTimeHigh,
            LastWriteTimeLow, LastWriteTimeHigh, VolumeSerialNumber, FileSizeHigh, FileSizeLow, NumberOfLinks,
            FileIndexHigh, FileIndexLow;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetFileInformationByHandle(SafeFileHandle handle, out ByHandleFileInformation information);
    internal static uint Links(string path)
    {
        using var file = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        return GetFileInformationByHandle(file.SafeFileHandle, out var information) ? information.NumberOfLinks : 0;
    }
}
