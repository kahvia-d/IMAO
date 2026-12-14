using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Core.KuroSync;
using IMao_WinUI.Core.Services;
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using Microsoft.Extensions.Options;

internal static class KuroAutoSyncTests
{
    /// <summary>
    /// Automatic sync is opt-in, survives a restart, and gives up loudly instead
    /// of retrying a pass that has nothing to work with.
    /// </summary>
    public static async Task RunAsync(string root, Action<bool, string> check)
    {
        var options = Options.Create(new LocalSettingsOptions
        {
            ApplicationDataFolder = root,
            LocalSettingsFile = "auto-sync-settings.json"
        });
        var settings = new LocalSettingsService(new FileService(), options);
        // The synchronization target is the current ledger, so the test needs a real list:
        // the seeded default ledger is unbound, then bound to the test account.
        var accounts = new LocalAccountCatalog(Path.Combine(root, "auto-sync-accounts", "accounts.json"),
            Path.Combine(root, "auto-sync-accounts", "profiles"));
        var core = new CoreHostService(Path.Combine(root, "auto-sync-core"),
            new RuntimeConfigurationStore(Path.Combine(root, "auto-sync-runtime.json")),
            new LocalItemFilter(Path.Combine(root, "auto-sync-filters.json"), Path.Combine(root, "auto-sync-legacy.json")),
            accounts);

        var sync = new KuroProgressSyncService(core, Path.Combine(root, "auto-sync-kuro"));
        using (var auto = new KuroAutoSyncService(sync, settings, core))
        {
            await auto.InitializeAsync();
            check(!auto.IsEnabled && auto.Status.Contains("未启用"), "automatic sync stays off until the player turns it on");

            await auto.SetEnabledAsync(true);
            check(auto.IsEnabled && await settings.ReadSettingAsync<bool?>(KuroSyncSettings.Automatic) == true,
                "turning automatic sync on is persisted for the next start");

            check(await auto.RunOnceAsync() is null && auto.Status.Contains("绑定"),
                "an automatic pass over a ledger with no Kuro binding pauses instead of failing");

            check(accounts.TryBind(accounts.ActiveId, "424242", out _), "the current ledger can be bound to a Kuro account");
            check(await auto.RunOnceAsync() is null && auto.Status.Contains("凭据"),
                "a bound ledger without a local credential pauses the automatic pass");

            // The timer calls this from a thread-pool thread, so the pass must not
            // assume it runs on the UI thread.
            bool? background = await Task.Run(async () => await auto.RunOnceAsync() is null);
            check(background == true && auto.Status.Length > 0,
                "an automatic pass started from the timer thread completes safely");

            await auto.SetEnabledAsync(false);
            check(!auto.IsEnabled && await settings.ReadSettingAsync<bool?>(KuroSyncSettings.Automatic) == false,
                "turning automatic sync off is persisted too");

            // Disposing with an armed timer must not surface a late callback error.
            await auto.SetEnabledAsync(true);
        }
        await Task.Delay(50);

        await settings.SaveSettingAsync(KuroSyncSettings.Automatic, true);
        using var reopened = new KuroAutoSyncService(sync, settings, core);
        await reopened.InitializeAsync();
        check(reopened.IsEnabled, "a new session restores the saved automatic switch");

        await settings.SaveSettingAsync(KuroSyncSettings.State, 8);
        var ticket = await reopened.PrepareHandoffAsync();
        check(ticket is { State: 8, Failures: 0 } && ticket.Profile == accounts.ActiveId &&
            ticket.Due > Environment.TickCount64 && ticket.Due <= Environment.TickCount64 + 30000,
            "background handoff carries the active ledger, region and remaining startup deadline");
        check(await reopened.PrepareHandoffAsync() is null, "a paused auto sync cannot hand off twice");
        reopened.RollbackHandoff();
        var second = await reopened.PrepareHandoffAsync();
        check(second == ticket, "rejected tray handoff restores the original deadline without a fresh delay");
        using (var worker = new KuroAutoSyncService(sync, null, core))
        {
            worker.ResumeHandoff(ticket! with { Failures = 3 });
            var returned = await worker.PrepareHandoffAsync();
            check(returned == (ticket! with { Failures = 3 }), "restoring the UI preserves automatic sync backoff and region");
            bool refused = false;
            try { worker.ResumeHandoff(ticket! with { Profile = "different" }); }
            catch (InvalidOperationException) { refused = true; }
            check(refused, "a worker cannot resume synchronization for another ledger");
        }
        reopened.RollbackHandoff();
        using (var expired = new KuroAutoSyncService(sync, null, core))
        {
            expired.ResumeHandoff(ticket! with { Due = Environment.TickCount64 - 1, Failures = 2 });
            var until = Environment.TickCount64 + 5000;
            while ((expired.Busy || !expired.Status.Contains("凭据")) && Environment.TickCount64 < until)
                await Task.Delay(20);
            var next = await expired.PrepareHandoffAsync();
            check(next is { Failures: 0 } && next.Due - Environment.TickCount64 > 590000 &&
                expired.Status.Contains("凭据"), "overdue background timer runs offline and returns its next normal deadline");
        }

        // Immediate push reads the same completion event the native core publishes.
        static string Event(string source, string profile, bool completed) =>
            "{\"type\":\"markerCompletionChanged\",\"source\":\"" + source + "\",\"profileId\":\"" + profile + "\"," +
            "\"point\":{\"sceneName\":\"World\",\"nameId\":\"cx_01\",\"stateId\":8,\"pointId\":\"1523072607719899136\"," +
            "\"completed\":" + (completed ? "true" : "false") + ",\"revision\":7}}";
        using (var document = System.Text.Json.JsonDocument.Parse(Event("local", "kuro_424242", true)))
        {
            check(KuroLocalChange.TryRead(document.RootElement, "kuro_424242", out var change) &&
                change.StateId == 8 && change.PointId == "1523072607719899136" && change.PositionType == "cx_01" &&
                change.Completed && change.Revision == 7 && change.Key == "8:1523072607719899136",
                "a local completion event carries everything the upload needs");
            check(!KuroLocalChange.TryRead(document.RootElement, "kuro_99999", out _),
                "a completion for another profile is not pushed to this account");
        }
        using (var document = System.Text.Json.JsonDocument.Parse(Event("cloud", "kuro_424242", true)))
            check(!KuroLocalChange.TryRead(document.RootElement, "kuro_424242", out _),
                "a downloaded completion is never echoed back to the store");
        using (var document = System.Text.Json.JsonDocument.Parse("{\"type\":\"markerCompletionChanged\",\"source\":\"local\",\"profileId\":\"kuro_424242\",\"point\":{\"stateId\":8,\"pointId\":\"1\"}}"))
            check(!KuroLocalChange.TryRead(document.RootElement, "kuro_424242", out _),
                "a completion without an upload identity is refused");

        var pushed = await sync.PushLocalChangeAsync("kuro_424242", new KuroLocalChange(8, "1", "cx_01", true, 1));
        check(!pushed && core.LastFault.Length == 0,
            "an immediate push without a local credential stays off the wire and does not fault the core");

        // The defect a player reported on 2026-09-27: the record book was bound correctly and the
        // extension had stored a credential, but under the account's name — and the desktop looked
        // it up by the record book's id, so a connected account read as "not connected" and
        // reconnecting could never help. See Docs/KuroSyncCredentialNaming_20260927.md.
        var vault = new KuroTokenVault(Path.Combine(root, "auto-sync-kuro"));
        check(accounts.TryBind(accounts.ActiveId, "515151", out _),
            "the current record book is bound to the account being tested");
        check(!sync.IsConnected(accounts.ActiveId) && !sync.DescribeCredential(accounts.ActiveId).Usable,
            "a bound record book with no credential on this machine is not connected");
        vault.Save(KuroTokenVault.AccountCredentialId("515151"), "token-515151", "515151");
        check(sync.IsConnected(accounts.ActiveId),
            "a credential stored under the bound account is found even though the record book is not named after it");
        check(sync.DescribeCredential(accounts.ActiveId) is { HasCredential: true, Usable: true },
            "the interface can say the record book is ready to sync");
        check(accounts.TryCreate("别的账号", "616161", out var otherLedger, out _) && otherLedger is not null,
            "a second record book bound to another account can exist");
        check(!sync.IsConnected(otherLedger!.Id) &&
            sync.DescribeCredential(otherLedger.Id).Message.Contains("616161") &&
            sync.DescribeCredential(otherLedger.Id).Message.Contains("515151"),
            "another account's credential is never borrowed, and the message names the accounts this machine does have");
        check(accounts.TryBind(otherLedger.Id, "", out _) && !sync.DescribeCredential(otherLedger.Id).Usable,
            "an unbound record book reports that it cannot sync yet");
    }
}
