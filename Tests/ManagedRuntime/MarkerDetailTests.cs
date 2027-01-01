using IMao_WinUI.Models;
using IMao_WinUI.Core.Updates;
using IMao_WinUI.Services;
using System.Net;
using System.Net.Http;
using System.Text;
using System.Text.Json;

internal static class MarkerDetailTests
{
    public static async Task RunAsync(string testRoot, Action<bool, string> check)
    {
        string directory = Path.Combine(testRoot, "marker-details-" + Guid.NewGuid().ToString("N"));
        string map = Path.Combine(directory, "map");
        string cache = Path.Combine(directory, "cache");
        Directory.CreateDirectory(Path.Combine(map, "states"));
        File.WriteAllText(Path.Combine(map, "states", "state-8.json"), """
            [{"id":"sx·qq","name":"声匣·七丘","location":[
              {"id":"1409977912641277952","stateId":8,"countryId":3,"description":"本地提示：在桥下","floorId":"16","level":"-2/16"},
              {"id":"1409977912641277953","stateId":8,"countryId":3,"description":"另一个点"}]}]
            """);
        var selection = new MarkerSelection { PointId = "1409977912641277952", StateId = 8, CountryId = 3, NameId = "sx_qq" };
        const string pictureUrl = "https://prod-alicdn-community.kurobbs.com/forum/test.png";
        string payload = JsonSerializer.Serialize(new
        {
            code = 200,
            data = new { id = selection.PointId, name = "声匣·七丘 · 攻略", stateId = 8,
                content = new { description = "在线图文攻略", picturesUrl = new[] { pictureUrl, pictureUrl,
                    "http://prod-alicdn-community.kurobbs.com/test.png", "https://kurobbs.com.attacker.test/image.png", "file:///C:/secret.png" },
                    linkVisible = true, link = new { href = "https://www.kurobbs.com/mc/post/test" } } }
        });
        int calls = 0;
        bool requestCorrect = false;
        using var client = new HttpClient(new CallbackHandler(async (request, token) =>
        {
            calls++;
            requestCorrect = request.Method == HttpMethod.Post && request.RequestUri!.AbsoluteUri ==
                "https://api.kurobbs.com/map/core/position/getDetailOnline" && request.Headers.GetValues("source").Single() == "h5" &&
                request.Headers.GetValues("wiki_type").Single() == "10" && request.Headers.GetValues("state_id").Single() == "8" &&
                await request.Content!.ReadAsStringAsync(token) == "id=1409977912641277952" && !request.Headers.Contains("Authorization");
            return JsonResponse(payload);
        }));
        using var service = new MarkerDetailService(map, cache, client);
        var free = new MarkerSelection { ProfileId = "local", StateId = 8, PointId = "free:1", StopKind = "free",
            RouteId = "free-route", FreeCategory = "collectible", FreeIcon = "number", LocalName = "自由点 · 数字 · 第 1 个点" };
        var freeDetail = await service.GetLocalAsync(free);
        var freeOnline = await service.GetOnlineAsync(free, freeDetail);
        check(calls == 0 && freeDetail.Name == free.LocalName && freeDetail.SourceUrl.Length == 0 &&
            freeOnline.Detail.Description.Contains("收集物"), "free guides use local metadata without querying or linking upstream points");
        MarkerDetail local = await service.GetLocalAsync(selection);
        check(local.Description == "本地提示：在桥下" && local.PointId == selection.PointId && local.FloorId == "16" && local.Level == "-2/16",
            "marker details preserve exact official ID and offline text/layer metadata");
        check(local.SourceUrl.Contains("typeId=sx%C2%B7qq") && local.SourceUrl.Contains("pointId=1409977912641277952"),
            "marker detail source link restores official type aliases without changing point IDs");
        var markers = await service.GetStateMarkersAsync(8);
        check(markers.Count == 2 && markers.All(marker => marker.Scene == "World" && marker.NameId == "sx_qq"),
            "marker catalog includes unselected points and converts official aliases for runtime use");
        // Keep the raw-only compatibility checks above. Newly staged runtime files
        // contain catalog labels even when a position group had an enemy tag name.
        Directory.CreateDirectory(Path.Combine(map, "runtime"));
        File.WriteAllText(Path.Combine(map, "runtime", "itemsData_World.json"), """
            [{"id":"sx_qq","name":"目录名称","location":[
              {"id":"1409977912641277952","stateId":8,"countryId":3,"description":"本地提示：在桥下","floorId":"16","level":"-2/16"}]}]
            """);
        using (var staged = new MarkerDetailService(map, cache, client))
        {
            var detail = await staged.GetLocalAsync(selection);
            check(detail.Name == "目录名称" && detail.Description == local.Description && detail.TypeId == local.TypeId &&
                  detail.PointId == local.PointId && detail.SourceUrl == local.SourceUrl,
                "offline guide uses runtime catalog name without changing the official identity or description");
        }
        var online = await service.GetOnlineAsync(selection, local);
        check(requestCorrect && online.Detail.Description == "在线图文攻略" && online.Detail.PictureUrls.SequenceEqual([pictureUrl]) &&
            online.Detail.GuideUrl == "https://www.kurobbs.com/mc/post/test",
            "public detail request carries exact ID and validated official media without account credentials");
        var cached = await service.GetOnlineAsync(selection, local);
        check(calls == 1 && cached.FromCache && cached.Detail.Description == online.Detail.Description,
            "fresh detail cache reopens without a second HTTP request");

        using var failureClient = new HttpClient(new CallbackHandler((_, _) => throw new HttpRequestException("offline")));
        using var offlineService = new MarkerDetailService(map, cache, failureClient);
        var fallback = await offlineService.GetOnlineAsync(selection, local, refresh: true);
        check(fallback.FromCache && fallback.Detail.Description == online.Detail.Description && fallback.Status.Contains("缓存"),
            "network failure retains cached guides and exposes offline status");

        using var wrongClient = new HttpClient(new CallbackHandler((_, _) => Task.FromResult(JsonResponse(payload.Replace(selection.PointId, "1409977912641277953")))));
        using var wrongService = new MarkerDetailService(map, Path.Combine(cache, "wrong"), wrongClient);
        var wrong = await wrongService.GetOnlineAsync(selection, local);
        check(wrong.Detail == local && !Directory.Exists(Path.Combine(cache, "wrong", "details")),
            "detail response for a different point cannot replace or poison the selected point cache");

        using var pendingClient = new HttpClient(new CallbackHandler(async (_, token) => { await Task.Delay(Timeout.Infinite, token); return JsonResponse(payload); }));
        using var pendingService = new MarkerDetailService(map, Path.Combine(cache, "pending"), pendingClient);
        using var cancellation = new CancellationTokenSource();
        Task<MarkerDetailResult> pending = pendingService.GetOnlineAsync(selection, local, cancellation.Token);
        cancellation.Cancel();
        bool canceled = false;
        try { await pending; } catch (OperationCanceledException) { canceled = true; }
        check(canceled, "switching selected markers cancels pending guide requests rather than returning stale data");

        check(!MarkerDetailService.TryGetPictureUri("https://kurobbs.com.attacker.test/image.png", out _) &&
            !MarkerDetailService.TryGetPictureUri("https://attacker@prod-alicdn-community.kurobbs.com/image.png", out _) &&
            !MarkerDetailService.TryGetExternalUri("javascript:alert(1)", out _) &&
            !MarkerDetailService.TryGetExternalUri("https://127.0.0.1/admin", out _) &&
            !MarkerDetailService.TryGetExternalUri("https://localhost/settings", out _) &&
            !MarkerDetailService.TryGetExternalUri("https://community.kurobbs.com:444/path", out _),
            "guide URLs reject unsafe schemes, impersonated media hosts, credentials, local addresses and custom ports");
        bool rejectedId = false;
        try { await service.GetLocalAsync(selection with { PointId = "../../outside" }); } catch (ArgumentException) { rejectedId = true; }
        check(rejectedId, "point IDs cannot escape the guide cache directory");

        int imageCalls = 0;
        byte[] png = Convert.FromBase64String("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aB2kAAAAASUVORK5CYII=");
        using var imageClient = new HttpClient(new CallbackHandler((request, _) =>
        {
            imageCalls++;
            var response = new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(png), RequestMessage = request };
            response.Content.Headers.ContentType = new("image/png");
            return Task.FromResult(response);
        }));
        using var imageService = new MarkerDetailService(map, cache, imageClient);
        string imagePath = await imageService.GetPicturePathAsync(pictureUrl);
        check(File.ReadAllBytes(imagePath).SequenceEqual(png) && await imageService.GetPicturePathAsync(pictureUrl) == imagePath && imageCalls == 1,
            "official guide image downloads are cached locally and reused");
        using var invalidImageClient = new HttpClient(new CallbackHandler((_, _) =>
        {
            var response = new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent("<html>not an image</html>") };
            response.Content.Headers.ContentType = new("image/png");
            return Task.FromResult(response);
        }));
        using var invalidImageService = new MarkerDetailService(map, Path.Combine(cache, "invalid-images"), invalidImageClient);
        bool invalidImage = false;
        try { await invalidImageService.GetPicturePathAsync(pictureUrl); } catch (InvalidDataException) { invalidImage = true; }
        check(invalidImage, "HTML disguised as an image is rejected before it enters the image cache");
        const string transform = "?x-oss-process=image/resize,w_640/quality,q_80/format,webp";
        foreach (string url in new[] { pictureUrl + "?signature=s", pictureUrl + "#fragment", pictureUrl + "?",
            pictureUrl + ".gif", pictureUrl + ".webp", pictureUrl.Replace("prod-alicdn-community", "static"),
            pictureUrl.Replace("https:", "http:"), pictureUrl.Replace("kurobbs.com", "kurobbs.com.invalid") })
            check(MarkerDetailService.PreviewUri(url) is null, "transforms only apply to plain public CDN PNG or JPEG URLs");
        check(MarkerDetailService.PreviewUri(pictureUrl.Replace(".png", ".JPEG"))?.AbsoluteUri ==
            pictureUrl.Replace(".png", ".JPEG") + transform, "the CDN generates a 640px WebP preview");
        var cachedImage = await imageService.GetPreviewAsync(pictureUrl);
        check(cachedImage.Path == imagePath && !cachedImage.Preview && imageCalls == 1, "an existing original skips the preview transfer");
        var media = new List<string>();
        using var transport = new HttpClient(new CallbackHandler((request, _) =>
        {
            var uri = request.RequestUri!;
            media.Add(uri.AbsoluteUri);
            bool preview = uri.Query == transform;
            if (preview && uri.AbsolutePath.EndsWith("offline.png")) throw new HttpRequestException("offline");
            var content = new ByteArrayContent(preview && !uri.AbsolutePath.EndsWith("wrong.png")
                ? Encoding.ASCII.GetBytes("RIFF....WEBP....") : png);
            content.Headers.ContentType = new(preview ? "image/webp" : "image/png");
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = content, RequestMessage = request });
        }));
        var previousLanguage = UiLanguage.English ? "en-US" : "zh-CN";
        UiLanguage.Apply("zh-CN");
        using (var chinese = new MarkerDetailService(map, Path.Combine(cache, "zh"), transport))
        {
            await chinese.PrefetchPreviewAsync(pictureUrl, default);
            check(media.Count == 0, "Chinese sessions never prefetch a thumbnail");
            var originalImage = await chinese.GetPreviewAsync(pictureUrl);
            check(!originalImage.Preview && media.SequenceEqual([pictureUrl]),
                "Chinese guides request the original without a CDN transform");
        }
        media.Clear();
        UiLanguage.Apply("en-US");
        using var previews = new MarkerDetailService(map, Path.Combine(cache,"preview"), transport);
        var small = await previews.GetPreviewAsync(pictureUrl);
        check(small.Preview && media.SequenceEqual([pictureUrl + transform]), "reading a guide downloads only its preview");
        string full = await previews.GetPicturePathAsync(pictureUrl);
        check(small.Path != full && File.Exists(small.Path) && File.ReadAllBytes(full).SequenceEqual(png) &&
            media.SequenceEqual([pictureUrl + transform, pictureUrl]), "the original remains independently cached on enlargement");
        foreach (var suffix in new[] { "offline", "wrong" })
        {
            var url = pictureUrl.Replace("test",suffix);
            var recovered = await previews.GetPreviewAsync(url);
            check(!recovered.Preview && File.ReadAllBytes(recovered.Path).SequenceEqual(png) &&
                media.TakeLast(2).SequenceEqual([url + transform, url]), "failed preview falls back to the validated original");
        }
        media.Clear();
        var next = pictureUrl.Replace("test","next");
        await previews.PrefetchPreviewAsync(next, default);
        await previews.PrefetchPreviewAsync(pictureUrl + "?signed", default);
        check((await previews.GetPreviewAsync(next)).Preview && media.SequenceEqual([next + transform]),
            "prefetch warms one thumbnail and never speculatively downloads originals");
        using var stopped = new CancellationTokenSource();
        stopped.Cancel();
        bool stoppedEarly = false;
        try { await previews.GetPreviewAsync(next, stopped.Token); } catch (OperationCanceledException) { stoppedEarly = true; }
        check(stoppedEarly && media.Count == 1, "cancelled page loads do not retry the original");

        media.Clear();
        using var navigation = new HttpClient(new CallbackHandler((request, _) =>
        {
            media.Add(request.RequestUri!.AbsoluteUri);
            if (request.Method == HttpMethod.Post) return Task.FromResult(JsonResponse(payload));
            var content = new ByteArrayContent(Encoding.ASCII.GetBytes("RIFF....WEBP...."));
            content.Headers.ContentType = new("image/webp");
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = content, RequestMessage = request });
        }));
        using var target = new MarkerDetailService(map, Path.Combine(cache,"target"), navigation);
        await target.PrefetchGuideAsync(free, default);
        await target.PrefetchGuideAsync(selection with { Completed = true }, default);
        check(media.Count == 0, "custom and completed targets cannot cause background downloads");
        await Task.WhenAll(target.PrefetchGuideAsync(selection, default), target.PrefetchGuideAsync(selection, default));
        check((await target.GetOnlineAsync(selection, local)).FromCache && (await target.GetPreviewAsync(pictureUrl)).Preview &&
            media.SequenceEqual(["https://api.kurobbs.com/map/core/position/getDetailOnline", pictureUrl + transform]),
            "navigation warms one guide and one preview, then reuses both caches");
        check(MarkerDetailService.PreviewUri(pictureUrl.Replace("test", new string('a', 8170))) is null,
            "a transformed URL cannot exceed the native URL limit");
        UiLanguage.Apply(previousLanguage);
    }

    private static HttpResponseMessage JsonResponse(string payload) => new(HttpStatusCode.OK)
    { Content = new StringContent(payload, Encoding.UTF8, "application/json") };

    private sealed class CallbackHandler(Func<HttpRequestMessage, CancellationToken, Task<HttpResponseMessage>> callback) : HttpMessageHandler
    {
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken) => callback(request, cancellationToken);
    }
}
