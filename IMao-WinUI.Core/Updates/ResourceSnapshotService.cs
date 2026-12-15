#nullable enable
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.Json;

namespace IMao_WinUI.Core.Updates;

/// <summary>Fixes one snapshot for the lifetime of this process. Installation never changes Current.</summary>
public sealed class ResourceSnapshotService
{
    /// <summary>Package kinds that cannot be deselected. Their roots define where the client reads maps from.</summary>
    public static readonly string[] RequiredKinds = ["map-data", "map-icons", "map-features"];
    /// <summary>Package kinds the player may select per region. Only whole packages can be toggled.</summary>
    public static readonly string[] SelectableKinds = ["tile"];

    private readonly ResourceSnapshot _bundled;
    private readonly Version _appVersion;
    private readonly Func<string, CancellationToken, Task>? _preflight;
    private readonly string _coreHostPath;
    private readonly string _statePath;
    private readonly string _selectionPath;
    private ActivationState _state = new();
    private PackageSelection _selection = new();
    private string? _attemptToken;
    private string _selectedStoredPath = "";
    private bool _initialized;

    public ResourceSnapshotService(string root, ResourceSnapshot bundledSnapshot, string appVersion, Func<string, CancellationToken, Task>? preflight = null, string? coreHostPath = null)
    {
        Root = Path.GetFullPath(root);
        _appVersion = UpdateSignature.RequireVersion(appVersion);
        _bundled = bundledSnapshot with { Bundled = true };
        _preflight = preflight;
        _coreHostPath = coreHostPath ?? "";
        _statePath = Path.Combine(Root, "activation.json");
        _selectionPath = Path.Combine(Root, "selection.json");
        Current = _bundled;
        CurrentRuntimeSnapshot = _bundled;
    }

    public string Root { get; }
    public ResourceSnapshot Bundled => _bundled;
    /// <summary>The signed snapshot with every package it offers, whether or not the player selected it.</summary>
    public ResourceSnapshot Current { get; private set; }
    /// <summary>
    /// Exactly what the native host is given: <see cref="Current"/> narrowed to the selected packages.
    /// A deselectable package that is not selected never reaches the host, so neither the runtime gate
    /// (any registered package must load) nor its directory has to exist.
    /// </summary>
    public ResourceSnapshot CurrentRuntimeSnapshot { get; private set; }
    /// <summary>
    /// The file handed to CoreHost: <see cref="CurrentRuntimeSnapshot"/> written with absolute paths, or
    /// the descriptor itself when it is already byte-identical to what the host should read.
    /// </summary>
    public string CurrentPath { get; private set; } = "";
    /// <summary>
    /// Package ids the player deselected for the snapshot that will run after the next restart. Never
    /// contains a required package.
    /// </summary>
    public IReadOnlyList<string> DeselectedPackageIds => DeselectedFor(PendingOrDefault());
    public bool CanResume => _initialized && _state.Attempt is null && _state.ActivePath == _selectedStoredPath;
    public bool HasPending => !string.IsNullOrEmpty(_state.PendingPath);
    public bool CanRollback => !string.IsNullOrEmpty(_state.PreviousPath) && _state.PreviousPath != _state.ActivePath;
    public string LastNotice { get; private set; } = "";
    /// <summary>
    /// Why the active snapshot was refused, when it was. The user-facing notice stays friendly, but a
    /// diagnosis must not be thrown away: "recovered the bundled resources" hides which check failed.
    /// </summary>
    public string LastFailure { get; private set; } = "";

    // A new shell for a live core is not a program restart. In particular it must
    // neither try a pending resource update nor sweep the active runtime snapshot.
    public async Task ResumeAsync(string descriptorName, CancellationToken ct = default)
    {
        await using var gate = await UpdateStorage.LockAsync(Root, ct).ConfigureAwait(false);
        if (_initialized) throw new InvalidOperationException(UiLanguage.English ? "The resource session has already started." : "资源会话已初始化。");
        UpdateStorage.RejectLink(Root);
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        if (_state.BaselineId != _bundled.BaselineId || string.IsNullOrEmpty(_state.ActivePath) || _state.Attempt != null)
            throw new InvalidDataException(UiLanguage.English ? "The current resource state prevents resuming the background session." : "当前资源状态不允许恢复后台会话。");
        _selection = ReadSelection();
        _selectedStoredPath = _state.ActivePath;
        Current = await ReadAndValidateAsync(_selectedStoredPath, ct, resume: true).ConfigureAwait(false);
        await ApplySelectionAsync(ct).ConfigureAwait(false);
        if (!string.Equals(Path.GetFileName(CurrentPath), descriptorName, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException(UiLanguage.English ? "The selected resources changed. Exit IMao from the tray and reopen it." : "后台使用的资源选择已变化，请从托盘完全退出后再启动。");
        _initialized = true;
    }

    public async Task InitializeAsync(CancellationToken ct = default)
    {
        if (_initialized) return;
        await using var gate = await UpdateStorage.LockAsync(Root, ct).ConfigureAwait(false);
        if (_initialized) return;
        _attemptToken = null;
        UpdateStorage.RejectLink(Root);
        // Scratch a transaction did not get to clean up after itself. Holding the lock is what makes this the
        // safe moment to remove it: no other transaction can be running, so everything under staging is leftover.
        SweepStaleStaging();
        var baselineBytes = JsonSerializer.SerializeToUtf8Bytes(_bundled, UpdateJson.Options);
        var baselineName = "bundled-" + Convert.ToHexString(SHA256.HashData(baselineBytes))[..20].ToLowerInvariant() + ".json";
        var bundledPath = Path.Combine(Root, "snapshots", baselineName);
        if (!File.Exists(bundledPath)) await UpdateStorage.WriteAsync(bundledPath, _bundled, ct).ConfigureAwait(false);
        try { _state = UpdateStorage.Read<ActivationState>(_statePath); }
        catch (Exception ex) when (ex is JsonException or InvalidDataException)
        {
            _state = new();
            LastNotice = UiLanguage.English ? "The resource update state was damaged. IMao restored the bundled resources." : "资源更新状态损坏，已恢复程序附带资源。";
        }
        if (_state.BaselineId != _bundled.BaselineId)
            _state = new ActivationState { BaselineId = _bundled.BaselineId, ActivePath = bundledPath };
        // The program's own resources can change without the baseline or the version changing, which is what
        // happens whenever the shipped pack layout is rebuilt in place. The recorded path then points at a
        // descriptor of some earlier layout, and every decision made from it describes resources this
        // installation no longer has. The recorded bundled descriptor is name-checked against the current one
        // so that state is dropped rather than honoured.
        else if (IsRecordedBundledPath(_state.ActivePath) && Path.GetFullPath(_state.ActivePath) != bundledPath)
        {
            _state.ActivePath = bundledPath;
            _state.PreviousPath = null;
            _state.PendingPath = null;
            LastNotice = UiLanguage.English ? "The bundled resources changed. IMao is using the updated set." : "程序附带资源已更新，已重新采用当前资源。";
        }
        if (string.IsNullOrEmpty(_state.ActivePath)) _state.ActivePath = bundledPath;
        _selection = ReadSelection();

        var selectedPath = _state.ActivePath;
        try { Current = await ReadAndValidateAsync(BundledSourcePath(selectedPath, bundledPath), ct).ConfigureAwait(false); }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            var previous = _state.PreviousPath;
            selectedPath = bundledPath;
            Current = _bundled;
            if (!string.IsNullOrEmpty(previous))
            {
                try { Current = await ReadAndValidateAsync(previous, ct).ConfigureAwait(false); selectedPath = previous; }
                catch (Exception previousError) when (previousError is not OperationCanceledException) { LastFailure = previousError.Message; }
            }
            _state.ActivePath = selectedPath;
            _state.PreviousPath = null;
            LastFailure = ex.Message;
            LastNotice = UiLanguage.English ? "Resource verification failed. IMao restored a working version." : "当前资源校验失败，已恢复可用资源版本。";
        }

        if (_state.Attempt is not null && !UpdateStorage.IsProcessAlive(_state.Attempt.ProcessId, _state.Attempt.ProcessStartUtcTicks))
        {
            if (_state.PendingPath == _state.Attempt.SnapshotPath) _state.PendingPath = null;
            _state.Attempt = null;
            LastNotice = UiLanguage.English ? "The new resources failed to start. IMao restored the last working version." : "上次新资源启动未完成，已恢复上一成功版本。";
        }
        if (_state.Attempt is not null)
        {
            LastNotice = UiLanguage.English ? "Another IMao instance is verifying new resources. This instance will use the verified version." : "另一个软件实例正在验证新资源，本次继续使用已验证版本。";
        }
        else if (!string.IsNullOrEmpty(_state.PendingPath))
        {
            using var process = Process.GetCurrentProcess();
            _attemptToken = Guid.NewGuid().ToString("N");
            _state.Attempt = new ActivationAttempt
            {
                Token = _attemptToken, SnapshotPath = _state.PendingPath, ProcessId = process.Id,
                ProcessStartUtcTicks = process.StartTime.ToUniversalTime().Ticks
            };
            // Record the trial before invoking native preflight, which may itself fail or be interrupted.
            await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
            try
            {
                var candidate = await ReadAndValidateAsync(_state.PendingPath, ct).ConfigureAwait(false);
                selectedPath = _state.PendingPath;
                Current = candidate;
                LastNotice = UiLanguage.English ? "Checking startup with the new resources." : "正在验证新资源启动。";
            }
            catch (Exception ex) when (ex is not OperationCanceledException)
            {
                _state.PendingPath = null;
                _state.Attempt = null;
                _attemptToken = null;
                LastFailure = ex.Message;
                LastNotice = UiLanguage.English ? "The pending resources failed verification. IMao kept the last working version." : "待启用资源校验失败，继续使用上一成功版本。";
            }
        }
        _selectedStoredPath = selectedPath;
        // A deselected package whose copy is gone stays deselected: the removal action may have been
        // interrupted halfway, and only a download can restore it. Validating it anyway would reject the
        // whole snapshot instead and silently drop back to the bundled resources.
        if (PruneSelection()) await UpdateStorage.WriteAsync(_selectionPath, _selection, ct).ConfigureAwait(false);
        await ApplySelectionAsync(ct).ConfigureAwait(false);
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        // Last, so the state this reads is the final one for this start - and while the caller still holds the
        // lock, which is what makes everything it does not recognise dead rather than possibly in flight.
        SweepStaleDescriptors();
        _initialized = true;
    }

    /// <summary>
    /// How many unreferenced descriptors to keep as a margin, so re-activating a snapshot this installation
    /// used a moment ago does not have to rewrite its descriptor first.
    /// </summary>
    private const int RetainedDescriptors = 8;

    /// <summary>
    /// Keeps the descriptor files under snapshots/ from growing without bound.
    /// </summary>
    /// <remarks>
    /// Three kinds of file live there and only one is a record. `v2/&lt;id&gt;.json` is the descriptor a staged
    /// release actually activated: the state file names it, it deliberately keeps every signed package so a
    /// region deleted later can still be selected again, and it is a subdirectory - nothing here touches it.
    /// `bundled-&lt;hash&gt;.json` and `runtime-&lt;hash&gt;.json` sit directly in snapshots/ and are caches: each is
    /// written only when the name its content hashes to is absent, and each is rebuilt from live state on the
    /// next start, so losing one costs a single rewrite and nothing else.
    ///
    /// Nothing ever removed them. A copy measured on 2026-10-10 held 218 of them - 92 bundled and 126 runtime,
    /// 9.3 MB - while activation.json named exactly one, accumulating at roughly 9.5 files a day. What is kept
    /// is what the state names, plus a small margin of the newest; the rest is dead weight this installation
    /// will never look at again. Best effort, like every other cleanup here.
    /// </remarks>
    private void SweepStaleDescriptors()
    {
        var snapshots = Path.Combine(Root, "snapshots");
        try
        {
            if (!Directory.Exists(snapshots)) return;
            UpdateStorage.RejectLink(snapshots);
            var keep = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var reference in new[] { _state.ActivePath, _state.PreviousPath, _state.PendingPath, _state.Attempt?.SnapshotPath })
                if (!string.IsNullOrEmpty(reference)) keep.Add(Path.GetFileName(reference!));
            // EnumerateFiles does not recurse, so v2/ is not in scope here even before the name check.
            var stale = Directory.EnumerateFiles(snapshots)
                .Where(path => !keep.Contains(Path.GetFileName(path)))
                .OrderByDescending(File.GetLastWriteTimeUtc)
                .Skip(RetainedDescriptors)
                .ToList();
            foreach (var path in stale)
            {
                try
                {
                    UpdateStorage.RejectLink(path);
                    File.Delete(path);
                }
                catch (IOException) { }              // Held by a scanner or a reader that is still closing.
                catch (UnauthorizedAccessException) { }
                catch (InvalidDataException) { }     // A link where a descriptor is expected: leave it alone.
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        catch (InvalidDataException) { }
    }

    /// <summary>
    /// Removes the scratch directories earlier resource transactions left behind.
    /// </summary>
    /// <remarks>
    /// An install deletes its own scratch directory in a finally, which covers every way it can end except the
    /// one it cannot observe: a process that is killed - by its player closing the window, by the launcher's job
    /// object, by a power cut - never runs that finally. Nothing else ever looks at staging, and each later
    /// transaction only cleans up after itself, so one interruption used to leave those bytes there for the
    /// life of the installation. On 2026-10-10 a player copy was holding 69.6 MB of region packs dated
    /// 2026-09-19; both of that transaction's packages had already been unpacked and moved into place, so the
    /// work itself had completed and only the leftover could not be removed.
    ///
    /// The lock the caller holds is what makes deleting all of it safe rather than merely convenient: staging is
    /// written only by a transaction, every transaction takes that same lock, and this runs holding it with none
    /// of ours in flight. Best effort, like every other cleanup here - a directory a scanner or a closing child
    /// still holds is simply swept on the next start.
    /// </remarks>
    private void SweepStaleStaging()
    {
        var staging = Path.Combine(Root, "staging");
        try
        {
            if (!Directory.Exists(staging)) return;
            // A staging/ that is itself a link points at a directory this installation does not own, and the
            // enumeration below would list that directory's contents as things to delete.
            UpdateStorage.RejectLink(staging);
            foreach (var entry in Directory.EnumerateFileSystemEntries(staging))
            {
                try
                {
                    // Also refuses a scratch directory that is itself a link, where a recursive delete would
                    // empty whatever it points at.
                    UpdateStorage.RejectLink(entry);
                    if (Directory.Exists(entry)) Directory.Delete(entry, true);
                    else File.Delete(entry);
                }
                catch (IOException) { }              // Held by a scanner or a child that is still closing.
                catch (UnauthorizedAccessException) { }
                catch (InvalidDataException) { }     // A link where scratch is expected: leave it alone.
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        catch (InvalidDataException) { }
    }

    /// <summary>
    /// Deselects packages and reports which local copies the caller may delete.
    ///
    /// Both kinds of copy are deletable. A downloaded copy frees the update root; a copy that shipped inside
    /// the program frees the installation, which is where those bytes actually are. The caller must be able
    /// to put the package back, so it passes the ids the publication can supply: deleting a copy that nothing
    /// can restore would leave the region permanently unavailable rather than merely uninstalled. When no
    /// publication is available the packages are deselected only, and the reported list stays empty.
    ///
    /// The stored descriptor is deliberately left alone, so the region can be selected again later.
    /// </summary>
    /// <summary>
    /// Deselects the named packages and reports which local copies the caller may delete. Whether a copy can
    /// be downloaded again is not consulted: a player removing a region is asking to free the space, and the
    /// interface has already said that turning the region back on downloads it.
    /// </summary>
    public async Task<IReadOnlyList<string>> RemovePackagesAsync(IEnumerable<string> packageIds, CancellationToken ct = default)
    {
        EnsureInitialized();
        var configured = PendingOrDefault();
        var wanted = ValidateSelection(configured, packageIds);
        await using var gate = await UpdateStorage.LockAsync(Root, ct).ConfigureAwait(false);
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        var deselected = new SortedSet<string>(DeselectedFor(configured), StringComparer.Ordinal);
        deselected.UnionWith(wanted);
        _selection = new PackageSelection { SnapshotId = configured.SnapshotId, Deselected = deselected.ToList() };
        await UpdateStorage.WriteAsync(_selectionPath, _selection, ct).ConfigureAwait(false);
        await ApplySelectionAsync(ct).ConfigureAwait(false);
        var removable = wanted
            .Select(id => configured.Packages.First(p => p.Id == id))
            .Where(p => Directory.Exists(p.Directory))
            .Select(p => p.Directory)
            .ToList();
        LastNotice = removable.Count > 0
            ? (UiLanguage.English ? "Disabled and removed the local copy. Restart IMao to apply the change. Enabling it again requires a new download." : "已停用并删除本机副本，重新启用会重新下载，重启软件后生效。")
            : (UiLanguage.English ? "Disabled. Restart IMao to apply the change." : "已停用，重启软件后生效。");
        return removable;
    }

    /// <summary>Resolves requested ids against the snapshot that will run after the next restart.</summary>
    private static SortedSet<string> ValidateSelection(ResourceSnapshot configured, IEnumerable<string> packageIds)
    {
        var wanted = new SortedSet<string>(StringComparer.Ordinal);
        foreach (var id in packageIds)
        {
            if (string.IsNullOrWhiteSpace(id) || !configured.Packages.Any(p => string.Equals(p.Id, id, StringComparison.Ordinal)))
                throw new InvalidDataException((UiLanguage.English ? "The current resource set has no package with this ID. " : "资源包标识不属于当前资源快照：") + id);
            if (!IsSelectable(configured, id)) throw new InvalidDataException((UiLanguage.English ? "This required resource cannot be removed. " : "该资源包为必需资源，不能删除：") + id);
            wanted.Add(id);
        }
        return wanted;
    }

    /// <summary>
    /// The snapshot the player is configuring. A staged snapshot is what the next launch runs, so a region
    /// installed during this session is selectable before the restart that activates it.
    /// </summary>
    private ResourceSnapshot PendingOrDefault()
    {
        if (string.IsNullOrEmpty(_state.PendingPath) || !File.Exists(_state.PendingPath)) return Current;
        var pending = Rebind(UpdateStorage.Read<ResourceSnapshot>(_state.PendingPath));
        return pending.Bundled || pending.FormatVersion != 2 ? Current : pending;
    }

    // Only the descriptor this installation will actually use can authorize an offline enable.
    // An old directory with a matching region name is not evidence of a compatible package.
    internal async Task<bool> TryEnableLocalAsync(HashSet<string> wanted, HashSet<string> damaged, CancellationToken ct)
    {
        var configured = PendingOrDefault();
        var selected = configured.Packages.Where(p => wanted.Contains(p.Id)).ToList();
        bool missing = selected.Count != wanted.Count || configured.Packages.Any(p => !IsSelectable(p) && !Directory.Exists(p.Directory));
        foreach (var p in selected)
        {
            ct.ThrowIfCancellationRequested();
            if (!IsSelectable(p)) throw new InvalidDataException((UiLanguage.English ? "This required resource cannot be installed separately. " : "该资源包为必需资源，不能单独安装：") + p.Id);
            if (!Directory.Exists(p.Directory)) { missing = true; continue; }
            var shipped = FindBundledPackage(p);
            bool inBundle = shipped is not null && Path.GetFullPath(shipped.Directory).Equals(Path.GetFullPath(p.Directory), StringComparison.OrdinalIgnoreCase);
            if (!inBundle && !Path.GetFullPath(p.Directory).Equals(Path.GetFullPath(Path.Combine(Root, "packages", p.Id, p.Version)), StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException(UiLanguage.English ? "The package path is outside the installation folder." : "资源包路径超出安装目录。");
            var linkedTestPack = inBundle && File.GetAttributes(p.Directory).HasFlag(FileAttributes.ReparsePoint) &&
                File.Exists(Path.Combine(_bundled.BaselineRoot, "..", "maptest-build-receipt.json"));
            if (!linkedTestPack) UpdateStorage.RejectLink(p.Directory);
            try
            {
                if (inBundle && (p.Files.Count == 0 || linkedTestPack))
                {
                    // Legacy bundles have no file inventory. Use the same native loader as the app,
                    // also for development bundles whose installed region directories are junctions.
                    if (!Directory.EnumerateFileSystemEntries(p.Directory).Any()) { damaged.Add(p.Id); continue; }
                    if (_preflight is null) throw new InvalidOperationException((UiLanguage.English ? "The bundled region cannot be verified because the resource validator is missing. " : "无法验证内置地图区域，缺少资源验证器：") + p.Id);
                    var candidate = ApplySelection(configured);
                    candidate = candidate with { Packages = [.. candidate.Packages.Where(other => other.Id != p.Id), p] };
                    await _preflight(await MaterializeAsync(candidate, _selectedStoredPath, ct), ct).ConfigureAwait(false);
                }
                else await UpdateStorage.VerifyDirectoryAsync(p.Directory, p.Files, ct).ConfigureAwait(false);
            }
            catch (InvalidDataException) { damaged.Add(p.Id); }
            catch (FileNotFoundException) { damaged.Add(p.Id); }
            catch (DirectoryNotFoundException) { damaged.Add(p.Id); }
        }
        if (missing || damaged.Count != 0) return false;
        await SetDeselectedPackagesLockedAsync(DeselectedFor(configured).Except(wanted, StringComparer.Ordinal), ct).ConfigureAwait(false);
        return true;
    }

    /// <summary>
    /// Every package this installation can load: the snapshot that will run after the next restart plus any
    /// local copy whose package the player turned off.
    ///
    /// A deselected package is filtered out of the snapshot the host receives, so without this it would
    /// vanish from the interface and could never be turned back on. Required packages are included; callers
    /// filter by kind.
    /// </summary>
    public IReadOnlyList<SnapshotPackage> AvailablePackages()
    {
        var configured = PendingOrDefault();
        var packages = configured.Packages.ToDictionary(p => p.Id, StringComparer.Ordinal);
        foreach (var id in DeselectedFor(configured))
        {
            if (packages.ContainsKey(id)) continue;
            if (TryLocateLocal(id, out var local)) packages[id] = local;
        }
        return packages.Values.ToList();
    }

    /// <summary>Finds a package's copy on disk from any descriptor that still names it.</summary>
    private bool TryLocateLocal(string packageId, out SnapshotPackage package)
    {
        package = null!;
        foreach (var candidate in DescriptorSources())
        {
            var match = candidate.Packages.FirstOrDefault(p =>
                string.Equals(p.Id, packageId, StringComparison.Ordinal) && Directory.Exists(p.Directory));
            if (match is null) continue;
            package = match;
            return true;
        }
        return false;
    }

    /// <summary>Descriptors that may still name a package the current snapshot no longer carries.</summary>
    private IEnumerable<ResourceSnapshot> DescriptorSources()
    {
        if (!string.IsNullOrEmpty(_state.PendingPath) && File.Exists(_state.PendingPath) && _state.PendingPath != _selectedStoredPath)
        {
            ResourceSnapshot pending = null!;
            try { pending = UpdateStorage.Read<ResourceSnapshot>(_state.PendingPath); } catch (Exception ex) when (ex is JsonException or IOException) { }
            if (pending is not null) yield return pending;
        }
        if (!string.IsNullOrEmpty(_selectedStoredPath) && File.Exists(_selectedStoredPath))
        {
            ResourceSnapshot active = null!;
            try { active = UpdateStorage.Read<ResourceSnapshot>(_selectedStoredPath); } catch (Exception ex) { if (ex is JsonException or IOException) { } else throw; }
            if (active is not null) yield return active;
        }
        yield return _bundled;
    }

    /// <summary>
    /// Places the given packages in the active snapshot and drops their ids from the deselected set.
    ///
    /// A snapshot may only name packages that are actually on disk, because the native host refuses the
    /// whole resource set when one of them will not load. So a per-region install expands the snapshot by
    /// exactly the regions it just installed, and every other region stays out of it until it is installed.
    ///
    /// A package that is already named gets its directory replaced when it moved. That is what happens when
    /// the player deletes a copy the program ships and downloads the region again: the bytes leave the
    /// program's directory for the update root, and a snapshot still naming the old location would leave the
    /// region looking uninstalled on disk it is sitting on. Only the local path changes here; the signed
    /// identity, hash and file inventory of the release are untouched.
    ///
    /// The caller holds the update lock for the whole install transaction.
    /// </summary>
    internal async Task AttachPackagesAsync(IEnumerable<SnapshotPackage> packages, CancellationToken ct, bool enable = true)
    {
        EnsureInitialized();
        var requested = packages.ToList();
        foreach (var package in requested)
            if (!IsSelectable(package)) throw new InvalidDataException((UiLanguage.English ? "This region package cannot be installed. " : "不是可安装的区域包：") + package.Id);
        var placements = requested.ToDictionary(package => package.Id, StringComparer.Ordinal);
        var updated = Current.Packages
            .Select(existing => placements.TryGetValue(existing.Id, out var placement) ? placement : existing)
            .ToList();
        foreach (var package in requested)
            if (!Current.Packages.Any(existing => string.Equals(existing.Id, package.Id, StringComparison.Ordinal))) updated.Add(package);
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        // A player who has not chosen yet has nothing deselected, which means every region is active. Writing
        // the choice out turns that default into an explicit list, so the region just installed stays active
        // no matter how the default is interpreted later.
        var deselected = new SortedSet<string>(DeselectedFor(Current), StringComparer.Ordinal);
        if (enable) deselected.ExceptWith(placements.Keys);
        // The descriptor keeps the release identity but names the copies that are on disk, so the next launch
        // validates and activates this same snapshot instead of falling back to the bundle.
        if (!updated.SequenceEqual(Current.Packages)) Current = Current with { Packages = updated };
        _selection = new PackageSelection { SnapshotId = Current.SnapshotId, Deselected = deselected.ToList() };
        await UpdateStorage.WriteAsync(_selectionPath, _selection, ct).ConfigureAwait(false);
        CurrentRuntimeSnapshot = ApplySelection(Current);
        CurrentPath = await MaterializeAsync(CurrentRuntimeSnapshot, _selectedStoredPath, ct).ConfigureAwait(false);
        if (!string.IsNullOrEmpty(_selectedStoredPath))
            await UpdateStorage.WriteAsync(_selectedStoredPath, Current, ct).ConfigureAwait(false);
    }

    /// <summary>
    /// Recomputes the file the native host reads and rewrites the stored descriptor from the active
    /// snapshot. Called after an install or removal changed what is on disk.
    ///
    /// The caller holds the update lock.
    /// </summary>
    internal async Task RefreshRuntimeViewAsync(CancellationToken ct)
    {
        EnsureInitialized();
        CurrentRuntimeSnapshot = ApplySelection(Current);
        CurrentPath = await MaterializeAsync(CurrentRuntimeSnapshot, _selectedStoredPath, ct).ConfigureAwait(false);
        if (!string.IsNullOrEmpty(_selectedStoredPath))
            await UpdateStorage.WriteAsync(_selectedStoredPath, Current, ct).ConfigureAwait(false);
    }

    /// <summary>Replaces the set of deselected packages for the snapshot that will run after the next restart.</summary>
    public async Task SetDeselectedPackagesAsync(IEnumerable<string> packageIds, CancellationToken ct = default)
    {
        EnsureInitialized();
        await using var gate = await UpdateStorage.LockAsync(Root, ct).ConfigureAwait(false);
        await SetDeselectedPackagesLockedAsync(packageIds, ct).ConfigureAwait(false);
    }

    // Caller holds the update lock. UpdateService owns that lock for a whole install transaction, so it
    // must use this entry point instead of the one that takes the lock again.
    internal async Task SetDeselectedPackagesLockedAsync(IEnumerable<string> packageIds, CancellationToken ct = default)
    {
        var configured = PendingOrDefault();
        var wanted = ValidateSelection(configured, packageIds);
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        _selection = new PackageSelection { SnapshotId = configured.SnapshotId, Deselected = wanted.ToList() };
        await UpdateStorage.WriteAsync(_selectionPath, _selection, ct).ConfigureAwait(false);
        await ApplySelectionAsync(ct).ConfigureAwait(false);
        LastNotice = UiLanguage.English ? "Region selection saved. Restart IMao to apply it." : "区域选择已保存，重启软件后生效。";
    }

    /// <summary>True when the package may be deselected: a selectable kind that is not a required package.</summary>
    public static bool IsSelectable(SnapshotPackage package) => Array.IndexOf(SelectableKinds, package.Kind) >= 0;

    /// <summary>True when a recorded path points at a copy of the program's own resources.</summary>
    private static bool IsRecordedBundledPath(string path) =>
        !string.IsNullOrEmpty(path) && Path.GetFileName(path).StartsWith("bundled-", StringComparison.OrdinalIgnoreCase);

    /// <summary>
    /// The set in force for a snapshot. <c>null</c> means the player has not chosen yet, and the default is
    /// every selectable package active (decision A: the region packs ship inside the program, so they cost
    /// no download and a fresh installation is usable immediately).
    /// </summary>
    private List<string> DeselectedFor(ResourceSnapshot snapshot) => _selection.Deselected ?? [];
    /// <summary>True when the package may be deselected: a selectable kind that is not a required package.</summary>
    public static bool IsSelectable(ResourceSnapshot snapshot, string packageId) =>
        snapshot.Packages.Any(p => string.Equals(p.Id, packageId, StringComparison.Ordinal) && IsSelectable(p));

    // The caller passes an already rebound snapshot: its package directories are final. Rebinding again
    // here would undo that and pull every package back to the bundled installation copy.
    //
    // The packaged snapshot is narrowed like any other. It was previously handed over whole on the
    // assumption that the program's own resources are always complete, which silently ignored the player's
    // choices for exactly those regions: turning one off changed the selection and nothing else.
    private ResourceSnapshot ApplySelection(ResourceSnapshot snapshot, IEnumerable<string>? enabling = null)
    {
        var deselected = new HashSet<string>(DeselectedFor(snapshot), StringComparer.Ordinal);
        if (enabling is not null) deselected.ExceptWith(enabling);
        // A selectable package whose copy is gone cannot be loaded, and the native loader refuses the entire
        // resource set when one named package will not load. Selection alone must therefore never decide what
        // the host is given: a region the player turned on whose download has not happened yet stays out of
        // the host snapshot and is shown as uninstalled, instead of taking the whole load down with it. The
        // packages that define the roots are required packages and are never dropped here.
        var packages = snapshot.Packages
            .Where(p => !deselected.Contains(p.Id))
            .Where(p => !IsSelectable(p) || Directory.Exists(p.Directory))
            .ToList();
        if (packages.Count == snapshot.Packages.Count) return snapshot;
        // Recompute the three roots from what is left, so a dropped package can never leave a dangling root.
        return snapshot with { Packages = packages,
            MapDataRoot = packages.SingleOrDefault(p => p.Kind == "map-data")?.Directory ?? "",
            MapIconRoot = packages.SingleOrDefault(p => p.Kind == "map-icons")?.Directory ?? "",
            MapFeatureRoot = packages.SingleOrDefault(p => p.Kind == "map-features")?.Directory ?? "" };
    }

    private async Task ApplySelectionAsync(CancellationToken ct)
    {
        CurrentRuntimeSnapshot = ApplySelection(Current);
        CurrentPath = await MaterializeAsync(CurrentRuntimeSnapshot, _selectedStoredPath, ct).ConfigureAwait(false);
    }

    private PackageSelection ReadSelection() => UpdateStorage.Read<PackageSelection>(_selectionPath);

    /// <summary>
    /// Drops deselected ids that the snapshot no longer offers at all, so a selection naming packages from
    /// an older resource version cannot linger. A deselected package whose copy is absent is expected: that
    /// is what removal does, and the snapshot already excludes it, so the record is kept and selecting the
    /// region again is what restores the copy.
    /// </summary>
    private bool PruneSelection()
    {
        if (_selection.Deselected is null || _selection.Deselected.Count == 0 || Current.Bundled) return false;
        var kept = _selection.Deselected.Where(id => IsSelectable(Current, id)).ToList();
        if (kept.Count == _selection.Deselected.Count) return false;
        _selection = _selection with { Deselected = kept };
        return true;
    }

    /// <summary>
    /// A copy of this installation may be launched from a different folder, which invalidates every
    /// absolute path recorded in the bundled activation state. Only that one descriptor is rebound to
    /// where it now lives; an installed snapshot must stay exactly where the update wrote it.
    /// </summary>
    private static string BundledSourcePath(string storedPath, string bundledPath) =>
        Path.GetFullPath(storedPath).EndsWith(Path.GetFileName(bundledPath), StringComparison.OrdinalIgnoreCase) ? bundledPath : storedPath;

    public async Task ReportHealthyAsync(string coreSnapshotId, CancellationToken ct = default)
    {
        EnsureInitialized();
        if (!string.Equals(coreSnapshotId, Current.SnapshotId, StringComparison.Ordinal)) throw new InvalidDataException(UiLanguage.English ? "WinUI and CoreHost are using different resource versions." : "WinUI 与 CoreHost 的资源版本不一致。");
        await using var gate = await UpdateStorage.LockAsync(Root, ct).ConfigureAwait(false);
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        if (_attemptToken is null || _state.Attempt?.Token != _attemptToken || _state.Attempt.SnapshotPath != _selectedStoredPath) return;
        if (_state.ActivePath != _selectedStoredPath) _state.PreviousPath = _state.ActivePath;
        _state.ActivePath = _selectedStoredPath;
        if (_state.PendingPath == _selectedStoredPath) _state.PendingPath = null;
        _state.Attempt = null;
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        _attemptToken = null;
        LastNotice = UiLanguage.English ? "New resources enabled." : "新资源已成功启用。";
    }

    public async Task QueueRollbackAsync(CancellationToken ct = default)
    {
        EnsureInitialized();
        await using var gate = await UpdateStorage.LockAsync(Root, ct).ConfigureAwait(false);
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        if (_state.Attempt is not null && UpdateStorage.IsProcessAlive(_state.Attempt.ProcessId, _state.Attempt.ProcessStartUtcTicks)) throw new InvalidOperationException(UiLanguage.English ? "IMao is still checking the new resources. Try again later." : "新资源仍在启动验证，请稍后重试。");
        if (string.IsNullOrEmpty(_state.PreviousPath) || _state.PreviousPath == _state.ActivePath) throw new InvalidOperationException(UiLanguage.English ? "There is no previous resource version to restore." : "没有可回退的资源版本。");
        await ReadAndValidateAsync(_state.PreviousPath, ct).ConfigureAwait(false);
        _state.PendingPath = _state.PreviousPath;
        _state.Attempt = null;
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        LastNotice = UiLanguage.English ? "Rollback ready. Restart IMao to apply it." : "已准备回退，重启软件后生效。";
    }

    // The caller holds the update lock for the entire install transaction.
    internal async Task StageAsync(ResourceSnapshot snapshot, CancellationToken ct, IEnumerable<string>? enabling = null)
    {
        EnsureInitialized();
        _state = UpdateStorage.Read<ActivationState>(_statePath);
        if (_state.Attempt is not null && UpdateStorage.IsProcessAlive(_state.Attempt.ProcessId, _state.Attempt.ProcessStartUtcTicks)) throw new InvalidOperationException(UiLanguage.English ? "IMao is still checking the new resources. Try again later." : "新资源仍在启动验证，请稍后重试。");
        UpdateStorage.ValidateId(snapshot.SnapshotId);
        // The stored descriptor always keeps every signed package, so re-selecting a region later is
        // possible even after its downloaded copy was deleted. Narrowing happens when the host is served.
        var path = Path.Combine(Root, "snapshots", "v2", snapshot.SnapshotId + ".json");
        if (File.Exists(path))
        {
            var existing = Rebind(UpdateStorage.Read<ResourceSnapshot>(path));
            if (!SameSignedRelease(existing, snapshot))
                throw new InvalidDataException(UiLanguage.English ? "Resources installed. Restart IMao to apply them." : "同一资源快照标识已存在不同内容。");
            // The release is the same, but this machine's copies may have moved: a region the player deleted
            // and downloaded again now lives in the update root instead of the program's directory. Rewriting
            // keeps the stored descriptor pointing at bytes that exist, which is what ReadAndValidateAsync
            // checks next; identical bytes are left alone.
            if (!JsonSerializer.SerializeToUtf8Bytes(existing, UpdateJson.Options).AsSpan()
                    .SequenceEqual(JsonSerializer.SerializeToUtf8Bytes(snapshot, UpdateJson.Options)))
                await UpdateStorage.WriteAsync(path, snapshot, ct).ConfigureAwait(false);
        }
        else await UpdateStorage.WriteAsync(path, snapshot, ct).ConfigureAwait(false);
        await ReadAndValidateAsync(path, ct, enabling).ConfigureAwait(false);
        ct.ThrowIfCancellationRequested();
        _state.PendingPath = path;
        _state.Attempt = null;
        await UpdateStorage.WriteAsync(_statePath, _state, ct).ConfigureAwait(false);
        LastNotice = UiLanguage.English ? "This resource set ID already exists with different contents." : "资源已安装，重启软件后生效。";
    }

    /// <summary>
    /// True when two materializations describe the same signed release. Local paths are deliberately
    /// ignored: whether a package's copy sits inside the program or in the update root is a property of this
    /// machine, not of the release, and the same release can legitimately be staged twice with a region moved
    /// between the two after the player deleted and re-downloaded it.
    /// </summary>
    private static bool SameSignedRelease(ResourceSnapshot left, ResourceSnapshot right) =>
        left.FormatVersion == right.FormatVersion && left.SnapshotId == right.SnapshotId &&
        left.Sequence == right.Sequence && left.BaselineId == right.BaselineId &&
        left.MinAppVersion == right.MinAppVersion && left.MaxAppVersion == right.MaxAppVersion &&
        JsonSerializer.SerializeToUtf8Bytes(
            left.Packages.Select(p => p with { Directory = "" }).OrderBy(p => p.Id, StringComparer.Ordinal).ToList(), UpdateJson.Options)
            .AsSpan().SequenceEqual(
        JsonSerializer.SerializeToUtf8Bytes(
            right.Packages.Select(p => p with { Directory = "" }).OrderBy(p => p.Id, StringComparer.Ordinal).ToList(), UpdateJson.Options));

    private async Task<ResourceSnapshot> ReadAndValidateAsync(string path, CancellationToken ct, IEnumerable<string>? enabling = null, bool resume = false)
    {
        var snapshotRoot = Path.GetFullPath(Path.Combine(Root, "snapshots")) + Path.DirectorySeparatorChar;
        if (!Path.GetFullPath(path).StartsWith(snapshotRoot, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException(UiLanguage.English ? "The resource snapshot path is outside the installation folder." : "资源快照路径超出安装目录。");
        UpdateStorage.RejectLink(path);
        if (!File.Exists(path)) throw new InvalidDataException(UiLanguage.English ? "The resource snapshot file is missing." : "资源快照文件缺失。");
        var snapshot = UpdateStorage.Read<ResourceSnapshot>(path);
        if (snapshot.BaselineId != _bundled.BaselineId || string.IsNullOrEmpty(snapshot.SnapshotId)) throw new InvalidDataException(UiLanguage.English ? "The resource snapshot is incompatible with this app." : "资源快照与当前程序不兼容。");
        if (snapshot.Bundled)
        {
            if (snapshot.FormatVersion != 1 || snapshot.SnapshotId != _bundled.SnapshotId) throw new InvalidDataException(UiLanguage.English ? "The bundled resource ID does not match." : "程序附带资源标识不符。");
            // The descriptor says which packages the program was packaged with; where each one lives now is a
            // fact about this machine. Returning _bundled verbatim was the last place a recorded location
            // outranked the disk: after the player deleted a shipped copy and downloaded the region, the
            // shipped directory came back and the downloaded copy was reported as missing. Identities come
            // from the program, packages the program does not ship come from the record, and every location
            // is resolved from the disk.
            var recorded = snapshot.Packages.ToDictionary(package => package.Id, StringComparer.Ordinal);
            var packages = _bundled.Packages.Select(package => recorded.TryGetValue(package.Id, out var kept) ? kept : package).ToList();
            foreach (var extra in snapshot.Packages)
                if (!_bundled.Packages.Any(package => string.Equals(package.Id, extra.Id, StringComparison.Ordinal))) packages.Add(extra);
            return Rebind(_bundled with { Packages = packages });
        }
        // Version 1 external snapshots did not retain the signed application requirements.
        // Fail closed; version 2 also makes older clients reject snapshots they cannot validate.
        if (snapshot.FormatVersion != 2) throw new InvalidDataException(UiLanguage.English ? "This snapshot has no verifiable app version requirement. Import the signed resource package again." : "资源快照缺少可验证的程序版本要求，请重新导入签名资源包。");
        var minimum = UpdateSignature.RequireVersion(snapshot.MinAppVersion);
        var maximum = snapshot.MaxAppVersion is null ? null : UpdateSignature.RequireVersion(snapshot.MaxAppVersion);
        if ((maximum is not null && maximum < minimum) || _appVersion < minimum || (maximum is not null && _appVersion > maximum))
            throw new InvalidDataException(UiLanguage.English ? "The resource snapshot is incompatible with this version of IMao." : "资源快照与当前程序版本不兼容。");
        snapshot = Rebind(snapshot);
        // Narrow to the player's selection before anything below inspects packages. Every check then
        // describes exactly what the native host will be given, which is what makes a deselected
        // region's downloaded copy removable instead of a reason to fail validation.
        var runtime = ApplySelection(snapshot, enabling);
        if (runtime.Packages.Count(p => p.Kind == "map-data") != 1) throw new InvalidDataException(UiLanguage.English ? "The resource set has an invalid map data package." : "资源快照地图数据包无效。");
        var packagesRoot = Path.GetFullPath(Path.Combine(Root, "packages")) + Path.DirectorySeparatorChar;
        foreach (var package in runtime.Packages)
        {
            var directory = Path.GetFullPath(package.Directory);
            var bundledPackage = FindBundledPackage(package);
            if (!directory.StartsWith(packagesRoot, StringComparison.OrdinalIgnoreCase) && (bundledPackage is null || directory != Path.GetFullPath(bundledPackage.Directory))) throw new InvalidDataException(UiLanguage.English ? "The package path is outside the installation folder." : "资源包路径超出安装目录。");
            await UpdateStorage.VerifyDirectoryAsync(directory, package.Files, ct).ConfigureAwait(false);
        }
        if (runtime.MapDataRoot != runtime.Packages.Single(p => p.Kind == "map-data").Directory) throw new InvalidDataException(UiLanguage.English ? "The map data folder differs from the resource snapshot." : "地图数据目录与资源快照不一致。");
        // The icon package is optional: when the root is empty the icons stay in the map-data
        // root, which is how every snapshot written before the split behaves.
        var iconPackages = runtime.Packages.Where(p => p.Kind == "map-icons").ToList();
        if (iconPackages.Count > 1) throw new InvalidDataException(UiLanguage.English ? "The resource set has multiple icon packages." : "资源快照包含多个图标包。");
        if (!string.IsNullOrEmpty(runtime.MapIconRoot) && (iconPackages.Count != 1 || runtime.MapIconRoot != iconPackages[0].Directory))
            throw new InvalidDataException(UiLanguage.English ? "The icon folder differs from the resource snapshot." : "图标目录与资源快照不一致。");
        var featurePackages = runtime.Packages.Where(p => p.Kind == "map-features").ToList();
        if (featurePackages.Count > 1) throw new InvalidDataException(UiLanguage.English ? "The resource set has multiple base map feature packages." : "资源快照包含多个基础地图特征包。");
        if (!string.IsNullOrEmpty(runtime.MapFeatureRoot) && (featurePackages.Count != 1 || runtime.MapFeatureRoot != featurePackages[0].Directory))
            throw new InvalidDataException(UiLanguage.English ? "The base map feature folder differs from the resource snapshot." : "基础地图特征目录与资源快照不一致。");
        if (!resume && _preflight is not null)
        {
            // The trial validates exactly what the native host will be given: the signed snapshot
            // narrowed to the selected packages, written with absolute paths.
            await _preflight(await MaterializeAsync(runtime, path, ct).ConfigureAwait(false), ct).ConfigureAwait(false);
        }
        return snapshot;
    }

    /// <summary>
    /// Resolves a package to the copy that ships inside the program, when there is one.
    ///
    /// A bundled descriptor deliberately carries no hash and no file inventory (see the packaging rules),
    /// so identity is the only thing it can be matched on. Requiring a hash here made every package the
    /// program already ships look missing, which would re-download the whole resource set and would report
    /// a release that ships with the program as an update.
    ///
    /// The descriptor describes what the program was packaged with, not what is on disk now: the player may
    /// have deleted a region's copy. A match therefore only counts while the directory is still there,
    /// which is what makes a deleted bundled region download again instead of being reported as present.
    /// </summary>
    internal SnapshotPackage? FindBundledPackage(SnapshotPackage package) => _bundled.Packages.FirstOrDefault(p =>
        p.Id == package.Id && p.Version == package.Version && p.Kind == package.Kind && Directory.Exists(p.Directory) &&
        (string.IsNullOrEmpty(p.Sha256) || (!string.IsNullOrEmpty(package.Sha256) && p.Sha256.Equals(package.Sha256, StringComparison.OrdinalIgnoreCase) &&
         JsonSerializer.SerializeToUtf8Bytes(p.Files, UpdateJson.Options).AsSpan().SequenceEqual(JsonSerializer.SerializeToUtf8Bytes(package.Files, UpdateJson.Options)))));

    /// <summary>
    /// True when every package of the release is the copy that ships inside this program, so installing
    /// it would change no bytes. A freshly installed build must not be told that the resource snapshot
    /// it already contains is an update it should download.
    /// </summary>
    public bool ShipsWithProgram(ResourceRelease release) => release.Packages.Count > 0 && release.Packages.All(package =>
        FindBundledPackage(new SnapshotPackage { Id = package.Id, Version = package.Version, Kind = package.Kind, Sha256 = package.Sha256, Files = package.Files }) is not null);

    /// <summary>
    /// Resolves where each package's bytes are on this machine.
    ///
    /// A descriptor says which packages make up a resource set; it does not get to decide where they live.
    /// That is a fact about the disk, and it changes while the program runs: a region whose copy was deleted
    /// and downloaded again moves from the program's directory to the update root, and a program that was
    /// moved carries its own copies somewhere else. Trusting the recorded path instead is what left a
    /// downloaded region reported as uninstalled on the bytes it was already sitting on, so the two known
    /// locations are checked on every read and the recorded value is only a fallback.
    /// </summary>
    private ResourceSnapshot Rebind(ResourceSnapshot snapshot)
    {
        var packages = snapshot.Packages.Select(p =>
        {
            var downloaded = Path.Combine(Root, "packages", p.Id, p.Version);
            if (Directory.Exists(downloaded)) return p with { Directory = downloaded };
            if (FindBundledPackage(p) is { } bundled) return p with { Directory = bundled.Directory };
            // Neither location has it: leave the record alone and let the selection step decide, which keeps
            // a region whose copy is gone out of the snapshot the host is given.
            return p;
        }).ToList();
        return snapshot with { BaselineRoot = _bundled.BaselineRoot, Packages = packages, MapDataRoot = packages.SingleOrDefault(p => p.Kind == "map-data")?.Directory ?? "",
            MapIconRoot = packages.SingleOrDefault(p => p.Kind == "map-icons")?.Directory ?? "",
            MapFeatureRoot = packages.SingleOrDefault(p => p.Kind == "map-features")?.Directory ?? "" };
    }

    private async Task<string> MaterializeAsync(ResourceSnapshot snapshot, string storedPath, CancellationToken ct)
    {
        var bytes = JsonSerializer.SerializeToUtf8Bytes(snapshot, UpdateJson.Options);
        if (File.Exists(storedPath) && File.ReadAllBytes(storedPath).AsSpan().SequenceEqual(bytes)) return storedPath;
        var runtimePath = Path.Combine(Root, "snapshots", "runtime-" + Convert.ToHexString(SHA256.HashData(bytes))[..24].ToLowerInvariant() + ".json");
        if (!File.Exists(runtimePath)) await UpdateStorage.WriteAsync(runtimePath, snapshot, ct).ConfigureAwait(false);
        return runtimePath;
    }

    private void EnsureInitialized()
    {
        if (!_initialized) throw new InvalidOperationException(UiLanguage.English ? "Initialize the resource snapshot first." : "请先初始化资源快照。");
    }

    private sealed class ActivationState
    {
        public string BaselineId { get; set; } = "";
        public string? ActivePath { get; set; }
        public string? PreviousPath { get; set; }
        public string? PendingPath { get; set; }
        public ActivationAttempt? Attempt { get; set; }
    }

    private sealed class ActivationAttempt
    {
        public string Token { get; set; } = "";
        public string SnapshotPath { get; set; } = "";
        public int ProcessId { get; set; }
        public long ProcessStartUtcTicks { get; set; }
    }
}
