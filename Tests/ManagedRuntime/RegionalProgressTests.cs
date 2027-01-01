using System.Text.Json;
using IMao_WinUI.Helpers;

internal static class RegionalProgressTests
{
    public static void Run(string root, Action<bool, string> check)
    {
        string path = Path.Combine(root, "regional-progress.json");
        var reader = new RegionalProgressReader();
        void Write(string key) => File.WriteAllText(path, "{\"points\":{\"" + key + "\":{\"completed\":true},\"8:no\":{\"completed\":false}}}");
        Write("8:a");
        var first = reader.ReadAsync(path).GetAwaiter().GetResult();
        check(first.CompletedKeys.SetEquals(["8:a"]), "regional progress reads completed points only");
        // An unchanged file must not be opened again: deny file contents while metadata remains available.
        using (var locked = new FileStream(path, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            var cached = reader.ReadAsync(path).GetAwaiter().GetResult();
            check(ReferenceEquals(first, cached), "unchanged progress reuses cached snapshot without reopening the file");
        }
        var stamp = File.GetLastWriteTimeUtc(path);
        Write("3:b");
        File.SetLastWriteTimeUtc(path, stamp.AddSeconds(2));
        var changed = reader.ReadAsync(path).GetAwaiter().GetResult();
        check(changed.CompletedKeys.Count == first.CompletedKeys.Count && changed.CompletedKeys.SetEquals(["3:b"])
            && !ReferenceEquals(first, changed), "same-count changes move completion to the correct region");
        // Native completion events bypass metadata caching, including restored timestamps.
        stamp = File.GetLastWriteTimeUtc(path);
        Write("8:c");
        File.SetLastWriteTimeUtc(path, stamp);
        var forced = reader.ReadAsync(path, force: true).GetAwaiter().GetResult();
        check(forced.CompletedKeys.SetEquals(["8:c"]), "explicit completion change refreshes identical file metadata");
        var missing = reader.ReadAsync(path + ".missing").GetAwaiter().GetResult();
        check(missing.CompletedKeys.Count == 0, "switching to a new ledger does not reuse previous progress");
        File.WriteAllText(path, "{");
        bool failed = false;
        try { reader.ReadAsync(path, true).GetAwaiter().GetResult(); }
        catch (JsonException) { failed = true; }
        check(failed, "invalid progress is reported rather than silently treated as zero completion");
        foreach (string invalidSchema in new[] { "[]", "{}", "{\"points\":[]}" })
        {
            File.WriteAllText(path, invalidSchema);
            failed = false;
            try { reader.ReadAsync(path, true).GetAwaiter().GetResult(); }
            catch (JsonException) { failed = true; }
            check(failed, "invalid progress schema is reported as a recoverable read failure: " + invalidSchema);
        }
        Write("8:d");
        check(reader.ReadAsync(path).GetAwaiter().GetResult().CompletedKeys.SetEquals(["8:d"]), "progress recovers after a failed read");
        File.Delete(path);
        check(reader.ReadAsync(path).GetAwaiter().GetResult().CompletedKeys.Count == 0, "deleted ledger clears cached completion");

        RunRegionResolverTests(root, check);
    }

    private static void RunRegionResolverTests(string root, Action<bool, string> check)
    {
        // 1. 构造含二级与三级子区域（children 的 mapState 为空串）的 country.json，验证跨 countryId 误标也能按坐标准确归属
        string countryPath = Path.Combine(root, "country-resolver.json");
        File.WriteAllText(countryPath, """
            [
              {
                "countryId": 1,
                "countrys": [
                  {
                    "stateId": 8, "mapState": "1", "xPosition": 0, "yPosition": 0,
                    "children": [{ "stateId": 8, "mapState": "", "xPosition": 10000, "yPosition": 10000 }]
                  },
                  { "stateId": 8, "mapState": "8", "xPosition": -700000, "yPosition": -50000 }
                ]
              },
              {
                "countryId": 3,
                "countrys": [
                  {
                    "stateId": 8, "mapState": "3", "xPosition": 800000, "yPosition": 600000,
                    "children": [{ "stateId": 8, "mapState": "", "xPosition": 940000, "yPosition": 590000 }]
                  },
                  { "stateId": 8, "mapState": "4", "xPosition": 1180000, "yPosition": 1330000 }
                ]
              },
              {
                "countryId": 4,
                "countrys": [
                  { "stateId": 8, "mapState": "6", "xPosition": -80000, "yPosition": -700000 }
                ]
              },
              {
                "countryId": 900,
                "countrys": [
                  {
                    "stateId": 8, "mapState": "", "xPosition": 300000, "yPosition": 120000,
                    "children": [{ "stateId": 8, "mapState": "", "xPosition": 291502, "yPosition": 123346 }]
                  },
                  { "stateId": 900, "mapState": "", "xPosition": 0, "yPosition": 0 }
                ]
              }
            ]
            """);

        var anchors = RegionalMapRegionResolver.LoadOverworldAnchors(countryPath);
        check(anchors.Count == 9, "overworld anchor loader includes both level-2 and level-3 state-8 anchors and skips sub-world states");
        check(anchors.Any(a => a.X == 940000 && a.RegionId == "laguna"), "level-3 child anchor with empty mapState inherits parent region");

        // 即使上游 countryId 全部误标为 1（瑝珑），仍应按真实坐标归属到对应大世界区域
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_04", 8, 1, 946752, 592535, anchors) == "laguna",
            "mislabelled countryId=1 point in Laguna resolves to laguna");
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_04", 8, 1, 1183800, 1374300, anchors) == "qiqiu",
            "mislabelled countryId=1 point in Qiqiu resolves to qiqiu");
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_01", 8, 1, -58700, -770900, anchors) == "roysurface",
            "mislabelled countryId=1 point in Roy Surface resolves to roysurface");
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_01", 8, 1, 283937, 117879, anchors) == "blackshores",
            "mislabelled countryId=1 point in Black Shores resolves to blackshores");
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_02", 8, 3, -695000, -80000, anchors) == "mengzhou",
            "mislabelled countryId=3 point in Mengzhou resolves to mengzhou");

        // 子世界点位直接按 stateId 归属，不受大世界锚点坐标影响
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_04", 912, 1, 0, 0, anchors) == "mengshutianluo",
            "sub-world stateId=912 resolves to mengshutianluo");
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_04", 909, 4, 0, 0, anchors) == "darkplain",
            "sub-world stateId=909 resolves to darkplain");

        // 缺少锚点表时退回按分类与 countryId 兜底
        var emptyAnchors = Array.Empty<OverworldRegionAnchor>();
        check(RegionalMapRegionResolver.ResolveRegionId("sx_lgn", 8, 1, 0, 0, emptyAnchors) == "laguna",
            "empty anchor table falls back to laguna for sx_lgn");
        check(RegionalMapRegionResolver.ResolveRegionId("qzx_04", 8, 4, 0, 0, emptyAnchors) == "roysurface",
            "empty anchor table falls back to countryId mapping");

        // 2. 使用仓库真实 KuroMap 数据回归核验（如果当前从仓库内运行）
        string? repoMapRoot = FindRepoKuroMapRoot();
        if (repoMapRoot is not null)
        {
            var realAnchors = RegionalMapRegionResolver.LoadOverworldAnchors(Path.Combine(repoMapRoot, "country.json"));
            var distinctRegions = realAnchors.Select(a => a.RegionId).Distinct(StringComparer.Ordinal).ToHashSet(StringComparer.Ordinal);
            using var manifest = JsonDocument.Parse(File.ReadAllBytes(Path.Combine(repoMapRoot, "manifest.json")));
            bool buffaloSnapshot = manifest.RootElement.GetProperty("resourceVersion").GetString() == "3538E23D9AF44531BB17D2486E8DF487";
            if (buffaloSnapshot)
            {
                check(realAnchors.Count >= 100 && distinctRegions.SetEquals(["jinzhou", "mengzhou", "blackshores", "laguna", "qiqiu", "roysurface", "buffalo"]),
                    "4.0 loads all seven World regions with a dedicated Buffalo Mountains region");
                check(RegionalMapRegionResolver.ResolveRegionId("qzx_02", 8, 1, 1226216, -307161, realAnchors) == "buffalo",
                    "a mislabelled underwater chest belongs to Buffalo Mountains by location");
                check(RegionalMapRegionResolver.ResolveRegionId("qzx_02", 8, 5, 0, 0, []) == "buffalo",
                    "New Federation has its own fallback when anchors are unavailable");
            }
            else
            {
                check(realAnchors.Count >= 100 && distinctRegions.SetEquals(["jinzhou", "mengzhou", "blackshores", "laguna", "qiqiu", "roysurface"]),
                    "real country.json loads full level-2/level-3 anchors for all 6 overworld regions");
            }
            int buffaloPoints = 0, buffaloCollectibles = 0, buffaloExceptions = 0, buffaloExceptionCollectibles = 0;
            using var catalog = JsonDocument.Parse(File.ReadAllBytes(Path.Combine(repoMapRoot, "catalogs", "catalog-8.json")));
            var collectibles = catalog.RootElement.EnumerateArray().Single(c => c.GetProperty("name").GetString() == "收集物")
                .GetProperty("children").EnumerateArray().Select(c => c.GetProperty("id").GetString()).ToHashSet();

            byte[] worldBytes = File.ReadAllBytes(Path.Combine(repoMapRoot, "states", "state-8.json"));
            using var state8 = JsonDocument.Parse(worldBytes);
            int jinzhouRadiant = 0;
            var mislabelledCheck = new Dictionary<string, string>(StringComparer.Ordinal);
            bool allSxLgnInLaguna = true;
            bool allSxQqInQiqiu = true;

            foreach (var group in state8.RootElement.EnumerateArray())
            {
                string rawId = group.TryGetProperty("id", out var idEl) ? idEl.GetString() ?? "" : "";
                string typeId = RegionalMapRegionResolver.NormalizeOfficialId(rawId);
                if (!group.TryGetProperty("location", out var locs) || locs.ValueKind != JsonValueKind.Array) continue;

                foreach (var loc in locs.EnumerateArray())
                {
                    string pid = loc.TryGetProperty("id", out var pEl) ? pEl.GetString() ?? "" : "";
                    int sid = loc.TryGetProperty("stateId", out var sEl) && sEl.TryGetInt32(out int sv) ? sv : 8;
                    int cid = loc.TryGetProperty("countryId", out var cEl) && cEl.ValueKind != JsonValueKind.Null && cEl.TryGetInt32(out int cv) ? cv : 1;
                    double x = loc.TryGetProperty("x", out var xEl) && xEl.TryGetDouble(out double xv) ? xv : 0;
                    double y = loc.TryGetProperty("y", out var yEl) && yEl.TryGetDouble(out double yv) ? yv : 0;
                    string reg = RegionalMapRegionResolver.ResolveRegionId(typeId, sid, cid, x, y, realAnchors);
                    if (reg == "buffalo")
                    {
                        ++buffaloPoints;
                        if (cid == 1) ++buffaloExceptions;
                        if (collectibles.Contains(rawId))
                        {
                            ++buffaloCollectibles;
                            if (cid == 1) ++buffaloExceptionCollectibles;
                        }
                    }
                    if (pid == "1584162721042874368")
                        check(cid == 1 && reg == "buffalo" && loc.GetProperty("level").GetString() == "-3/78", "raw country and underwater floor identity preserved");

                    if (typeId == "qzx_04")
                    {
                        if (reg == "jinzhou") ++jinzhouRadiant;
                        if (pid is "1357474586609147904" or "1408785257487798272" or "1410647080185405440" or "1410647833725710336")
                            mislabelledCheck[pid] = reg;
                    }
                    else if (typeId == "sx_lgn" && reg != "laguna") allSxLgnInLaguna = false;
                    else if (typeId == "sx_qq" && reg != "qiqiu") allSxQqInQiqiu = false;
                }
            }

            // The two reviewed 4.0 snapshots share one catalog version.
            if (buffaloSnapshot && Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(worldBytes)) ==
                "7B658A50D92AD81B443D330BE0EDF48731A1D498BE86B432FDE9DE8C01A0F759")
                check((buffaloPoints, buffaloCollectibles, buffaloExceptions, buffaloExceptionCollectibles) == (2931, 280, 19, 18),
                    $"Buffalo refresh adds 178 points without changing collectibles or country exceptions ({buffaloPoints}/{buffaloCollectibles}/{buffaloExceptions}/{buffaloExceptionCollectibles})");
            else if (buffaloSnapshot)
                check((buffaloPoints, buffaloCollectibles, buffaloExceptions, buffaloExceptionCollectibles) == (2753, 280, 19, 18),
                    $"Buffalo points/collectibles and country exceptions match 4.0 ({buffaloPoints}/{buffaloCollectibles}/{buffaloExceptions}/{buffaloExceptionCollectibles})");
            check(jinzhouRadiant == 32, $"real state-8.json resolves exactly 32 Radiant Tidal Heritage chests in Jinzhou (got {jinzhouRadiant})");
            check(mislabelledCheck.GetValueOrDefault("1357474586609147904") == "laguna"
                && mislabelledCheck.GetValueOrDefault("1408785257487798272") == "qiqiu"
                && mislabelledCheck.GetValueOrDefault("1410647080185405440") == "qiqiu"
                && mislabelledCheck.GetValueOrDefault("1410647833725710336") == "qiqiu",
                "all 4 mislabelled countryId=1 Radiant chests resolve to their true Rinascita regions");
            check(allSxLgnInLaguna && allSxQqInQiqiu,
                "all sx_lgn and sx_qq points resolve to laguna and qiqiu purely by coordinates");
        }
    }

    private static string? FindRepoKuroMapRoot()
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            string candidate = Path.Combine(dir.FullName, "Assets", "KuroMap");
            if (File.Exists(Path.Combine(candidate, "country.json")) &&
                File.Exists(Path.Combine(candidate, "states", "state-8.json")))
                return candidate;
        }
        return null;
    }
}
