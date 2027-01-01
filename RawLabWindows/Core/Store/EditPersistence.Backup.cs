using System.Collections.Concurrent;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

public sealed record StoreBackupEntryOutcome(
    string Status,
    string Date,
    string Path,
    string Error);

public sealed record StoreBackupOutcome(
    StoreBackupEntryOutcome Edits,
    StoreBackupEntryOutcome Presets);

public sealed record StoreRecoveryNotice(
    bool RecoveredFromBackup,
    string BackupDate,
    string QuarantinedFile)
{
    public string FormatMessage()
    {
        if (RecoveredFromBackup && !string.IsNullOrEmpty(BackupDate))
        {
            if (string.IsNullOrEmpty(QuarantinedFile))
                return Loc.Format("没有找到编辑库，已用 {0} 的备份恢复。这之后的调整可能丢失。", BackupDate);
            return Loc.Format("编辑库损坏，已用 {0} 的备份恢复。这之后的调整可能丢失；损坏的文件保留在同一文件夹。", BackupDate);
        }
        return Loc.Text("编辑库损坏，也没有可用的备份，已新建一个空库；损坏的文件保留在同一文件夹。");
    }
}

// 协调 Windows 端编辑库的后台每日备份：启动后低优先级执行一次，跨天后的首次保存再执行一次。
internal sealed class EditStoreDailyBackupCoordinator
{
    private static readonly ConcurrentDictionary<EditStoreDailyBackupCoordinator, string> ActiveCoordinators = new();

    private readonly object gate = new();
    private readonly string directoryKey;
    private bool enabled;
    private bool inFlight;
    private string? settledDay;
    private Func<DateTime> dateProvider = static () => DateTime.Now;
    private Action<StoreBackupOutcome?, bool>? onExecuted;
    private Action<string, Exception?>? onDiagnostic;
    private Task? activeTask;

    internal EditStoreDailyBackupCoordinator(string directoryKey)
    {
        this.directoryKey = directoryKey;
        ActiveCoordinators[this] = directoryKey;
    }

    internal static void WaitAllForDirectory(string fullDir)
    {
        foreach (var pair in ActiveCoordinators)
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(pair.Value, fullDir))
                pair.Key.WaitForPending();
        }
    }

    private static string LocalDayString(DateTime date) =>
        date.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);

    internal void Start(
        EditStore store,
        Func<DateTime>? dateProvider = null,
        Action<StoreBackupOutcome?, bool>? onExecuted = null,
        Action<string, Exception?>? onDiagnostic = null)
    {
        string day;
        lock (gate)
        {
            enabled = true;
            this.dateProvider = dateProvider ?? (static () => DateTime.Now);
            this.onExecuted = onExecuted;
            this.onDiagnostic = onDiagnostic;
            day = LocalDayString(this.dateProvider());
            if (inFlight) return;
            inFlight = true;
            activeTask = DispatchBackup(store, day);
        }
    }

    internal void NotifySaveSucceeded(EditStore store)
    {
        string day;
        lock (gate)
        {
            if (!enabled || inFlight) return;
            day = LocalDayString(dateProvider());
            if (string.Equals(settledDay, day, StringComparison.Ordinal)) return;
            inFlight = true;
            activeTask = DispatchBackup(store, day);
        }
    }

    internal void WaitForPending()
    {
        Task? toWait;
        lock (gate) toWait = activeTask;
        if (toWait != null && !toWait.IsCompleted)
        {
            try { toWait.Wait(); } catch { }
        }
    }

    internal void StopAndWait()
    {
        lock (gate) enabled = false;
        WaitForPending();
        ActiveCoordinators.TryRemove(this, out _);
    }

    private Task DispatchBackup(EditStore store, string day) =>
        Task.Run(() =>
        {
            StoreBackupOutcome? outcome = null;
            Action<string, Exception?>? diagCallback;
            lock (gate) diagCallback = onDiagnostic;

            try
            {
                outcome = store.RunBackupIfDue();
            }
            catch (Exception error)
            {
                var msg = $"Edit store daily backup failed: {error.Message}";
                Trace.TraceWarning(msg);
                try { diagCallback?.Invoke(msg, error); } catch { }
            }

            if (outcome != null)
            {
                if (string.Equals(outcome.Edits.Status, "failed", StringComparison.Ordinal))
                {
                    var msg = $"Edits daily backup failed: {outcome.Edits.Error}";
                    Trace.TraceWarning(msg);
                    try { diagCallback?.Invoke(msg, new IOException(outcome.Edits.Error)); } catch { }
                }
                if (string.Equals(outcome.Presets.Status, "failed", StringComparison.Ordinal))
                {
                    var msg = $"Presets daily backup failed: {outcome.Presets.Error}";
                    Trace.TraceWarning(msg);
                    try { diagCallback?.Invoke(msg, new IOException(outcome.Presets.Error)); } catch { }
                }
            }

            Action<StoreBackupOutcome?, bool>? callback;
            lock (gate)
            {
                callback = onExecuted;
                // 仅在当天已创建、已存在或失败时标记当天完成；空库或未改动则等待后续保存再试。
                var status = outcome?.Edits.Status;
                if (status == null || status is "created" or "already_exists" or "failed")
                    settledDay = day;
                inFlight = false;
            }

            try { callback?.Invoke(outcome, false); } catch { }
        });
}

public sealed partial class EditStore
{
    private EditStoreDailyBackupCoordinator? dailyBackupCoordinator;

    internal StoreBackupOutcome? RunBackupIfDue()
    {
        if (nativeDataDir == null) return null;
        // 绝不持有 nativeProcessGate，避免慢盘备份挡住前台保存。
        using var lease = AcquireNativeLease();
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_store_backup_if_due(lease.Handle.DangerousGetHandle(), ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != Native.StatusOk)
            throw new IOException(NativeStoreError(lease.Handle, "Store daily backup failed."));
        if (string.IsNullOrWhiteSpace(json))
            return null;

        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        return new StoreBackupOutcome(
            ParseBackupEntry(root, "edits"),
            ParseBackupEntry(root, "presets"));
    }

    private static StoreBackupEntryOutcome ParseBackupEntry(JsonElement root, string propertyName)
    {
        if (!root.TryGetProperty(propertyName, out var el) || el.ValueKind != JsonValueKind.Object)
            return new StoreBackupEntryOutcome("", "", "", "");
        return new StoreBackupEntryOutcome(
            Status: el.TryGetProperty("status", out var s) && s.ValueKind == JsonValueKind.String ? s.GetString() ?? "" : "",
            Date: el.TryGetProperty("date", out var d) && d.ValueKind == JsonValueKind.String ? d.GetString() ?? "" : "",
            Path: el.TryGetProperty("path", out var p) && p.ValueKind == JsonValueKind.String ? p.GetString() ?? "" : "",
            Error: el.TryGetProperty("error", out var e) && e.ValueKind == JsonValueKind.String ? e.GetString() ?? "" : "");
    }

    public void StartDailyBackup(
        Func<DateTime>? dateProvider = null,
        Action<StoreBackupOutcome?, bool>? onExecuted = null,
        Action<string, Exception?>? onDiagnostic = null)
    {
        if (nativeDataDir == null || IsDisposed) return;
        dailyBackupCoordinator ??= new EditStoreDailyBackupCoordinator(NormalizedDirectory);
        dailyBackupCoordinator.Start(this, dateProvider, onExecuted, onDiagnostic);
    }

    public void WaitForPendingBackup()
    {
        dailyBackupCoordinator?.WaitForPending();
    }

    internal void NotifySuccessfulWriteForDailyBackup()
    {
        dailyBackupCoordinator?.NotifySaveSucceeded(this);
    }

    public StoreRecoveryNotice? TakeRecoveryNotice()
    {
        if (nativeDataDir == null) return null;
        using var lease = AcquireNativeLease();
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_store_take_recovery_notice(lease.Handle.DangerousGetHandle(), ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != Native.StatusOk || string.IsNullOrWhiteSpace(json))
            return null;

        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var recovered = root.TryGetProperty("recovered_from_backup", out var rf) && rf.ValueKind == JsonValueKind.True;
        var backupDate = root.TryGetProperty("backup_date", out var bd) && bd.ValueKind == JsonValueKind.String ? bd.GetString() ?? "" : "";
        var quarantined = root.TryGetProperty("quarantined_file", out var qf) && qf.ValueKind == JsonValueKind.String ? qf.GetString() ?? "" : "";
        return new StoreRecoveryNotice(recovered, backupDate, quarantined);
    }

    public Task<StoreRecoveryNotice?> TakeRecoveryNoticeAsync() =>
        nativeDataDir == null
            ? Task.FromResult<StoreRecoveryNotice?>(null)
            : Task.Run(TakeRecoveryNotice);
}
