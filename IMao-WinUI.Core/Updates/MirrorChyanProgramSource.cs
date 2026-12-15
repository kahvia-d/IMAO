#nullable enable
using System.IO.Compression;

namespace IMao_WinUI.Core.Updates;

/// <summary>
/// Provides program files from the package MirrorChyan serves for the release being installed.
///
/// The archive is never trusted and never has to be. It is treated as a bag of candidate files: only paths
/// the signed catalog declares are taken out of it, each one is held to the size and SHA-256 that catalog
/// recorded, and everything else the archive contains is ignored - including the control file an
/// incremental package carries to describe itself. Whatever it does not provide is downloaded from the
/// signed shards as usual, and the assembled directory still has to satisfy the catalog exactly.
///
/// That is why nothing here verifies the archive itself. MirrorChyan's whole package is byte-for-byte our
/// published archive, but the incremental one is assembled by MirrorChyan from two of them, so its digest
/// matches nothing we ever signed. The per-file records are what make a foreign archive safe to read.
/// </summary>
public sealed class MirrorChyanProgramSource : IProgramFileSupplier
{
    private readonly MirrorChyanPackage _package;
    private readonly Func<Uri, CancellationToken, Task<HttpResponseMessage>> _fetch;
    private readonly string _scratchDirectory;
    private readonly IProgress<UpdateProgress>? _progress;

    /// <param name="fetch">
    /// How to reach the URL. Supplied by the caller so the transport - the mirror host rules and the
    /// redirect that carries a time-limited key - stays in one place instead of being reimplemented here.
    /// </param>
    public MirrorChyanProgramSource(MirrorChyanPackage package,
        Func<Uri, CancellationToken, Task<HttpResponseMessage>> fetch, string scratchDirectory, IProgress<UpdateProgress>? progress = null)
    {
        _package = package;
        _fetch = fetch;
        _scratchDirectory = scratchDirectory;
        _progress = progress;
    }

    /// <summary>
    /// How many files the last <see cref="SupplyAsync"/> actually handed over, so the caller can describe the
    /// transport truthfully. Zero means the mirror contributed nothing and the signed shards did the work.
    /// </summary>
    public int SuppliedCount { get; private set; }

    /// <summary>
    /// Why the last <see cref="SupplyAsync"/> handed nothing over, in one line, or empty when it delivered files
    /// or was never run.
    ///
    /// Every refusal here is silent on purpose: MirrorChyan is an alternative to the signed download and never a
    /// requirement for it, so the player must not be interrupted by a second channel failing. But silent may only
    /// mean "nothing is asked of the player" - not "the reason is unrecoverable". Without this, an update that
    /// fell back to the shards could only be explained by inference from a scratch directory's timestamp.
    /// </summary>
    public string LastRefusal { get; private set; } = "";

    public async Task<IReadOnlySet<string>> SupplyAsync(ProgramPackage package, string app, CancellationToken ct)
    {
        SuppliedCount = 0;
        LastRefusal = "";
        var supplied = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var candidates = new List<string>();
        var archive = Path.Combine(_scratchDirectory, "mirrorchyan-" + Guid.NewGuid().ToString("N") + ".zip");
        try
        {
            if (!Uri.TryCreate(_package.Url, UriKind.Absolute, out var uri))
            {
                LastRefusal = UiLanguage.English ? "The mirror supplied an invalid download URL." : "镜像给出的下载地址无法解析。";
                return supplied;
            }
            var expected = package.Files.ToDictionary(f => f.Path, StringComparer.OrdinalIgnoreCase);
            // The archive's own length is not signed, so the ceiling that means anything is the tree it
            // could possibly produce: a zip cannot be meaningfully larger than what is inside it.
            var ceiling = package.Files.Sum(f => f.Size) + 16L * 1024 * 1024;
            // The advertised size is not signed either, so it is only ever used to draw a bar: the ceiling above
            // and the per-file records are what decide safety.
            var advertised = _package.Size is long size and > 0 ? size : 0;
            _progress?.Report(new UpdateProgress(DownloadStage, 0, advertised, SourceName));
            Directory.CreateDirectory(_scratchDirectory);
            using (var response = await _fetch(uri, ct).ConfigureAwait(false))
            {
                // The body is streamed rather than buffered, so its length is known from the headers before the
                // first byte lands - which is what turns this stage from "downloading" into "37 of 86 MB".
                var total = response.Content.Headers.ContentLength is long length and > 0 ? length : advertised;
                await using var input = await response.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
                await using var output = new FileStream(archive, FileMode.CreateNew, FileAccess.Write, FileShare.None, 131072, FileOptions.Asynchronous);
                await CopyAsync(input, output, ceiling, total, ct).ConfigureAwait(false);
            }
            using var zip = ZipFile.OpenRead(archive);
            var entries = ProgramPackageValidation.ReadArchiveEntries(zip, expected, ProgramPackageValidation.ArchiveScope.Partial);
            // A package that said it was the whole archive and turns out not to be gets no benefit of the
            // doubt; the signed shards are the better answer.
            if (_package.IsWholePackage && entries.Count != expected.Count)
            {
                LastRefusal = UiLanguage.English ? $"The mirror offered a full package, but it contains only {entries.Count} of {expected.Count} required files." : $"镜像自称提供完整包，但压缩包只有 {entries.Count}/{expected.Count} 个清单文件。";
                return supplied;
            }
            var provided = package.Files.Where(f => entries.ContainsKey(f.Path)).ToList();
            if (provided.Count == 0)
            {
                LastRefusal = UiLanguage.English ? "The archive contains no files listed in the signed manifest." : "镜像的压缩包里没有签名清单中的任何文件。";
                return supplied;
            }
            // Recorded before extracting, so a failure part-way through can undo everything this source may
            // have touched. The fallback writes into the same directory with CreateNew, which a leftover file
            // would break.
            candidates.AddRange(provided.Select(f => f.Path));
            _progress?.Report(new UpdateProgress(UiLanguage.English ? "Verifying files from MirrorChyan" : "校验 Mirror酱提供的文件", 0, provided.Count, SourceName));
            await ProgramPackageValidation.ExtractEntriesAsync(app, provided, entries, ct).ConfigureAwait(false);
            _progress?.Report(new UpdateProgress(UiLanguage.English ? "Verifying files from MirrorChyan" : "校验 Mirror酱提供的文件", provided.Count, provided.Count, SourceName));
            foreach (var path in candidates) supplied.Add(path);
            SuppliedCount = supplied.Count;
            return supplied;
        }
        catch (Exception ex) when (ex is IOException or InvalidDataException or HttpRequestException or TimeoutException or UnauthorizedAccessException
            || (ex is OperationCanceledException && !ct.IsCancellationRequested))
        {
            LastRefusal = ex.GetType().Name + (UiLanguage.English ? " — " : "：") + ex.Message;
            RollBack(app, candidates);
            return new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        }
        finally { TryDelete(archive); }
    }

    /// <summary>
    /// How long the body may go without delivering a byte before the mirror is given up on. The HTTP timeout
    /// only covers reaching the first byte, so a CDN that stalls half way through a gigabyte would otherwise
    /// leave the update sitting at "从 Mirror酱下载新版程序" until the player cancels it.
    /// </summary>
    private static readonly TimeSpan StallTimeout = TimeSpan.FromSeconds(45);

    /// <summary>What the progress display attributes everything this source does to.</summary>
    private static string SourceName => UiLanguage.English ? "MirrorChyan" : "Mirror酱";

    /// <summary>
    /// Says which kind of download is moving: the small one that carries only what changed is the normal case,
    /// and a whole program package only arrives while MirrorChyan is still assembling the small one.
    /// </summary>
    private string DownloadStage => _package.IsWholePackage ? (UiLanguage.English ? "Downloading the full app from MirrorChyan" : "从 Mirror酱下载完整程序包") : (UiLanguage.English ? "Downloading updates from MirrorChyan" : "从 Mirror酱下载更新文件");

    private async Task CopyAsync(Stream input, Stream output, long ceiling, long total, CancellationToken ct)
    {
        var buffer = new byte[131072];
        long copied = 0;
        using var watchdog = CancellationTokenSource.CreateLinkedTokenSource(ct);
        while (true)
        {
            var count = await ReadAsync(input, buffer, watchdog, ct).ConfigureAwait(false);
            if (count == 0) break;
            copied = checked(copied + count);
            if (copied > ceiling) throw new InvalidDataException(UiLanguage.English ? "The MirrorChyan package exceeds the size limit." : "Mirror酱 的包超过了它可能的大小上限。");
            await output.WriteAsync(buffer.AsMemory(0, count), ct).ConfigureAwait(false);
            // Reported per read, exactly like the signed transport: the page throttles what it repaints, and a
            // stage that reports nothing is a stage the player cannot tell apart from a hang.
            _progress?.Report(new UpdateProgress(DownloadStage, copied, total, SourceName));
        }
        if (copied == 0) throw new InvalidDataException(UiLanguage.English ? "MirrorChyan returned an empty package." : "Mirror酱 返回了空包。");
    }

    /// <summary>
    /// One read that has to deliver within <see cref="StallTimeout"/>. The clock is re-armed before every read,
    /// so it measures silence rather than total duration and a slow but working download is never cut short.
    /// A stall surfaces as a <see cref="TimeoutException"/>, which the caller treats like any other refusal:
    /// what the bag wrote is rolled back and the signed shards carry the update.
    /// </summary>
    private static async Task<int> ReadAsync(Stream input, byte[] buffer, CancellationTokenSource watchdog, CancellationToken ct)
    {
        watchdog.CancelAfter(StallTimeout);
        try { return await input.ReadAsync(buffer, watchdog.Token).ConfigureAwait(false); }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested)
        { throw new TimeoutException(UiLanguage.English ? "The MirrorChyan download stalled." : "Mirror酱 的下载停住不动了。"); }
    }

    /// <summary>
    /// Removes whatever this source wrote, so the signed transport can take the same paths over. Only paths
    /// this source chose to write are touched, and a file that never landed is simply absent.
    /// </summary>
    private static void RollBack(string app, List<string> paths)
    {
        foreach (var path in paths)
        {
            try
            {
                var target = UpdateStorage.SafeChild(app, path);
                if (File.Exists(target)) File.Delete(target);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }

    private static void TryDelete(string path)
    {
        try { if (File.Exists(path)) File.Delete(path); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}
