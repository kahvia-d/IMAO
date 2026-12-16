#nullable enable
using System.Diagnostics;
using System.IO.Compression;
using System.Net;
using System.Security.Cryptography;
using System.Text.Json;

namespace IMao_WinUI.Core.Updates;

public sealed record UpdateCheckResult
{
    public UpdateCatalog? Catalog { get; init; }
    public ResourceRelease? Resource { get; init; }
    public ProgramRelease? AppUpdate { get; init; }
    public bool RequiresAppUpgrade { get; init; }
    public bool Skipped { get; init; }
    public DateTimeOffset? LastChecked { get; init; }
    public string Message { get; init; } = "";
    /// <summary>Non-empty when the stored anti-rollback record had to be re-synced during this check.</summary>
    public string StateNotice { get; init; } = "";
    /// <summary>
    /// Which configured source actually served the signed envelope. The check has several, and a player who
    /// has been told one of them does not work deserves to see which one answered.
    /// </summary>
    public string ManifestSource { get; init; } = "";
    /// <summary>
    /// The version MirrorChyan reported during a check that ran on the mirror source, or empty when that
    /// source was not asked. It is kept beside the catalog's version so the interface can say which of the
    /// two is ahead when they disagree.
    /// </summary>
    public string MirrorVersion { get; init; } = "";
    /// <summary>
    /// True when the mirror source was asked and answered with a version other than the signed catalog's.
    /// Nothing is offered for download in that state: the catalog describes one version, and its per-file
    /// records cannot validate another one's files. The publish order is catalog first, mirror second, so in
    /// practice this means the mirror has not caught up yet.
    /// </summary>
    public bool MirrorBehind { get; init; }
}

/// <summary>
/// Whether one place a program package can come from answered, and what it said. The connectivity row on the
/// settings page reads both of these: the signed channel's release assets, and the mirror.
/// </summary>
/// <param name="Reachable">
/// <c>true</c> when this source can serve this installation, <c>false</c> when it cannot, and <c>null</c>
/// when the question does not apply yet - a mirror that answers but has no CDK configured is neither.
/// </param>
public sealed record SourceProbe(string Name, string Role, bool? Reachable, string Detail, long Milliseconds);

public sealed class UpdateService : IDisposable
{
    // Canonical location of the update channel. The repository used to be called
    // kahvia-d/WWMAP-TOOLS; GitHub still redirects that path, but read the new one.
    public static readonly Uri StableUri = new("https://raw.githubusercontent.com/kahvia-d/IMAO/main/updates/stable.json");

    // Mirrors of the same signed envelope. A mirror is trusted for nothing but availability: every source
    // must satisfy the same pinned P-256 signature before a byte of it is used, so a hostile mirror can at
    // worst refuse to serve. Mirrors are pure availability, never authority.
    public static readonly IReadOnlyList<Uri> ManifestMirrors =
    [
        new("https://gitee.com/tan-xuedong/imao-updates/raw/main/stable.json"),
    ];

    /// <summary>
    /// The order the sources are tried in: the canonical host first, the domestic mirror behind it.
    ///
    /// The order is a latency decision, not a trust one - every source is held to the same pinned signature -
    /// and the canonical host leads because it is the channel's origin, it answers in a fraction of a second
    /// wherever it is reachable, and its copy is the one that is never behind a CDN cache. The mirror exists
    /// for the players who cannot reach it at all, and pays for that by being the later attempt.
    ///
    /// The cost sits on the players the mirror exists for: a client that cannot reach the canonical host waits
    /// out that attempt before the mirror is tried, which is why a source with another behind it is cut short
    /// rather than allowed to stall the check. Reversing this call is one line and would move the wait to
    /// everyone outside mainland China instead.
    ///
    /// Declared after both lists so static initialisation order cannot matter.
    /// </summary>
    private static readonly Uri[] Sources = [StableUri, .. ManifestMirrors];
    private readonly BuildInfo _build;
    private readonly TrustedUpdateKey[] _keys;
    private readonly ResourceSnapshotService _snapshots;
    private readonly HttpClient _http;
    private readonly bool _ownsHttp;
    private readonly bool _allowTestKeys;
    private readonly Func<DateTimeOffset> _clock;
    private readonly Func<long> _freeSpace;
    private readonly string _statePath;
    private UpdaterState _state;
    private byte[]? _checkedEnvelope;
    private readonly string _initializationError;
    private readonly string _stateReadError = "";
    private readonly Func<string?>? _cdkProvider;
    private readonly Func<CancellationToken, Task> _mirrorRetryDelay;

    public UpdateService(BuildInfo build, IEnumerable<TrustedUpdateKey> keys, ResourceSnapshotService snapshots,
        HttpClient? httpClient = null, bool allowTestKeys = false, Func<DateTimeOffset>? clock = null, Func<long>? availableBytes = null, string? initializationError = null,
        Func<string?>? cdkProvider = null, Func<CancellationToken, Task>? mirrorRetryDelay = null)
    {
        _build = build;
        UpdateSignature.RequireVersion(build.AppVersion);
        _keys = keys.ToArray();
        _snapshots = snapshots;
        _allowTestKeys = allowTestKeys;
        _initializationError = initializationError ?? "";
        _clock = clock ?? (() => DateTimeOffset.UtcNow);
        _freeSpace = availableBytes ?? (() => new DriveInfo(Path.GetPathRoot(_snapshots.Root)!).AvailableFreeSpace);
        _cdkProvider = cdkProvider;
        _mirrorRetryDelay = mirrorRetryDelay ?? (token => Task.Delay(MirrorChyanIncrementalRetryDelay, token));
        _statePath = Path.Combine(snapshots.Root, "update-state.json");
        try { _state = LoadState(); }
        catch (InvalidDataException ex) { _stateReadError = ex.Message; _state = new UpdaterState { AutoCheckEnabled = false, LastError = ex.Message }; }
        _ownsHttp = httpClient is null;
        _http = httpClient ?? new HttpClient(new SocketsHttpHandler { AllowAutoRedirect = false, ConnectTimeout = TimeSpan.FromSeconds(20), PooledConnectionLifetime = TimeSpan.FromMinutes(5) }) { Timeout = Timeout.InfiniteTimeSpan };
    }

    public UpdateCheckResult? LastCheckResult { get; private set; }
    public DateTimeOffset? LastChecked => _state.LastAttempt;
    public bool AutoCheckEnabled => string.IsNullOrEmpty(_initializationError) && _state.AutoCheckEnabled;
    public string InitializationError => string.IsNullOrEmpty(_initializationError) ? _stateReadError : _initializationError;
    public string LastError => string.IsNullOrEmpty(_initializationError) ? _state.LastError : _initializationError;
    /// <summary>
    /// True when the last verified catalog was refused because this client's stored anti-rollback
    /// record is higher than the published channel. The interface offers an explicit repair action
    /// for exactly this state instead of leaving the client permanently unable to update.
    /// </summary>
    public bool StateConflictDetected { get; private set; }

    /// <summary>
    /// Where this installation takes program updates from. One value drives both halves of updating: the check
    /// asks this source whether a new version exists, and the download takes its bytes from it. Nothing falls
    /// back to the other one - a silent fallback is what made "已是最新" and "更新失败" both wrong in turn.
    /// </summary>
    public UpdateDownloadSource DownloadSource => UpdateDownloadSourceText.Parse(_state.DownloadSource) ?? DefaultDownloadSource;

    /// <summary>
    /// True when the player picked a source themselves, false while the installation is still following its
    /// default. The difference is what the interface tells them, and it decides whether clearing a CDK moves the
    /// installation back to GitHub on its own.
    /// </summary>
    public bool DownloadSourceChosen => UpdateDownloadSourceText.Parse(_state.DownloadSource) is not null;

    /// <summary>
    /// What an installation that never made this choice uses. A stored MirrorChyan CDK is evidence of intent -
    /// the only reason to have one is to download through the mirror - so that installation keeps the mirror
    /// without being asked. Everyone else starts on the signed channel.
    /// </summary>
    private UpdateDownloadSource DefaultDownloadSource =>
        string.IsNullOrWhiteSpace(_cdkProvider?.Invoke()) ? UpdateDownloadSource.GitHub : UpdateDownloadSource.MirrorChyan;

    /// <summary>
    /// Records the player's choice. The last check is dropped with it: its answer came from the source that is
    /// no longer selected, and keeping it would pair one source's catalog with the other source's download -
    /// which is the mismatch this whole setting exists to prevent.
    /// </summary>
    public async Task SetDownloadSourceAsync(UpdateDownloadSource source, CancellationToken ct = default)
    {
        EnsureAvailable();
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        if (DownloadSource == source && _state.DownloadSource is not null) return;
        _state.DownloadSource = UpdateDownloadSourceText.Id(source);
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        LastCheckResult = null;
        _checkedEnvelope = null;
    }

    /// <summary>
    /// Prepares the newer program for the next launch.
    /// </summary>
    /// <param name="mirror">
    /// An already-resolved MirrorChyan package for the release in the signed catalog. It carries the update only
    /// when Mirror酱 is the selected download source; under GitHub it is ignored, because mixing the two
    /// transports is what this used to do and what the selection now forbids. The caller resolves it first -
    /// that is where a whole-package download gets confirmed with the player - and the signed catalog stays the
    /// authority either way: the package is a bag of bytes, and every file taken from it is checked against the
    /// catalog's own records before it is written.
    /// </param>
    /// <param name="confirmWholePackage">
    /// Asked before the mirror's whole archive is fetched, which happens only when the difference package and
    /// this machine together did not cover every file. That is about a gigabyte, so it is a question rather than
    /// a surprise. Never asked when the caller already confirmed one up front; null means the caller cannot ask.
    /// </param>
    public async Task PrepareProgramAsync(ProgramUpdateStore programs, IProgress<UpdateProgress>? progress = null, CancellationToken ct = default,
        MirrorChyanPackage? mirror = null, Func<string, Task<bool>>? confirmWholePackage = null)
    {
        EnsureAvailable();
        if (_checkedEnvelope is null) throw new InvalidOperationException(UiLanguage.English ? "Check for updates first." : "请先检查更新。");
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        var envelope = _checkedEnvelope.ToArray();
        var catalog = UpdateSignature.Verify(envelope, _keys, _allowTestKeys);
        AcceptCatalog(catalog, envelope);
        if (UpdateSignature.RequireVersion(catalog.App.Version) <= UpdateSignature.RequireVersion(_build.AppVersion))
            throw new InvalidOperationException(UiLanguage.English ? "No newer version of IMao is available." : "没有比当前程序更新的版本。");
        // Enforced here rather than trusted from the caller: however this is invoked, the mirror carries a
        // preparation only on the mirror source and the signed shards only on GitHub. A mode that produced both
        // in one transfer is the thing the setting exists to remove.
        var mirrorOnly = DownloadSource == UpdateDownloadSource.MirrorChyan;
        if (mirrorOnly && mirror is null) throw new InvalidOperationException(MirrorWithoutPackage);
        if (!mirrorOnly) mirror = null;
        // A preparation that is killed - the player closes the window mid-download - never reaches the supplier's
        // own cleanup, and one of its archives is close to a gigabyte. The install root is locked above, so
        // nothing else can be using this directory right now.
        var scratch = Path.Combine(programs.Root, "staging", "mirror");
        if (mirror is not null) PurgeMirrorScratch(scratch);
        LastWholePackageRefusal = "";
        MirrorChyanProgramSource? difference = null, whole = null;
        var differenceFailure = "";
        Task PrepareOnceAsync(MirrorChyanPackage? package, bool isWhole)
        {
            var source = package is null ? null : new MirrorChyanProgramSource(package, FetchMirrorAsync, scratch, progress);
            if (isWhole) whole = source; else difference = source;
            // Under the mirror source the signed addresses are not a fallback at all, so the store is told not to
            // use them: a shard neither the mirror nor this machine covered ends the attempt and is reported.
            return programs.PrepareAsync(envelope, FetchAsync, progress, ct, source, catalogDownloadsAllowed: !mirrorOnly);
        }
        async Task FetchAsync(ProgramDownloadTarget target, Stream output, CancellationToken token)
        {
            using var response = await GetResponseAsync(new Uri(target.Url), token).ConfigureAwait(false);
            if (response.Content.Headers.ContentLength is long size && size != target.Size) throw new InvalidDataException(UiLanguage.English ? "The downloaded app size differs from the signed manifest." : "程序包下载大小与签名清单不符。");
            await using var input = await response.Content.ReadAsStreamAsync(token).ConfigureAwait(false);
            await CopyVerifiedAsync(input, output, target.Size, target.Sha256,
                n => progress?.Report(new UpdateProgress((UiLanguage.English ? "Downloading from GitHub — " : "从 GitHub 下载 ") + Path.GetFileNameWithoutExtension(target.Name), n, target.Size, target.Source)), token).ConfigureAwait(false);
        }
        try
        {
            await PrepareOnceAsync(mirror, isWhole: false).ConfigureAwait(false);
        }
        catch (ProgramFilesUnavailableException failure) when (mirrorOnly)
        {
            // The difference package plus what this machine already had did not cover every file. The whole
            // archive is still Mirror酱, so it is the only other place this selection may look - and it costs
            // about a gigabyte, so the player is asked before it is paid for.
            differenceFailure = difference?.LastRefusal is { Length: > 0 } refusal
                ? failure.Message + (UiLanguage.English ? $" ({refusal})" : $"（{refusal}）") : failure.Message;
            progress?.Report(new UpdateProgress(UiLanguage.English ? "MirrorChyan supplied incomplete files. Switching to the full package" : "Mirror酱 的文件不完整，正在改用完整程序包", 0, 0, (UiLanguage.English ? "MirrorChyan (full app)" : "Mirror酱（完整程序包）")));
            var complete = await ResolveMirrorChyanWholePackageAsync(catalog.App, ct).ConfigureAwait(false);
            if (complete is null) throw new InvalidDataException(differenceFailure + (UiLanguage.English ? " The full MirrorChyan package is also unavailable. " : " Mirror酱 的完整程序包也用不了：") + WholePackageRefusal);
            if (confirmWholePackage is not null &&
                !await confirmWholePackage((UiLanguage.English ? $"MirrorChyan only offers the full package this time (about {PackageSize(complete)}). " : $"Mirror酱 这次只能给出完整程序包（约 {PackageSize(complete)}）。")
                    + (UiLanguage.English ? "Downloading it uses nearly 1 GB of data. Continue?" : "下载它会用掉接近 1 GB 的流量，确定继续吗？")).ConfigureAwait(false))
                throw new InvalidOperationException(UiLanguage.English ? "Canceled. Nothing was downloaded. Try again later or switch the download source to GitHub." : "已取消，没有下载任何内容。可以过一会儿再试，或把下载源改成 GitHub。");
            PurgeMirrorScratch(scratch);
            // The difference attempt's files went away with its staging directory, so it is dropped from the
            // accounting too: the label afterwards has to describe the transfer that actually produced the tree.
            difference = null;
            await PrepareOnceAsync(complete, isWhole: true).ConfigureAwait(false);
        }
        // What the transport actually was, rather than what it was asked to be. With an explicit source there is
        // one answer per mode, which is the point of choosing one: the mirror carried it, or the shards did. The
        // one distinction kept inside the mirror mode is between bytes the mirror sent and bytes this machine
        // already had - naming the mirror for both would credit it with a gigabyte it never moved.
        var fetched = programs.LastCatalogDownloadCount;
        var fromMirror = (difference?.SuppliedCount ?? 0) + (whole?.SuppliedCount ?? 0);
        var declared = catalog.App.Package?.Files.Count ?? 0;
        LastProgramSource = !mirrorOnly
            ? fetched > 0 ? "GitHub" : (UiLanguage.English ? "Local files" : "本机已有文件")
            : whole?.SuppliedCount > 0 ? (UiLanguage.English ? "MirrorChyan (full app)" : "Mirror酱（完整程序包）")
            : fromMirror == 0 ? (UiLanguage.English ? "Local files" : "本机已有文件")
            : declared > 0 && fromMirror < declared ? (UiLanguage.English ? "MirrorChyan + local files" : "Mirror酱 + 本机已有文件")
            : (UiLanguage.English ? "MirrorChyan" : "Mirror酱");
        LastProgramMirrorRefusal = Refusals(difference, whole, differenceFailure);
    }

    /// <summary>What a mirror-selected installation is told when the mirror has nothing to carry the update with.</summary>
    private static string MirrorWithoutPackage => UiLanguage.English ? "MirrorChyan did not supply all required files. Try again later or switch the download source to GitHub." : "Mirror酱 没有提供这次更新需要的文件。可以过一会儿再试，或把下载源改成 GitHub。";

    /// <summary>The last reason the whole archive was refused, or the reason a successful resolution cleared it.</summary>
    private string WholePackageRefusal => LastWholePackageRefusal.Length > 0 ? LastWholePackageRefusal : (UiLanguage.English ? "No reason given" : "没有给出原因");

    /// <summary>
    /// Why the last request for a MirrorChyan package produced nothing, in one line. Unlike the shard transport
    /// this is not an optional extra any more: on the mirror source a refusal here is the reason the update
    /// cannot happen, so it is recorded rather than absorbed.
    /// </summary>
    public string LastPackageRefusal { get; private set; } = "";

    private static string PackageSize(MirrorChyanPackage package) =>
        package.Size is long bytes and > 0 ? (bytes / 1048576.0).ToString("F0") + " MB" : (UiLanguage.English ? "Unknown size" : "未知大小");

    /// <summary>
    /// One line naming everything the mirror refused to do, in the order it was asked. Empty when it delivered.
    /// The update log records it: whether the mirror carried the update or was merely asked is the whole point of
    /// having it, and a mirror that fails silently leaves nothing to explain why the signed addresses were used.
    /// </summary>
    private string Refusals(MirrorChyanProgramSource? difference, MirrorChyanProgramSource? whole, string differenceFailure = "")
    {
        var parts = new List<string>(3);
        if (difference?.LastRefusal is { Length: > 0 } first) parts.Add(first);
        else if (differenceFailure.Length > 0) parts.Add(differenceFailure);
        if (LastWholePackageRefusal.Length > 0) parts.Add((UiLanguage.English ? "Full package — " : "完整程序包：") + LastWholePackageRefusal);
        if (whole?.LastRefusal is { Length: > 0 } second) parts.Add((UiLanguage.English ? "Full package — " : "完整程序包：") + second);
        return string.Join(UiLanguage.English ? " " : "；", parts);
    }

    /// <summary>
    /// Which transport this installation would use for a program package, for the progress display. Unlike the
    /// label after a preparation this one is decided before anything moves, because the selection - not a CDK
    /// and not a reachability guess - is what decides it.
    /// </summary>
    public string PreferredProgramSource => UpdateDownloadSourceText.Name(DownloadSource);

    /// <summary>
    /// Which transport the last successful program preparation actually used, for the interface to show.
    /// Empty before any program has been prepared.
    /// </summary>
    public string LastProgramSource { get; private set; } = "";

    /// <summary>
    /// Why the MirrorChyan transport handed nothing over during the last preparation, or empty when it delivered
    /// files, was never resolved, or no preparation has run. Every refusal inside that transport is silent by
    /// design - there is no second source to fall back to any more, so a refusal the player cannot see would be
    /// the whole story of a failed update - and the update log records this line.
    /// </summary>
    public string LastProgramMirrorRefusal { get; private set; } = "";

    /// <summary>
    /// Why the last request for the mirror's whole program archive produced nothing, in one line. Empty until
    /// something has actually asked - which on the mirror source means the difference package did not cover the
    /// update, and is therefore exactly the moment a player needs an explanation for.
    /// </summary>
    public string LastWholePackageRefusal { get; private set; } = "";

    /// <summary>
    /// Deletes archives a previous mirror download left behind. The supplier removes its own copy on the way
    /// out, but a run that was killed never gets there, and a leftover is up to a gigabyte of the player's
    /// disk with nothing left to name it.
    /// </summary>
    private static void PurgeMirrorScratch(string directory)
    {
        try
        {
            if (!Directory.Exists(directory)) return;
            foreach (var file in Directory.EnumerateFiles(directory, "mirrorchyan-*.zip"))
            {
                try { File.Delete(file); }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    /// <summary>
    /// How long to wait before asking MirrorChyan a second time for a version whose incremental package it
    /// is still building. Until that package exists it answers with the whole archive.
    /// </summary>
    private static readonly TimeSpan MirrorChyanIncrementalRetryDelay = TimeSpan.FromSeconds(10);
    private static readonly TimeSpan MirrorChyanQueryTimeout = TimeSpan.FromSeconds(20);
    /// <summary>Only covers reaching the first byte, which is where the redirect and the signed key live.</summary>
    private static readonly TimeSpan MirrorChyanDownloadTimeout = TimeSpan.FromSeconds(60);

    /// <summary>
    /// Resolves where MirrorChyan would serve <paramref name="release"/>, or null when this channel cannot
    /// serve it.
    ///
    /// This is the transport of record on the mirror source, so a refusal here is not absorbed the way it used
    /// to be: the caller has nothing else to try and reports what happened. The one thing still enforced
    /// strictly is identity - the served version must equal the version the signed catalog described, because
    /// the catalog, not MirrorChyan, is what says a release is real and which files it contains.
    /// </summary>
    public async Task<MirrorChyanPackage?> ResolveMirrorChyanPackageAsync(ProgramRelease release, CancellationToken ct = default)
    {
        var cdk = _cdkProvider?.Invoke();
        if (string.IsNullOrWhiteSpace(cdk)) { LastPackageRefusal = UiLanguage.English ? "No MirrorChyan CDK is configured." : "没有配置 Mirror酱 CDK。"; return null; }
        // The publishing side uploads the git tag as version_name, so the same spelling is what matches an
        // incremental package to the version this installation is running.
        var request = MirrorChyanChannel.BuildRequestUri(cdk, "v" + _build.AppVersion);
        var result = await QueryMirrorChyanAsync(request, ct).ConfigureAwait(false);
        if (result.Error != MirrorChyanError.None) { LastPackageRefusal = result.Message; return null; }
        if (string.IsNullOrEmpty(result.DownloadUrl)) { LastPackageRefusal = UiLanguage.English ? "MirrorChyan did not provide a download URL." : "Mirror酱 没有给出下载地址。"; return null; }
        if (!string.Equals(result.Version, release.Version, StringComparison.Ordinal))
        {
            LastPackageRefusal = UiLanguage.English ? $"MirrorChyan offers {result.Version}, but the signed manifest lists {release.Version}." : $"Mirror酱 提供的是 {result.Version}，与签名清单的 {release.Version} 不一致。";
            return null;
        }
        if (result.ShouldAskAgainForIncremental)
        {
            // MirrorChyan assembles the incremental package on demand, so the first caller for a version pair
            // is answered with the whole archive. Asking once more usually turns a gigabyte into a handful of
            // megabytes, which is worth ten seconds of waiting before the download even starts.
            await _mirrorRetryDelay(ct).ConfigureAwait(false);
            var retried = await QueryMirrorChyanAsync(request, ct).ConfigureAwait(false);
            if (retried.Error == MirrorChyanError.None && !string.IsNullOrEmpty(retried.DownloadUrl) &&
                string.Equals(retried.Version, release.Version, StringComparison.Ordinal)) result = retried;
            else if (result.DownloadUrl is null) { LastPackageRefusal = UiLanguage.English ? "MirrorChyan did not provide a download URL." : "Mirror酱 没有给出下载地址。"; return null; }
        }
        LastPackageRefusal = "";
        return new MirrorChyanPackage(result.DownloadUrl!, result.Version, result.UpdateType, result.Size, result.Sha256);
    }

    /// <summary>
    /// Asks MirrorChyan for this release's **whole** program archive instead of the difference.
    ///
    /// Omitting <c>current_version</c> is the whole trick: the client presents itself as a fresh installation,
    /// which is the one question that can only be answered with the complete archive. On the mirror source this
    /// is the second and last attempt - asked for when the difference package plus this machine did not cover
    /// every file, where the old design would have reached for the signed shards instead. The archive is about a
    /// gigabyte and is held to the same signed per-file records as everything else, so it can only ever be a
    /// larger path, never a weaker one.
    /// </summary>
    public async Task<MirrorChyanPackage?> ResolveMirrorChyanWholePackageAsync(ProgramRelease release, CancellationToken ct = default)
    {
        var cdk = _cdkProvider?.Invoke();
        if (string.IsNullOrWhiteSpace(cdk)) { LastWholePackageRefusal = UiLanguage.English ? "No MirrorChyan CDK is configured." : "没有配置 Mirror酱 CDK。"; return null; }
        var result = await QueryMirrorChyanAsync(MirrorChyanChannel.BuildRequestUri(cdk, null), ct).ConfigureAwait(false);
        if (result.Error != MirrorChyanError.None) { LastWholePackageRefusal = result.Message; return null; }
        if (string.IsNullOrEmpty(result.DownloadUrl)) { LastWholePackageRefusal = UiLanguage.English ? "MirrorChyan did not provide a download URL." : "Mirror酱 没有给出下载地址。"; return null; }
        if (!string.Equals(result.Version, release.Version, StringComparison.Ordinal))
        {
            LastWholePackageRefusal = UiLanguage.English ? $"MirrorChyan offers {result.Version}, but the manifest lists {release.Version}." : $"Mirror酱 提供的是 {result.Version}，与清单版本 {release.Version} 不一致。";
            return null;
        }
        // Only a whole archive can stand in for a shard. An incremental answer is still a perfectly good
        // difference package, but it is not what was asked for here.
        if (result.UpdateType != MirrorChyanChannel.FullPackage)
        {
            LastWholePackageRefusal = UiLanguage.English ? $"MirrorChyan only offers a {result.UpdateType} package. It cannot provide the entire app." : $"Mirror酱 只提供了{result.UpdateType}包，不能用它补齐整个程序。";
            return null;
        }
        LastWholePackageRefusal = "";
        return new MirrorChyanPackage(result.DownloadUrl!, result.Version, result.UpdateType, result.Size, result.Sha256);
    }

    /// <summary>
    /// Fetches a resolved MirrorChyan URL. Exposed to the assembly so the opt-in live check exercises this
    /// exact transport - the host rules and the redirect that carries a time-limited key - rather than a
    /// second copy of it that could pass while the real one fails.
    /// </summary>
    internal Task<HttpResponseMessage> FetchMirrorAsync(Uri uri, CancellationToken ct) =>
        GetResponseAsync(uri, UpdateSignature.ValidateMirrorHost, MirrorChyanDownloadTimeout, ct);

    /// <summary>
    /// One MirrorChyan request, reduced to a result it can never throw out of.
    ///
    /// Deliberately not routed through <see cref="GetResponseAsync(Uri, CancellationToken)"/>: that path
    /// enforces the host list for URLs a *signed catalog* points at, and widening it to cover a mirror is
    /// exactly the coupling the contract forbids. A private request that answers a question nobody signed
    /// anything about is the safe shape.
    /// </summary>
    private async Task<MirrorChyanResult> QueryMirrorChyanAsync(Uri request, CancellationToken ct)
    {
        try
        {
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
            timeout.CancelAfter(MirrorChyanQueryTimeout);
            using var message = new HttpRequestMessage(HttpMethod.Get, request);
            message.Headers.UserAgent.ParseAdd("WWMAP-TOOLS/" + _build.AppVersion);
            using var response = await _http.SendAsync(message, HttpCompletionOption.ResponseContentRead, timeout.Token).ConfigureAwait(false);
            // The status is deliberately not checked: MirrorChyan reports business outcomes in the body, and
            // the ones that matter here arrive as failures - 7002 as 403, 8001 as 404 - each still carrying
            // the payload, sometimes including the versions, that the caller needs.
            var body = await response.Content.ReadAsStringAsync(timeout.Token).ConfigureAwait(false);
            return MirrorChyanChannel.Parse(body, _build.AppVersion);
        }
        catch (Exception ex) when (ex is HttpRequestException or OperationCanceledException or IOException)
        {
            return MirrorChyanChannel.Unreachable(ex.Message);
        }
    }

    public async Task SetAutoCheckEnabledAsync(bool enabled, CancellationToken ct = default)
    {
        EnsureAvailable();
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        _state.AutoCheckEnabled = enabled;
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
    }

    public async Task<UpdateCheckResult> CheckAsync(bool automatic = false, CancellationToken ct = default)
    {
        EnsureAvailable();
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        var now = _clock();
        if (automatic && (!_state.AutoCheckEnabled || (_state.LastAttempt is not null && now - _state.LastAttempt.Value < TimeSpan.FromHours(24))))
            return new UpdateCheckResult { Skipped = true, LastChecked = _state.LastAttempt, Message = (UiLanguage.English ? "The next automatic check is not due yet." : "尚未到自动检查时间。") };
        _state.LastAttempt = now;
        _state.LastError = "";
        _checkedEnvelope = null;
        LastCheckResult = null;
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        try
        {
            // The selection decides who answers this question, and it is the same answer the download half
            // will be held to. A mirror check that quietly consulted GitHub instead is what produced "有新版本"
            // followed by a download the mirror could not serve.
            if (DownloadSource == UpdateDownloadSource.MirrorChyan) return LastCheckResult = await CheckMirrorAsync(ct).ConfigureAwait(false);
            var read = await DownloadManifestAsync(ct).ConfigureAwait(false);
            var catalog = UpdateSignature.Verify(read.Bytes, _keys, _allowTestKeys);
            var notice = AcceptCatalog(catalog, read.Bytes);
            var result = MakeResult(catalog) with { StateNotice = notice ?? "", ManifestSource = DescribeManifestSource(read.Source) };
            await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
            _checkedEnvelope = read.Bytes;
            return LastCheckResult = result;
        }
        catch (Exception ex)
        {
            _state.LastError = ex is OperationCanceledException ? (UiLanguage.English ? "Update check canceled." : "更新检查已取消。") : ex.Message;
            await UpdateStorage.WriteAsync(_statePath, _state, CancellationToken.None).ConfigureAwait(false);
            throw;
        }
    }

    /// <summary>
    /// The check as the mirror source runs it.
    ///
    /// MirrorChyan's own endpoint decides whether a new version exists, because it is the thing that would
    /// carry the bytes: a player who selected the mirror wants the mirror's answer, and being told about a
    /// version the mirror does not have yet is the failure this source selection exists to remove.
    ///
    /// The signed catalog is read anyway, and not as a second opinion about the version. It is the file-level
    /// authority every install is held to - the mirror's package is only a bag of bytes, and what belongs in
    /// the program tree comes from the catalog's per-file records - and it is the only place map resources are
    /// described. So the two answers are compared, and only an exact match is offered as a program update:
    /// publishing writes the catalog first and uploads to the mirror second, which is why the mirror can be
    /// behind the catalog and never ahead of it.
    /// </summary>
    private async Task<UpdateCheckResult> CheckMirrorAsync(CancellationToken ct)
    {
        var cdk = _cdkProvider?.Invoke();
        var answer = await QueryMirrorChyanAsync(MirrorChyanChannel.BuildRequestUri(cdk, "v" + _build.AppVersion), ct).ConfigureAwait(false);
        // A free answer - no CDK - still carries the version, and a CDK problem is reported as itself: both are
        // answers from the selected source, and neither is a reason to go and ask a different one.
        if (answer.Error != MirrorChyanError.None) throw new InvalidDataException(answer.Message);
        var mirror = UpdateSignature.RequireVersion(answer.Version);
        var read = await DownloadManifestAsync(ct).ConfigureAwait(false);
        var catalog = UpdateSignature.Verify(read.Bytes, _keys, _allowTestKeys);
        var notice = AcceptCatalog(catalog, read.Bytes);
        _checkedEnvelope = read.Bytes;
        var result = MakeResult(catalog) with
        {
            StateNotice = notice ?? "",
            ManifestSource = DescribeManifestSource(read.Source),
            MirrorVersion = answer.Version,
        };
        var catalogVersion = UpdateSignature.RequireVersion(catalog.App.Version);
        if (mirror != catalogVersion)
        {
            // Nothing installable can be offered: the catalog describes one version, and its file records
            // cannot validate another one's files, so the mirror's copy of an older version could not be
            // verified even if it were downloaded. Saying that plainly - instead of offering the update and
            // failing at the download - is the whole point of choosing a source.
            result = result with
            {
                AppUpdate = null,
                MirrorBehind = true,
                Message = (mirror < catalogVersion
                        ? (UiLanguage.English ? $"MirrorChyan does not have {catalog.App.Version} yet. Its latest version is {answer.Version}. " : $"Mirror酱 还没有 {catalog.App.Version} 这一版（它现在最新是 {answer.Version}）。")
                        : (UiLanguage.English ? $"MirrorChyan offers {answer.Version}, which is newer than the official release {catalog.App.Version}. IMao will skip it for now. " : $"Mirror酱 给出的版本 {answer.Version} 比官方发布的 {catalog.App.Version} 还新，这次先忽略。"))
                    + (mirror < catalogVersion ? (UiLanguage.English ? "Switch to GitHub and check again to update now. " : "想马上更新，把下载源改成 GitHub 再检查一次。") : "")
                    + (result.RequiresAppUpgrade ? (UiLanguage.English ? "The new map resources require a newer app version." : "新地图资源需要新版程序。") : "")
                    + (result.Resource is not null ? (UiLanguage.English ? " Map resource updates can still be installed." : "地图资源更新照常可以安装。") : "")
            };
        }
        else if (result.AppUpdate is not null && string.IsNullOrWhiteSpace(cdk))
        {
            // The mirror can serve this version, but only to a CDK: the free answer says what exists, not where
            // to get it. Saying so here is what keeps the download button from looking broken.
            result = result with { Message = (UiLanguage.English ? $"IMao {catalog.App.Version} is available. Enter a MirrorChyan CDK to download it here." : $"发现新版程序 {catalog.App.Version}。填好 Mirror酱 CDK 就能从这里下载。") };
        }
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        return result;
    }

    /// <summary>
    /// Re-verifies the currently published manifest and rebases this client's anti-rollback record on
    /// it. This is the explicit, user-consented escape hatch for a channel whose sequence numbering
    /// was reset while this client still held a higher record: the signed manifest is still validated
    /// with the pinned key, but the local record stops blocking the published channel. The caller
    /// records the action in the update log.
    /// </summary>
    public async Task<UpdateCheckResult> RepairStateAsync(CancellationToken ct = default)
    {
        EnsureAvailable();
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        var read = await DownloadManifestAsync(ct).ConfigureAwait(false);
        var bytes = read.Bytes;
        var catalog = UpdateSignature.Verify(bytes, _keys, _allowTestKeys);
        var signed = JsonSerializer.Deserialize<SignedUpdateEnvelope>(bytes, UpdateJson.Options)!;
        // Only this channel's record is dropped, and the verified manifest becomes the new baseline
        // immediately below, so a repair can never leave an unverified or stale record behind.
        _state.Channels.Remove(signed.KeyId);
        _state.HighestSequence = 0;
        _state.HighestPayloadHash = "";
        StateConflictDetected = false;
        _state.LastAttempt = _clock();
        _state.LastError = "";
        var notice = AcceptCatalog(catalog, bytes);
        var result = MakeResult(catalog) with { StateNotice = notice ?? "", ManifestSource = DescribeManifestSource(read.Source) };
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        _checkedEnvelope = bytes;
        return LastCheckResult = result;
    }

    public async Task InstallAsync(IProgress<UpdateProgress>? progress = null, CancellationToken ct = default)
    {
        EnsureAvailable();
        if (_checkedEnvelope is null) throw new InvalidOperationException(UiLanguage.English ? "Check for updates first." : "请先检查更新。");
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        var catalog = UpdateSignature.Verify(_checkedEnvelope, _keys, _allowTestKeys);
        AcceptCatalog(catalog, _checkedEnvelope);
        var release = SelectCompatible(catalog) ?? throw new InvalidOperationException(UiLanguage.English ? "No compatible resource update is available for this app." : "没有与当前程序兼容的资源更新。");
        if (release.SnapshotId == _snapshots.Current.SnapshotId || release.Sequence <= _snapshots.Current.Sequence)
            throw new InvalidOperationException(UiLanguage.English ? "These resources are already the latest compatible version in this manifest." : "当前资源已经是此清单中的最新兼容版本。");
        await InstallReleaseAsync(release, null, progress, ct).ConfigureAwait(false);
    }

    /// <summary>
    /// The release this installation is running, or null before a successful check. The settings page needs
    /// it to list the regions with the sizes the publication actually declares.
    /// </summary>
    public ResourceRelease? CurrentRelease
    {
        get
        {
            if (_checkedEnvelope is null) return null;
            try { return InstalledRelease(UpdateSignature.Verify(_checkedEnvelope, _keys, _allowTestKeys)); }
            catch (Exception ex) when (ex is InvalidDataException or InvalidOperationException) { return null; }
        }
    }

    /// <summary>
    /// Installs only the named packages of the running release, which is what a player selecting one more
    /// region should pay for. Bundled copies are verified in place and never re-downloaded.
    /// </summary>
    public async Task EnsureInstalledAsync(IEnumerable<string> packageIds, IProgress<UpdateProgress>? progress = null, CancellationToken ct = default)
    {
        var wanted = new HashSet<string>(packageIds, StringComparer.Ordinal);
        if (wanted.Count == 0) return;
        foreach (var id in wanted) UpdateStorage.ValidateId(id);
        var damaged = new HashSet<string>(StringComparer.Ordinal);
        await using (var localGate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false))
        {
            if (await _snapshots.TryEnableLocalAsync(wanted, damaged, ct).ConfigureAwait(false)) return;
        }
        EnsureAvailable();
        if (_checkedEnvelope is null) await CheckAsync(automatic: false, ct).ConfigureAwait(false);
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        if (_checkedEnvelope is null) throw new InvalidOperationException(UiLanguage.English ? "Could not retrieve the resource manifest." : "无法取得资源发布清单。");
        var catalog = UpdateSignature.Verify(_checkedEnvelope, _keys, _allowTestKeys);
        AcceptCatalog(catalog, _checkedEnvelope);
        // The publication is what a download would come from, and it is deliberately optional here. The release
        // decides what can be downloaded, but not what can be switched on: a region whose copy is already on
        // this machine needs no publication entry to be activated, which is what lets a region the player
        // turned off be turned back on without any network at all.
        //
        // Requiring a compatible release up front is what once made that impossible. A resource line names the
        // oldest program it may run on, and the publisher defaults that to its own build version, so a line
        // published for a program newer than the one running refuses the whole client - even when every byte
        // the request needs is already on disk. A player on 2026.10.1.1 could not turn 今州 back on while the
        // published line was resources-2026.10.1.2, although that release shipped the very same packages.
        var release = CompatibleRelease(catalog);
        var plan = new List<PlannedPackage>();
        foreach (var id in wanted)
        {
            var offered = release?.Packages.FirstOrDefault(p => string.Equals(p.Id, id, StringComparison.Ordinal));
            if (offered is not null)
            {
                if (!ResourceSnapshotService.IsSelectable(new SnapshotPackage { Id = offered.Id, Version = offered.Version, Kind = offered.Kind }))
                    throw new InvalidDataException((UiLanguage.English ? "This required resource cannot be installed separately. " : "该资源包为必需资源，不能单独安装：") + id);
                plan.Add(new PlannedPackage(id, offered, null));
                continue;
            }
            // No publication offers it, so the copy on this machine is the whole story. It has to be on disk:
            // activating a package whose directory is gone would hand the host a snapshot it refuses, which
            // takes the whole resource set down with it.
            var local = _snapshots.Current.Packages.FirstOrDefault(p =>
                string.Equals(p.Id, id, StringComparison.Ordinal) && Directory.Exists(p.Directory));
            if (local is null || damaged.Contains(id)) throw new InvalidDataException(MissingRegionMessage(id, release));
            if (!ResourceSnapshotService.IsSelectable(local)) throw new InvalidDataException((UiLanguage.English ? "This required resource cannot be installed separately. " : "该资源包为必需资源，不能单独安装：") + id);
            plan.Add(new PlannedPackage(id, null, local));
        }
        // Required packages are never asked for by name, but a layout can still lack them locally; the
        // snapshot cannot load without them, so install them as part of whichever region is requested. They
        // only ever come from a publication: a client that cannot read one has nothing to install them from.
        if (release is not null)
            foreach (var package in release.Packages)
                if (!ResourceSnapshotService.IsSelectable(new SnapshotPackage { Id = package.Id, Version = package.Version, Kind = package.Kind }) &&
                    !plan.Any(p => string.Equals(p.Id, package.Id, StringComparison.Ordinal)))
                    plan.Add(new PlannedPackage(package.Id, package, null));
        var needed = new List<ResourcePackage>();
        var missing = new List<string>();
        foreach (var item in plan)
        {
            ct.ThrowIfCancellationRequested();
            if (item.Release is null) continue; // A local copy is already where it has to be.
            var target = PackageDirectory(item.Release);
            // A package that ships inside the program resolves to its installation copy, which is already
            // there; only the packages genuinely absent from this machine are downloaded.
            if (damaged.Contains(item.Id)) { needed.Add(item.Release); missing.Add(item.Id); continue; }
            if (FindBundled(item.Release) is not null) continue;
            if (Directory.Exists(target)) await VerifyInstalledAsync(target, item.Release, ct).ConfigureAwait(false);
            else { needed.Add(item.Release); missing.Add(item.Release.Id); }
        }
        // Ask before downloading: a player who selects a whole region wants to know it will not fit first.
        var requiredBytes = checked(needed.Sum(p => checked(p.Size + p.Files.Sum(f => f.Size))) + 64L * 1024 * 1024);
        if (needed.Count > 0 && _freeSpace() < requiredBytes) throw new IOException(UiLanguage.English ? "There is not enough disk space for the selected regions." : "磁盘空间不足，无法安装所选区域。");
        // Everything this request prepares, plus the required packages: an install rewrites the descriptor
        // for the release it stages, so the packages that make the snapshot loadable travel with it.
        var installSet = new HashSet<string>(plan.Where(item => item.Release is not null).Select(item => item.Id), StringComparer.Ordinal);
        // A download may fail or be cancelled. Commit the selection only after the files are in place.
        var activating = plan.Where(item => wanted.Contains(item.Id)).Select(item => item.Local ?? new SnapshotPackage
        {
            Id = item.Release!.Id, Version = item.Release.Version, Kind = item.Release.Kind,
            Directory = PackageDirectory(item.Release, damaged), Sha256 = item.Release.Sha256, Files = item.Release.Files
        }).ToList();
        if (needed.Count > 0)
        {
            var regions = new RegionInstall(installSet, missing.ToHashSet(StringComparer.Ordinal), damaged, activating);
            await InstallReleaseAsync(release!, null, progress, ct, regions).ConfigureAwait(false);
        }
        await _snapshots.AttachPackagesAsync(activating, ct).ConfigureAwait(false);
        // The install changed what is on disk, so the host view is recomputed from the expanded snapshot.
        await _snapshots.RefreshRuntimeViewAsync(ct).ConfigureAwait(false);
        progress?.Report(new UpdateProgress(UiLanguage.English ? "Regions ready. Restart IMao to apply the changes" : "区域已就绪，重启软件后生效", 0, 0));
    }

    /// <summary>
    /// Deselects packages and deletes their copies, which is the space-reclaiming action. A copy that ships
    /// inside the program is deleted like any other: the player owns the disk, and the region comes back by
    /// being downloaded again. Closing the program is what makes a shipped copy reappear.
    /// </summary>
    public async Task RemoveAsync(IEnumerable<string> packageIds, CancellationToken ct = default)
    {
        EnsureAvailable();
        var removable = await _snapshots.RemovePackagesAsync(packageIds, ct).ConfigureAwait(false);
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        foreach (var directory in removable)
        {
            ct.ThrowIfCancellationRequested();
            UpdateStorage.RejectLink(directory);
            if (Directory.Exists(directory)) Directory.Delete(directory, true);
            var receipt = directory + ".receipt.json";
            if (File.Exists(receipt)) File.Delete(receipt);
        }
    }

    /// <summary>
    /// The release this installation currently runs, so a per-region install or removal never crosses to a
    /// different resource version on its own.
    /// </summary>
    private ResourceRelease InstalledRelease(UpdateCatalog catalog) =>
        CompatibleRelease(catalog) ?? throw new InvalidOperationException(UiLanguage.English ? "No compatible resource update is available for this app." : "没有与当前程序兼容的资源更新。");

    /// <summary>
    /// The newest published release this program may run, or null when the channel offers none for it.
    ///
    /// Null is a state a client reaches without being broken: a resource line names the oldest program it
    /// runs on, and a line published for a newer program than the one installed refuses this client. A
    /// wholesale resource install does nothing without a release and stays refused, but an operation that
    /// only needs bytes already on this machine must ask this first and carry on when the answer is nothing.
    /// </summary>
    private ResourceRelease? CompatibleRelease(UpdateCatalog catalog)
    {
        var compatible = SelectCompatible(catalog);
        if (compatible is null) return null;
        if (compatible.SnapshotId == _snapshots.Current.SnapshotId) return compatible;
        // A bundled snapshot is the program's own resource set; the published release is the only
        // descriptor that carries per-region packages for it.
        if (_snapshots.Current.Bundled) return compatible;
        throw new InvalidOperationException(UiLanguage.English ? "The manifest does not list the current resource version. Check for updates first." : "当前资源版本不在更新清单中，请先检查更新。");
    }

    /// <summary>
    /// Why a region the player switched on cannot be switched on.
    ///
    /// "没有与当前程序兼容的资源更新" is true and useless: the file the player has to act on is the program, and
    /// a message about resources points at the update button that is not the one to press. The two causes are
    /// therefore named separately - nothing left to download from this channel, or a channel that refuses
    /// this program version. The second one must not claim the region is gone: its bytes are published, the
    /// client is simply too old to be handed them.
    /// </summary>
    private static string MissingRegionMessage(string packageId, ResourceRelease? release) => release is null
        ? (UiLanguage.English ? "This app is too old to download this region. Update IMao first. " : "当前程序版本过旧，更新渠道里没有它可用的资源发布，无法下载这个区域。请先把程序更新到最新版本再试：") + packageId
        : (UiLanguage.English ? "This region is unavailable locally and from the update channel. " : "这个区域本机没有副本，更新渠道也不提供，暂时无法启用：") + packageId;

    /// <summary>
    /// One package an install request has to account for: either a publication offers it, or the copy that is
    /// already on this machine is the whole story. Never both.
    /// </summary>
    private sealed record PlannedPackage(string Id, ResourcePackage? Release, SnapshotPackage? Local);

    public async Task ImportOfflineAsync(string zipPath, IProgress<UpdateProgress>? progress = null, CancellationToken ct = default)
    {
        EnsureAvailable();
        await using var gate = await UpdateStorage.LockAsync(_snapshots.Root, ct).ConfigureAwait(false);
        _state = LoadState();
        await using var input = new FileStream(zipPath, FileMode.Open, FileAccess.Read, FileShare.Read, 131072, FileOptions.Asynchronous | FileOptions.SequentialScan);
        using var zip = new ZipArchive(input, ZipArchiveMode.Read, leaveOpen: true);
        var entries = ReadArchiveEntries(zip);
        if (!entries.TryGetValue("update.json", out var manifest) || manifest.Length > UpdateSignature.MaxManifestBytes) throw new InvalidDataException(UiLanguage.English ? "The offline package has no valid signed manifest." : "离线包缺少有效的签名清单。");
        byte[] envelope;
        await using (var manifestInput = manifest.Open()) envelope = await ReadBoundedAsync(manifestInput, UpdateSignature.MaxManifestBytes, ct).ConfigureAwait(false);
        var catalog = UpdateSignature.Verify(envelope, _keys, _allowTestKeys);
        AcceptCatalog(catalog, envelope);
        var release = SelectCompatible(catalog) ?? throw new InvalidOperationException(UiLanguage.English ? "The offline package is incompatible with this app. Update IMao first." : "离线包与当前程序不兼容，请先升级程序。");
        if (release.Sequence <= _snapshots.Current.Sequence && release.SnapshotId != _snapshots.Current.SnapshotId) throw new InvalidDataException(UiLanguage.English ? "This offline package is older than the installed resources. Use local rollback instead." : "离线包版本早于当前资源，请使用本地回退功能。");
        var expected = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "update.json" };
        foreach (var package in release.Packages)
        {
            var name = "packages/" + package.Id + "-" + package.Version + ".zip";
            expected.Add(name);
            if (!entries.TryGetValue(name, out var packageEntry) || packageEntry.Length != package.Size) throw new InvalidDataException(UiLanguage.English ? "The offline package is incomplete or has an incorrect size." : "离线资源包不完整或文件大小不符。");
        }
        if (entries.Keys.Any(p => !expected.Contains(p))) throw new InvalidDataException(UiLanguage.English ? "The offline package contains undeclared files." : "离线资源包包含清单之外的文件。");
        // A complete offline set must validate in full, even when identical payloads can be reused locally.
        long verified = 0;
        var offlineTotal = release.Packages.Sum(p => p.Size);
        foreach (var package in release.Packages)
        {
            await using var packageInput = entries["packages/" + package.Id + "-" + package.Version + ".zip"].Open();
            await CopyVerifiedAsync(packageInput, Stream.Null, package.Size, package.Sha256,
                n => progress?.Report(new UpdateProgress(UiLanguage.English ? "Verifying offline resources" : "验证离线资源包", verified + n, offlineTotal)), ct).ConfigureAwait(false);
            verified += package.Size;
        }
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        await InstallReleaseAsync(release, entries, progress, ct).ConfigureAwait(false);
        LastCheckResult = MakeResult(catalog);
    }

    private UpdateCheckResult MakeResult(UpdateCatalog catalog)
    {
        var compatible = SelectCompatible(catalog);
        // A release that ships inside the running program is already present. Offering it would tell a
        // freshly installed build to download the same bytes it was installed with.
        var newer = compatible is not null && compatible.Sequence > _snapshots.Current.Sequence &&
            compatible.SnapshotId != _snapshots.Current.SnapshotId && !_snapshots.ShipsWithProgram(compatible) ? compatible : null;
        var app = UpdateSignature.RequireVersion(catalog.App.Version) > UpdateSignature.RequireVersion(_build.AppVersion) ? catalog.App : null;
        var upgradeRequired = compatible is null && catalog.Resources.Any(r => r.Sequence > _snapshots.Current.Sequence);
        return new UpdateCheckResult
        {
            Catalog = catalog, Resource = newer, AppUpdate = app, RequiresAppUpgrade = upgradeRequired, LastChecked = _state.LastAttempt,
            Message = upgradeRequired ? (UiLanguage.English ? "The new map resources require a newer app version." : "新地图资源需要新版程序。") : newer is not null ? (UiLanguage.English ? "A map resource update is available." : "发现可安装的地图资源更新。") : app is not null ? (UiLanguage.English ? "An app update is available." : "发现程序新版本。") : (UiLanguage.English ? "IMao and all compatible map resources are up to date." : "当前程序与兼容地图资源已是最新版本。")
        };
    }

    private ResourceRelease? SelectCompatible(UpdateCatalog catalog)
    {
        var appVersion = UpdateSignature.RequireVersion(_build.AppVersion);
        return catalog.Resources.Where(r => r.BaselineId == _build.BaselineId && UpdateSignature.RequireVersion(r.MinAppVersion) <= appVersion &&
                (r.MaxAppVersion is null || appVersion <= UpdateSignature.RequireVersion(r.MaxAppVersion)))
            .OrderByDescending(r => r.Sequence).FirstOrDefault();
    }

    /// <summary>
    /// Records the highest verified catalog per publishing channel. The record exists to stop a
    /// replayed, older catalog from freezing an installed client; it must never be able to lock a
    /// client out of a legitimate channel, which is what the previous single global counter did.
    /// Therefore a catalog that is not older than the running program re-syncs the record, and a
    /// republished manifest under the same sequence updates it in place. Returns a user-facing note
    /// when the record had to be re-synced, or null when it simply advanced.
    /// </summary>
    private string? AcceptCatalog(UpdateCatalog catalog, byte[] envelope)
    {
        var signed = JsonSerializer.Deserialize<SignedUpdateEnvelope>(envelope, UpdateJson.Options)!;
        var hash = Convert.ToHexString(SHA256.HashData(Convert.FromBase64String(signed.Payload)));
        if (!_state.Channels.TryGetValue(signed.KeyId, out var record))
        {
            record = new ChannelRecord();
            // Clients older than this version kept one global record that carries no channel
            // identity. The first verified catalog adopts it; every other channel starts at zero, so
            // a local test or preview channel can no longer poison the published one.
            if (_state.HighestSequence > 0 || _state.HighestPayloadHash.Length > 0)
            {
                record.Sequence = _state.HighestSequence;
                record.PayloadHash = _state.HighestPayloadHash;
            }
            _state.Channels[signed.KeyId] = record;
            _state.HighestSequence = 0;
            _state.HighestPayloadHash = "";
        }
        string? notice = null;
        if (record.Sequence > catalog.Sequence)
        {
            // The channel numbering restarted, or a release was withdrawn. Refusing an older *program*
            // line is the replay this record exists to stop; a catalog that is not older than the
            // running program cannot lower anything already installed, so the record is re-synced.
            if (UpdateSignature.RequireVersion(catalog.App.Version) < UpdateSignature.RequireVersion(_build.AppVersion))
            {
                StateConflictDetected = true;
                throw new InvalidDataException(UiLanguage.English ? "This manifest predates the current app and has a lower sequence number than the local record. If the maintainer reset the channel sequence, use Repair update state." : "拒绝旧清单：本机记录的最高清单序号高于该清单，且该清单早于当前程序版本。若维护者重置了渠道序号，请使用“修复更新状态”。");
            }
            notice = UiLanguage.English ? $"The update channel sequence was resynchronized from {record.Sequence} to {catalog.Sequence}." : $"更新渠道序号已从 {record.Sequence} 重新同步为 {catalog.Sequence}。";
        }
        else if (record.Sequence == catalog.Sequence && record.PayloadHash.Length > 0 && !hash.Equals(record.PayloadHash, StringComparison.Ordinal))
        {
            // Same sequence, different signed bytes: the channel republished that sequence. Both
            // payloads are authentic, and refusing here used to brick every client that had seen the
            // first bytes until a higher sequence appeared.
            notice = UiLanguage.English ? $"The contents of manifest sequence {catalog.Sequence} were resynchronized." : $"同一清单序号 {catalog.Sequence} 下的内容已重新同步。";
        }
        record.Sequence = catalog.Sequence;
        record.PayloadHash = hash;
        StateConflictDetected = false;
        return notice;
    }

    private sealed record RegionInstall(HashSet<string> Touched, HashSet<string> Needed, HashSet<string> Damaged, List<SnapshotPackage> Activating);

    private async Task InstallReleaseAsync(ResourceRelease release, Dictionary<string, ZipArchiveEntry>? offline, IProgress<UpdateProgress>? progress, CancellationToken ct, RegionInstall? regions = null)
    {
        UpdateStorage.RejectLink(_snapshots.Root);
        // A per-region install touches only the selected packages. A package that is not part of this
        // request is left exactly as it is, including one whose downloaded copy the player removed.
        var touched = regions is null ? release.Packages : release.Packages.Where(p => regions.Touched.Contains(p.Id)).ToList();
        var damaged = regions?.Damaged;
        var needed = new List<ResourcePackage>();
        foreach (var package in touched)
        {
            ct.ThrowIfCancellationRequested();
            var target = PackageDirectory(package, damaged);
            if (damaged?.Contains(package.Id) == true)
            {
                UpdateStorage.RejectLink(target);
                if (File.Exists(target + ".receipt.json")) VerifyReceipt(target, package);
                needed.Add(package);
                continue;
            }
            if (FindBundled(package) is not null)
            {
                // A bundled copy is verified in place only when this install actually rewrites the release;
                // refreshing one region must not require the program's own packages to be re-hashed.
                if (regions is null) await UpdateStorage.VerifyDirectoryAsync(target, package.Files, ct).ConfigureAwait(false);
            }
            else if (Directory.Exists(target))
            {
                if (regions is null) await VerifyInstalledAsync(target, package, ct).ConfigureAwait(false);
            }
            else if (regions is null || regions.Needed.Contains(package.Id)) needed.Add(package);
        }
        // The caller that tolerates an absent region has already asked about free space for the rest.
        if (regions is null)
        {
            var requiredBytes = checked(needed.Sum(p => checked(p.Size + p.Files.Sum(f => f.Size))) + 64L * 1024 * 1024);
            if (_freeSpace() < requiredBytes) throw new IOException(UiLanguage.English ? "There is not enough disk space to install the resource update safely." : "磁盘空间不足，无法安全安装资源更新。");
        }
        var work = Path.Combine(_snapshots.Root, "staging", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(work);
        long completed = 0;
        var total = needed.Sum(p => p.Size);
        try
        {
            foreach (var package in needed)
            {
                ct.ThrowIfCancellationRequested();
                var zipPath = Path.Combine(work, package.Id + ".zip");
                await using (var output = new FileStream(zipPath, FileMode.CreateNew, FileAccess.Write, FileShare.None, 131072, FileOptions.Asynchronous))
                {
                    if (offline is not null)
                    {
                        await using var source = offline["packages/" + package.Id + "-" + package.Version + ".zip"].Open();
                        await CopyVerifiedAsync(source, output, package.Size, package.Sha256, n => progress?.Report(new UpdateProgress(UiLanguage.English ? "Importing resources" : "导入资源", completed + n, total)), ct).ConfigureAwait(false);
                    }
                    else
                    {
                        using var response = await GetResponseAsync(new Uri(package.Url), ct).ConfigureAwait(false);
                        if (response.Content.Headers.ContentLength is long actualLength && actualLength != package.Size) throw new InvalidDataException(UiLanguage.English ? "The download size differs from the release manifest." : "下载文件长度与发布清单不符。");
                        await using var source = await response.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
                        await CopyVerifiedAsync(source, output, package.Size, package.Sha256, n => progress?.Report(new UpdateProgress(UiLanguage.English ? "Downloading resources" : "下载资源", completed + n, total)), ct).ConfigureAwait(false);
                    }
                }
                completed += package.Size;
                progress?.Report(new UpdateProgress(UiLanguage.English ? "Verifying and extracting resources" : "验证并解压资源", completed, total));
                var unpacked = Path.Combine(work, package.Id);
                await ExtractPackageAsync(zipPath, unpacked, package, ct).ConfigureAwait(false);
                var target = PackageDirectory(package, damaged);
                Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                UpdateStorage.RejectLink(Path.GetDirectoryName(target)!);
                ct.ThrowIfCancellationRequested();
                await UpdateStorage.WriteAsync(target + ".receipt.json", package, ct).ConfigureAwait(false);
                if (damaged?.Contains(package.Id) == true && Directory.Exists(target))
                {
                    // The new copy is verified. Keep the old cache recoverable until the swap succeeds.
                    var backup = Path.Combine(work, package.Id + ".previous");
                    await UpdateStorage.MoveDirectoryAsync(target, backup, ct).ConfigureAwait(false);
                    try { await UpdateStorage.MoveDirectoryAsync(unpacked, target, CancellationToken.None).ConfigureAwait(false); }
                    catch { await UpdateStorage.MoveDirectoryAsync(backup, target, CancellationToken.None).ConfigureAwait(false); throw; }
                }
                else await UpdateStorage.MoveDirectoryAsync(unpacked, target, ct).ConfigureAwait(false);
            }
            ct.ThrowIfCancellationRequested();
            if (regions is not null) await _snapshots.AttachPackagesAsync(regions.Activating, ct, enable: false).ConfigureAwait(false);
            // Every package in the snapshot must be present on disk, because the native host rejects the
            // whole resource set when one of them does not load. A full install cannot reach this point
            // with a missing copy; a per-region install can, so it narrows the snapshot to what exists.
            var available = new List<SnapshotPackage>();
            foreach (var p in release.Packages)
            {
                var target = PackageDirectory(p, damaged);
                if (FindBundled(p) is null && !Directory.Exists(target)) continue;
                available.Add(new SnapshotPackage
                {
                    Id = p.Id, Version = p.Version, Kind = p.Kind, Directory = target, Sha256 = p.Sha256, Files = p.Files
                });
            }
            if (available.Count(p => p.Kind == "map-data") != 1) throw new InvalidDataException(UiLanguage.English ? "The resource set has an invalid map data package." : "资源快照地图数据包无效。");
            var candidate = new ResourceSnapshot
            {
                FormatVersion = 2, MinAppVersion = release.MinAppVersion, MaxAppVersion = release.MaxAppVersion,
                SnapshotId = release.SnapshotId, Sequence = release.Sequence, BaselineId = release.BaselineId,
                BaselineRoot = _snapshots.Current.BaselineRoot, MapDataRoot = available.Single(p => p.Kind == "map-data").Directory,
                MapIconRoot = available.SingleOrDefault(p => p.Kind == "map-icons")?.Directory ?? "", Packages = available,
                MapFeatureRoot = available.SingleOrDefault(p => p.Kind == "map-features")?.Directory ?? ""
            };
            progress?.Report(new UpdateProgress(UiLanguage.English ? "Checking resource compatibility" : "检查资源兼容性", total, total));
            await _snapshots.StageAsync(candidate, ct, regions?.Activating.Select(p => p.Id)).ConfigureAwait(false);
            progress?.Report(new UpdateProgress(UiLanguage.English ? "Installation complete. Restart IMao to apply it" : "安装完成，重启软件后生效", total, total));
        }
        finally
        {
            // Delete only this transaction's generated scratch files. Installed packages are immutable and retained.
            try { if (Directory.Exists(work)) { UpdateStorage.RejectLink(work); Directory.Delete(work, true); } }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }

    // Rebind uses the cached copy first as well. A repaired region can legitimately exist in both places.
    private SnapshotPackage? FindBundled(ResourcePackage package) => Directory.Exists(CacheDirectory(package)) ? null :
        _snapshots.FindBundledPackage(new SnapshotPackage { Id = package.Id, Version = package.Version, Kind = package.Kind, Sha256 = package.Sha256, Files = package.Files });

    private string CacheDirectory(ResourcePackage package) => Path.Combine(_snapshots.Root, "packages", package.Id, package.Version);

    private string PackageDirectory(ResourcePackage package, HashSet<string>? damaged = null)
    {
        return damaged?.Contains(package.Id) == true ? CacheDirectory(package) : FindBundled(package)?.Directory ?? CacheDirectory(package);
    }

    private static async Task VerifyInstalledAsync(string directory, ResourcePackage package, CancellationToken ct)
    {
        UpdateStorage.RejectLink(directory);
        var manifestPath = directory + ".receipt.json";
        if (!File.Exists(manifestPath))
        {
            // Recover only a complete payload that exactly matches the newly verified signed descriptor.
            await UpdateStorage.VerifyDirectoryAsync(directory, package.Files, ct).ConfigureAwait(false);
            await UpdateStorage.WriteAsync(manifestPath, package, ct).ConfigureAwait(false);
        }
        VerifyReceipt(directory, package);
        await UpdateStorage.VerifyDirectoryAsync(directory, package.Files, ct).ConfigureAwait(false);
    }

    private static void VerifyReceipt(string directory, ResourcePackage package)
    {
        var manifestPath = directory + ".receipt.json";
        UpdateStorage.RejectLink(manifestPath);
        var existing = UpdateStorage.Read<ResourcePackage>(manifestPath);
        if (existing.Id != package.Id || existing.Version != package.Version || existing.Kind != package.Kind || existing.Size != package.Size || !existing.Sha256.Equals(package.Sha256, StringComparison.OrdinalIgnoreCase) ||
            !JsonSerializer.SerializeToUtf8Bytes(existing.Files, UpdateJson.Options).AsSpan().SequenceEqual(JsonSerializer.SerializeToUtf8Bytes(package.Files, UpdateJson.Options)))
            throw new InvalidDataException(UiLanguage.English ? "The same package version already exists with different contents. The maintainer must publish a new version." : "同一资源包版本已存在不同内容，请由维护者发布新版本。");
    }

    private static async Task ExtractPackageAsync(string zipPath, string directory, ResourcePackage package, CancellationToken ct)
    {
        using var zip = ZipFile.OpenRead(zipPath);
        var entries = ReadArchiveEntries(zip);
        if (entries.Count != package.Files.Count) throw new InvalidDataException(UiLanguage.English ? "The number of resource files differs from the manifest." : "资源包文件数与清单不一致。");
        Directory.CreateDirectory(directory);
        foreach (var file in package.Files)
        {
            ct.ThrowIfCancellationRequested();
            if (!entries.TryGetValue(file.Path, out var entry) || entry.Length != file.Size) throw new InvalidDataException(UiLanguage.English ? "A resource file is missing or has the wrong extracted size." : "资源包缺少文件或展开长度不符。");
            var path = UpdateStorage.SafeChild(directory, file.Path);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            await using var source = entry.Open();
            await using var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None, 131072, FileOptions.Asynchronous);
            await CopyVerifiedAsync(source, output, file.Size, file.Sha256, null, ct).ConfigureAwait(false);
        }
    }

    private static Dictionary<string, ZipArchiveEntry> ReadArchiveEntries(ZipArchive zip)
    {
        if (zip.Entries.Count > 100001) throw new InvalidDataException(UiLanguage.English ? "The resource archive contains too many entries." : "资源压缩包条目过多。");
        var entries = new Dictionary<string, ZipArchiveEntry>(StringComparer.OrdinalIgnoreCase);
        var allNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var entry in zip.Entries)
        {
            var isDirectory = entry.FullName.EndsWith('/');
            var name = isDirectory ? entry.FullName[..^1] : entry.FullName;
            UpdateStorage.ValidateRelativePath(name);
            if (!allNames.Add(name)) throw new InvalidDataException(UiLanguage.English ? "The resource archive contains duplicate paths." : "资源压缩包包含重复路径。");
            var unixType = (entry.ExternalAttributes >> 16) & 0xF000;
            if (unixType != 0 && unixType != 0x8000 && unixType != 0x4000 || (entry.ExternalAttributes & (int)FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException(UiLanguage.English ? "The resource archive cannot contain links or special files." : "资源压缩包不能包含链接或特殊文件。");
            if (isDirectory)
            {
                if (entry.Length != 0) throw new InvalidDataException(UiLanguage.English ? "The resource archive contains an invalid folder entry." : "资源压缩包目录条目无效。");
                continue;
            }
            if (unixType == 0x4000) throw new InvalidDataException(UiLanguage.English ? "The resource archive contains an invalid folder type." : "资源压缩包目录类型无效。");
            entries.Add(name, entry);
        }
        return entries;
    }

    /// <summary>
    /// Reads the signed envelope from the first source that answers, in order.
    ///
    /// A source is skipped only when it could not be reached or refused to serve. Everything else - a
    /// redirect to a host we do not read from, a response that is too large, or bytes that do not verify -
    /// stops the whole check instead of quietly handing over to the next source. Those are integrity
    /// signals, and a mirror is only ever needed for reachability, never to paper over a source that
    /// answered wrongly. The last source's failure is deliberately not caught, so with a single
    /// configured source the caller sees exactly the error it always saw.
    /// </summary>
    private async Task<ManifestRead> DownloadManifestAsync(CancellationToken ct)
    {
        for (var index = 0; index < Sources.Length; index++)
        {
            var isLast = index == Sources.Length - 1;
            byte[] bytes;
            try { bytes = await FetchManifestAsync(Sources[index], isLast, ct).ConfigureAwait(false); }
            catch (Exception ex) when (!isLast && IsUnreachable(ex)) { continue; }
            UpdateSignature.Verify(bytes, _keys, _allowTestKeys);
            return new ManifestRead(bytes, Sources[index]);
        }
        throw new InvalidDataException(UiLanguage.English ? "No usable update manifest source is configured." : "没有配置可用的更新清单来源。");
    }

    /// <summary>The envelope and the source that served it, so the interface can name where an answer came from.</summary>
    private readonly record struct ManifestRead(byte[] Bytes, Uri Source);

    /// <summary>A short, stable name for one configured manifest source, for the interface to show.</summary>
    public static string DescribeManifestSource(Uri source) => source.Host.ToLowerInvariant() switch
    {
        "raw.githubusercontent.com" => "GitHub",
        "gitee.com" => "Gitee",
        var host => host,
    };

    /// <summary>
    /// How long a connectivity probe waits for one source. Short on purpose: this answers "can I reach it",
    /// and a player watching a spinner is not waiting for a download.
    /// </summary>
    private static readonly TimeSpan SourceProbeTimeout = TimeSpan.FromSeconds(8);

    /// <summary>
    /// Asks every place a *program package* can come from whether it can serve this installation, for the
    /// settings page's connectivity row. The signed channel's manifest sources are not among them: one of those
    /// is a manifest mirror, and a row about where the bytes come from has no business reporting on where the
    /// catalogue was read. Each probe is independent and none of them throws.
    /// </summary>
    public async Task<IReadOnlyList<SourceProbe>> ProbeSourcesAsync(CancellationToken ct = default) =>
        [await ProbeGitHubPackageAsync(ct).ConfigureAwait(false), await ProbeMirrorAsync(ct).ConfigureAwait(false)];

    /// <summary>
    /// The package a fallback download would actually fetch: the one the signed catalog names, when a check has
    /// already produced a catalog, and GitHub's canonical host until then. Probing the real address matters,
    /// because "GitHub is reachable" and "this release's archive is reachable" are different questions.
    /// </summary>
    private Uri GitHubPackageProbeTarget()
    {
        try
        {
            if (_checkedEnvelope is not null)
            {
                var catalog = UpdateSignature.Verify(_checkedEnvelope, _keys, _allowTestKeys);
                if (catalog.App.Package is { } package && Uri.TryCreate(package.Url, UriKind.Absolute, out var url)) return url;
            }
        }
        catch (Exception ex) when (ex is InvalidDataException or InvalidOperationException) { }
        return StableUri;
    }

    private async Task<SourceProbe> ProbeGitHubPackageAsync(CancellationToken ct)
    {
        var target = GitHubPackageProbeTarget();
        var clock = Stopwatch.StartNew();
        try
        {
            // Headers only, and through the signed catalog's host rules because that is where this address came
            // from when a check has run.
            using var response = await GetResponseAsync(target, UpdateSignature.ValidateResponseUri, SourceProbeTimeout, ct).ConfigureAwait(false);
            clock.Stop();
            var detail = target == StableUri
                ? (UiLanguage.English ? "GitHub is reachable. Check for updates to test the download link for this release." : "可以连上 GitHub（还没检查更新，检查后才测得到这一版的地址）。")
                : (UiLanguage.English ? "Connected. This release is available to download." : "可以连上，能下载这一版的更新。");
            return new SourceProbe("GitHub", (UiLanguage.English ? "App downloads" : "程序下载"), true, detail, clock.ElapsedMilliseconds);
        }
        catch (Exception ex) when (ex is HttpRequestException or TimeoutException or IOException or InvalidDataException or OperationCanceledException)
        {
            clock.Stop();
            return new SourceProbe("GitHub", (UiLanguage.English ? "App downloads" : "程序下载"), false, ex.Message, clock.ElapsedMilliseconds);
        }
    }

    private async Task<SourceProbe> ProbeMirrorAsync(CancellationToken ct)
    {
        var cdk = _cdkProvider?.Invoke();
        var configured = !string.IsNullOrWhiteSpace(cdk);
        var clock = Stopwatch.StartNew();
        var result = await QueryMirrorChyanAsync(MirrorChyanChannel.BuildRequestUri(configured ? cdk : null, "v" + _build.AppVersion), ct).ConfigureAwait(false);
        clock.Stop();
        if (result.Error == MirrorChyanError.None)
        {
            if (!configured) return new SourceProbe(UiLanguage.English ? "MirrorChyan" : "Mirror酱", (UiLanguage.English ? "App downloads" : "程序下载"), null, (UiLanguage.English ? "Connected. Enter a CDK to download from this source." : "可以连上，但还没有 CDK，不能从这里下载。"), clock.ElapsedMilliseconds);
            var expiry = result.CdkExpiresAt is { } until ? (UiLanguage.English ? $", expires {until.ToLocalTime():yyyy-MM-dd}" : $"，到期 {until.ToLocalTime():yyyy-MM-dd}") : "";
            var detail = UiLanguage.English ? $"Connected. The CDK is valid{expiry}." : $"可以连上，CDK 有效{expiry}。";
            return new SourceProbe(UpdateDownloadSourceText.Name(UpdateDownloadSource.MirrorChyan), UiLanguage.English ? "App downloads" : "程序下载", true, detail, clock.ElapsedMilliseconds);
        }
        // A CDK the service rejected is an answer from a reachable service, but it still cannot serve this
        // installation, which is what the row is about.
        return new SourceProbe(UiLanguage.English ? "MirrorChyan" : "Mirror酱", (UiLanguage.English ? "App downloads" : "程序下载"), false, result.Message, clock.ElapsedMilliseconds);
    }

    /// <summary>A source that could not be reached or refused to serve, which is the only reason to try another one.</summary>
    private static bool IsUnreachable(Exception ex) => ex is HttpRequestException or TimeoutException or IOException;

    private async Task<byte[]> FetchManifestAsync(Uri source, bool isLast, CancellationToken ct)
    {
        // Only a source that has another source behind it is worth cutting short: the next source keeps
        // the check alive, whereas shortening the final attempt would turn a slow-but-working link into
        // a failure. With a single source configured this is exactly the previous 30 second timeout.
        var responseTimeout = TimeSpan.FromSeconds(isLast ? 30 : 12);
        using var response = await GetResponseAsync(source, UpdateSignature.ValidateManifestHost, responseTimeout, ct).ConfigureAwait(false);
        if (response.Content.Headers.ContentLength > UpdateSignature.MaxManifestBytes) throw new InvalidDataException(UiLanguage.English ? "The update manifest is too large." : "更新清单过大。");
        await using var stream = await response.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
        return await ReadBoundedAsync(stream, UpdateSignature.MaxManifestBytes, ct).ConfigureAwait(false);
    }

    private Task<HttpResponseMessage> GetResponseAsync(Uri uri, CancellationToken ct) =>
        GetResponseAsync(uri, UpdateSignature.ValidateResponseUri, TimeSpan.FromSeconds(30), ct);

    private async Task<HttpResponseMessage> GetResponseAsync(Uri uri, Action<Uri?> allow, TimeSpan responseTimeout, CancellationToken ct)
    {
        for (var redirects = 0; redirects < 6; redirects++)
        {
            allow(uri);
            using var request = new HttpRequestMessage(HttpMethod.Get, uri);
            request.Headers.UserAgent.ParseAdd("WWMAP-TOOLS/" + _build.AppVersion);
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
            timeout.CancelAfter(responseTimeout);
            HttpResponseMessage response;
            try { response = await _http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, timeout.Token).ConfigureAwait(false); }
            catch (OperationCanceledException ex) when (!ct.IsCancellationRequested) { throw new TimeoutException(UiLanguage.English ? "The connection or download request timed out. Try again." : "连接或等待下载响应超时，请重试。", ex); }
            try
            {
                allow(response.RequestMessage?.RequestUri);
                if (response.StatusCode is HttpStatusCode.MovedPermanently or HttpStatusCode.Redirect or HttpStatusCode.RedirectMethod or HttpStatusCode.TemporaryRedirect or HttpStatusCode.PermanentRedirect)
                {
                    var location = response.Headers.Location ?? throw new InvalidDataException(UiLanguage.English ? "The download redirect has no destination." : "下载重定向缺少地址。");
                    uri = location.IsAbsoluteUri ? location : new Uri(uri, location);
                    response.Dispose();
                    continue;
                }
                response.EnsureSuccessStatusCode();
                return response;
            }
            catch { response.Dispose(); throw; }
        }
        throw new InvalidDataException(UiLanguage.English ? "Too many download redirects." : "下载重定向次数过多。");
    }

    private static async Task<byte[]> ReadBoundedAsync(Stream input, int limit, CancellationToken ct)
    {
        using var output = new MemoryStream();
        var buffer = new byte[65536];
        while (true)
        {
            var count = await ReadWithTimeoutAsync(input, buffer, ct).ConfigureAwait(false);
            if (count == 0) break;
            if (output.Length + count > limit) throw new InvalidDataException(UiLanguage.English ? "The update manifest exceeds the size limit." : "更新清单超过大小限制。");
            output.Write(buffer, 0, count);
        }
        return output.ToArray();
    }

    private static async Task CopyVerifiedAsync(Stream input, Stream output, long length, string hash, Action<long>? progress, CancellationToken ct)
    {
        using var digest = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        var buffer = new byte[131072];
        long copied = 0;
        while (true)
        {
            var count = await ReadWithTimeoutAsync(input, buffer, ct).ConfigureAwait(false);
            if (count == 0) break;
            copied = checked(copied + count);
            if (copied > length) throw new InvalidDataException(UiLanguage.English ? "The resource transfer exceeds the size in the manifest." : "资源流长度超过清单限制。");
            digest.AppendData(buffer, 0, count);
            await output.WriteAsync(buffer.AsMemory(0, count), ct).ConfigureAwait(false);
            progress?.Invoke(copied);
        }
        if (copied != length || !Convert.ToHexString(digest.GetHashAndReset()).Equals(hash, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException(UiLanguage.English ? "The resource download is incomplete or its hash does not match." : "资源文件下载不完整或哈希校验失败。");
    }

    private static async ValueTask<int> ReadWithTimeoutAsync(Stream input, byte[] buffer, CancellationToken ct)
    {
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
        timeout.CancelAfter(TimeSpan.FromSeconds(60));
        try { return await input.ReadAsync(buffer.AsMemory(), timeout.Token).ConfigureAwait(false); }
        catch (OperationCanceledException ex) when (!ct.IsCancellationRequested) { throw new TimeoutException(UiLanguage.English ? "The resource transfer timed out. Try again." : "资源传输长时间没有响应，请重试。", ex); }
    }

    public void Dispose() { if (_ownsHttp) _http.Dispose(); }

    private void EnsureAvailable()
    {
        if (!string.IsNullOrEmpty(_initializationError)) throw new InvalidOperationException(_initializationError);
    }

    private UpdaterState LoadState()
    {
        try
        {
            var state = UpdateStorage.Read<UpdaterState>(_statePath);
            state.EnsureChannels();
            if (state.HighestSequence < 0 || (state.HighestSequence > 0 && !UpdateSignature.IsHash(state.HighestPayloadHash))) throw new InvalidDataException(UiLanguage.English ? "Invalid manifest sequence state." : "清单序号状态无效。");
            foreach (var (keyId, record) in state.Channels)
            {
                if (string.IsNullOrEmpty(keyId) || keyId.Length > 100 || record is null || record.Sequence < 0 ||
                    (record.Sequence > 0 && !UpdateSignature.IsHash(record.PayloadHash)))
                    throw new InvalidDataException(UiLanguage.English ? "Invalid manifest sequence state." : "清单序号状态无效。");
            }
            return state;
        }
        catch (Exception ex) when (ex is JsonException or InvalidDataException or IOException or UnauthorizedAccessException)
        {
            throw new InvalidDataException(UiLanguage.English ? "IMao cannot read the update state. Online updates are disabled to preserve rollback protection. Keep update-state.json and contact support." : "更新状态无法读取，已停用在线更新以保留清单防回退记录。请保留 update-state.json 并联系维护者修复。", ex);
        }
    }

    private sealed class UpdaterState
    {
        public bool AutoCheckEnabled { get; set; } = true;
        /// <summary>
        /// The source the player picked under 下载源管理, as <see cref="UpdateDownloadSourceText.Id"/>. Absent
        /// (or unreadable) means they never picked one, which is not the same as having picked GitHub: the
        /// reader falls back to the transport this installation was already using, so an update to this version
        /// does not quietly move anyone off the mirror they paid for, while a choice of GitHub stays chosen.
        /// </summary>
        public string? DownloadSource { get; set; }
        public DateTimeOffset? LastAttempt { get; set; }
        public string LastError { get; set; } = "";
        // One global record written by clients older than per-channel records. It carries no channel
        // identity, so the first verified catalog adopts it into Channels; it remains readable only
        // so an existing update-state.json keeps loading.
        public long HighestSequence { get; set; }
        public string HighestPayloadHash { get; set; } = "";
        public Dictionary<string, ChannelRecord> Channels { get; set; } = new(StringComparer.Ordinal);

        public void EnsureChannels()
        {
            if (Channels is null) Channels = new(StringComparer.Ordinal);
        }
    }

    private sealed class ChannelRecord
    {
        public long Sequence { get; set; }
        public string PayloadHash { get; set; } = "";
    }
}
