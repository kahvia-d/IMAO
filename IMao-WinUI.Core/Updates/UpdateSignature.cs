#nullable enable
using System.Security.Cryptography;
using System.Text.Json;

namespace IMao_WinUI.Core.Updates;

public static class UpdateSignature
{
    public const int MaxManifestBytes = 8 * 1024 * 1024;

    public static UpdateCatalog Verify(ReadOnlySpan<byte> envelopeBytes, IEnumerable<TrustedUpdateKey> keys, bool allowTestKeys = false)
    {
        if (envelopeBytes.Length > MaxManifestBytes) throw new InvalidDataException(UiLanguage.English ? "The update manifest is too large." : "更新清单过大。");
        var envelope = JsonSerializer.Deserialize<SignedUpdateEnvelope>(envelopeBytes, UpdateJson.Options) ?? throw new InvalidDataException(UiLanguage.English ? "The update manifest is empty." : "更新清单为空。");
        var matches = keys.Where(k => k.KeyId == envelope.KeyId && (!k.TestOnly || allowTestKeys)).ToArray();
        if (matches.Length != 1) throw new InvalidDataException(UiLanguage.English ? "The release key is untrusted. Install an official version first." : "更新清单的发布密钥不受信任。请先安装正式程序版本。");
        try
        {
            var payload = Convert.FromBase64String(envelope.Payload);
            var signature = Convert.FromBase64String(envelope.Signature);
            using var verifier = ECDsa.Create();
            var publicKey = Convert.FromBase64String(matches[0].PublicKey);
            verifier.ImportSubjectPublicKeyInfo(publicKey, out var read);
            if (read != publicKey.Length || verifier.KeySize != 256 || verifier.ExportParameters(false).Curve.Oid.Value != ECCurve.NamedCurves.nistP256.Oid.Value || signature.Length != 64 ||
                !verifier.VerifyData(payload, signature, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation))
                throw new InvalidDataException(UiLanguage.English ? "The update manifest signature is invalid." : "更新清单签名验证失败。");
            var catalog = JsonSerializer.Deserialize<UpdateCatalog>(payload, UpdateJson.Options) ?? throw new InvalidDataException(UiLanguage.English ? "The update manifest contains no data." : "更新清单内容为空。");
            ValidateCatalog(catalog);
            return catalog;
        }
        catch (Exception ex) when (ex is FormatException or CryptographicException or JsonException)
        {
            throw new InvalidDataException(UiLanguage.English ? "Invalid update manifest or signature format." : "更新清单或签名格式无效。", ex);
        }
    }

    public static void ValidateCatalog(UpdateCatalog catalog)
    {
        if (catalog.SchemaVersion != 1 || catalog.Sequence < 1 || catalog.Resources is null || catalog.Resources.Count > 1000 || catalog.App is null)
            throw new InvalidDataException(UiLanguage.English ? "Unsupported update manifest format." : "不支持的更新清单格式。");
        RequireVersion(catalog.App.Version);
        ValidateUrl(catalog.App.Url, asset: false);
        if (catalog.App.Package is not null) ProgramPackageValidation.Validate(catalog.App.Package);
        var snapshots = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var release in catalog.Resources)
        {
            UpdateStorage.ValidateId(release.SnapshotId);
            UpdateStorage.ValidateId(release.BaselineId);
            if (!snapshots.Add(release.SnapshotId) || release.Sequence < 1 || release.Sequence > catalog.Sequence || release.Packages is null || release.Packages.Count is < 1 or > 256)
                throw new InvalidDataException(UiLanguage.English ? "Invalid resource snapshot ID, sequence or package count." : "资源快照标识、序号或包数量无效。");
            var min = RequireVersion(release.MinAppVersion);
            if (release.MaxAppVersion is not null && RequireVersion(release.MaxAppVersion) < min) throw new InvalidDataException(UiLanguage.English ? "Invalid app version range." : "程序兼容版本范围无效。");
            var ids = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var package in release.Packages)
            {
                UpdateStorage.ValidateId(package.Id);
                RequireVersion(package.Version);
                // The icon set is published like any other package: it is carved out of map-data so a
                // points-only change does not cost the icon bytes, and RequiredKinds already treats it as
                // something a snapshot may carry. Older clients reject this kind, which is why a release
                // that ships it must also require the program version that understands it.
                if (!ids.Add(package.Id) || package.Kind is not ("map-data" or "map-icons" or "tile" or "candidate") || (package.Kind == "map-data") != (package.Id == "map-data"))
                    throw new InvalidDataException(UiLanguage.English ? "Duplicate resource package ID or unsupported type." : "资源包标识重复或类型不受支持。");
                ValidateUrl(package.Url, asset: true);
                if (package.Size <= 0 || package.Size > 64L * 1024 * 1024 * 1024 || !IsHash(package.Sha256) || package.Files is null || package.Files.Count is < 1 or > 100000)
                    throw new InvalidDataException(UiLanguage.English ? "Invalid package size, hash or file count." : "资源包大小、哈希或文件数无效。");
                var paths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                long total = 0;
                foreach (var file in package.Files)
                {
                    ValidateResourceFile(file);
                    if (!paths.Add(file.Path)) throw new InvalidDataException(UiLanguage.English ? "The resource package contains duplicate paths." : "资源包含重复路径。");
                    total = checked(total + file.Size);
                    if (total > 128L * 1024 * 1024 * 1024) throw new InvalidDataException(UiLanguage.English ? "The extracted resource package exceeds the size limit." : "资源包展开大小过大。");
                }
            }
            if (release.Packages.Count(p => p.Kind == "map-data") != 1) throw new InvalidDataException(UiLanguage.English ? "A resource snapshot requires exactly one complete map data package." : "资源快照必须包含一个完整地图数据包。");
        }
    }

    internal static void ValidateResourceFile(ResourceFile file)
    {
        UpdateStorage.ValidateRelativePath(file.Path);
        if (file.Path.Equals(".package.json", StringComparison.OrdinalIgnoreCase) || file.Size < 0 || file.Size > 64L * 1024 * 1024 * 1024 || !IsHash(file.Sha256))
            throw new InvalidDataException(UiLanguage.English ? "Invalid resource file metadata." : "资源文件元数据无效。");
        var extension = Path.GetExtension(file.Path);
        if (new[] { ".exe", ".dll", ".com", ".bat", ".cmd", ".ps1", ".psm1", ".psd1", ".msi", ".msp", ".scr", ".cpl", ".js", ".jse", ".vbs", ".vbe", ".wsf", ".wsh", ".hta", ".lnk", ".url", ".reg", ".sys" }.Contains(extension, StringComparer.OrdinalIgnoreCase))
            throw new InvalidDataException(UiLanguage.English ? "Map packages cannot contain executables or scripts." : "地图资源包不能包含可执行文件或脚本。");
    }

    internal static bool IsHash(string value) => value is not null && value.Length == 64 && value.All(char.IsAsciiHexDigit);

    public static Version RequireVersion(string value)
    {
        if (string.IsNullOrWhiteSpace(value) || value.Length > 100 || value.Any(c => !char.IsAsciiDigit(c) && c != '.') || !Version.TryParse(value, out var result) || result.Build < 0 || result.Revision < 0 || value.Split('.').Length != 4)
            throw new InvalidDataException(UiLanguage.English ? "The version must have four numeric parts, such as 2026.9.9.1." : "版本必须是四段数字，例如 2026.9.9.1。");
        return result;
    }

    // Payload trust comes from the pinned P-256 signature, not from the URL: nobody can forge a
    // manifest without the private key, and every downloaded byte is then checked against the SHA-256
    // digests recorded inside that signed manifest. The host list below is transport hygiene, not the
    // security boundary.
    //
    // These checks deliberately do NOT name the repository. They used to require the path to start
    // with "/kahvia-d/WWMAP-TOOLS/releases/", and that turned a repository rename into a
    // self-inflicted outage: the old path 301-redirects to the new one, so every installed client
    // rejected the redirect target and could not download the very update that carried the fix. Do
    // not put a repository name back in here.
    private static readonly string[] AllowedHosts =
    {
        "github.com",
        "release-assets.githubusercontent.com",
        "objects.githubusercontent.com",
        "raw.githubusercontent.com",
    };

    internal static void ValidateUrl(string value, bool asset)
    {
        if (!Uri.TryCreate(value, UriKind.Absolute, out var uri) || uri.Scheme != Uri.UriSchemeHttps || !uri.IsDefaultPort ||
            !string.IsNullOrEmpty(uri.UserInfo) || !string.IsNullOrEmpty(uri.Fragment) ||
            !AllowedHosts.Contains(uri.Host, StringComparer.OrdinalIgnoreCase))
            throw new InvalidDataException(UiLanguage.English ? "The update URL must use a trusted HTTPS source." : "更新地址必须是受信任的 HTTPS 来源。");
        if (uri.Host != "github.com") return; // The asset hosts carry opaque paths and expiring signatures.
        if (asset && !uri.AbsolutePath.Contains("/releases/download/", StringComparison.Ordinal))
            throw new InvalidDataException(UiLanguage.English ? "Resources must be downloaded from GitHub release attachments." : "资源下载地址必须是 GitHub Releases 附件。");
        if (!asset && !uri.AbsolutePath.Contains("/releases/", StringComparison.Ordinal))
            throw new InvalidDataException(UiLanguage.English ? "The release page must be on GitHub Releases." : "发行页地址必须是 GitHub Releases 地址。");
    }

    internal static void ValidateResponseUri(Uri? uri)
    {
        if (uri is null) return; // Test handlers may omit RequestMessage.
        ValidateUrl(uri.AbsoluteUri, asset: true);
    }

    // The hosts an update-manifest *source* may use, including its redirect targets. This list is
    // deliberately wider than AllowedHosts, and that is safe because the two rules guard different
    // things: AllowedHosts vets a URL that a *signed* catalog points a download at, while this one
    // only decides where we are willing to fetch the envelope from. Nothing fetched through it is
    // used before the pinned P-256 key verifies it, so a hostile source can at worst refuse to serve.
    // Gitee answers with a 302 to a signed, expiring raw.giteeusercontent.com URL, which is why that
    // host has to be accepted too.
    //
    // Do NOT merge these hosts into AllowedHosts: a mirror must never become somewhere a signed
    // catalog can point a download at.
    private static readonly string[] ManifestSourceHosts =
    {
        "raw.githubusercontent.com",
        "gitee.com",
    };

    internal static void ValidateManifestHost(Uri? uri)
    {
        if (uri is null) return; // Test handlers may omit RequestMessage.
        if (uri.Scheme != Uri.UriSchemeHttps || !uri.IsDefaultPort || !string.IsNullOrEmpty(uri.UserInfo) ||
            !(ManifestSourceHosts.Contains(uri.Host, StringComparer.OrdinalIgnoreCase) ||
              uri.Host.EndsWith(".giteeusercontent.com", StringComparison.OrdinalIgnoreCase)))
            throw new InvalidDataException(UiLanguage.English ? "The update manifest must come from a trusted HTTPS URL." : "更新清单来源必须是受信任的 HTTPS 地址。");
    }

    // Where a MirrorChyan download may live. Its download URL is a 302 from mirrorchyan.com to a numbered
    // CDN host - download2.mirrorchyan.com, observed on 2026-09-25 - carrying a time-limited auth_key, so the
    // redirect has to be followed rather than cached and the whole family of hosts accepted rather than one
    // spelling of it. Like the manifest sources, and unlike AllowedHosts, nothing here is trusted: the URL
    // comes from an unsigned answer, and every byte fetched through it is checked against the file records of
    // the signed catalog before it is used.
    internal static void ValidateMirrorHost(Uri? uri)
    {
        if (uri is null) return; // Test handlers may omit RequestMessage.
        if (uri.Scheme != Uri.UriSchemeHttps || !uri.IsDefaultPort || !string.IsNullOrEmpty(uri.UserInfo) ||
            !(uri.Host.Equals("mirrorchyan.com", StringComparison.OrdinalIgnoreCase) ||
              uri.Host.EndsWith(".mirrorchyan.com", StringComparison.OrdinalIgnoreCase)))
            throw new InvalidDataException(UiLanguage.English ? "MirrorChyan downloads must use its own HTTPS URLs." : "Mirror酱 的下载地址必须是它自己的 HTTPS 地址。");
    }
}
