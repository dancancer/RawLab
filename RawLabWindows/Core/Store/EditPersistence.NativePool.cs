using System.Collections.Concurrent;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

public sealed partial class EditStore
{
    private static readonly ConcurrentDictionary<string, SharedNativeStore> SharedNativeStores =
        new(StringComparer.OrdinalIgnoreCase);

    private readonly struct NativeHandleLease : IDisposable
    {
        private readonly SharedNativeStore? slot;
        internal SafeStoreHandle Handle { get; }

        internal NativeHandleLease(SharedNativeStore slot, SafeStoreHandle handle)
        {
            this.slot = slot;
            Handle = handle;
        }

        internal NativeHandleLease(SafeStoreHandle transientHandle)
        {
            slot = null;
            Handle = transientHandle;
        }

        public void Dispose()
        {
            if (slot != null) slot.ReleaseLease();
            else Handle.Dispose();
        }
    }

    // 同一编辑库目录在进程内共用一个常驻句柄；租约计数保证不会在后台/并发调用中途关闭句柄。
    private sealed class SharedNativeStore
    {
        private readonly object handleGate = new();
        private readonly ThreadLocal<int> threadLeaseDepth = new();
        private SafeStoreHandle? handle;
        private int activeLeases;
        private int instanceRefs;
        private bool closing;
        private long openCount;
        private bool? sessionContentChangedDecision;

        internal SharedNativeStore(string fullDir, string dataDir)
        {
            FullDir = fullDir;
            DataDir = dataDir;
        }

        internal string FullDir { get; }
        internal string DataDir { get; }
        internal object ProcessGate { get; } = new();
        internal long OpenCount => Interlocked.Read(ref openCount);

        internal bool? SessionContentChangedDecision
        {
            get { lock (handleGate) return sessionContentChangedDecision; }
            set { lock (handleGate) sessionContentChangedDecision = value; }
        }

        internal void AttachInstance(EditStore owner)
        {
            lock (ProcessGate)
            {
                EnsureHandleOpenLocked(owner);
                lock (handleGate) instanceRefs++;
            }
        }

        private NativeHandleLease OpenTransientLease(EditStore owner) =>
            new(owner.OpenNativeStoreWithRecovery(FullDir));

        internal NativeHandleLease AcquireLease(EditStore owner)
        {
            if (owner.IsDisposed)
                return OpenTransientLease(owner);

            var disposedDuringFastCheck = false;
            var isNested = threadLeaseDepth.Value > 0;
            lock (handleGate)
            {
                if (owner.IsDisposed)
                {
                    disposedDuringFastCheck = true;
                }
                // 同线程嵌套拿第二份租约时，即便正在关闭也直接复用现有句柄（关闭方需等计数归零，句柄仍有效），避免互相等死。
                else if ((!closing || isNested) && handle is { IsInvalid: false, IsClosed: false } existing)
                {
                    activeLeases++;
                    threadLeaseDepth.Value = threadLeaseDepth.Value + 1;
                    return new NativeHandleLease(this, existing);
                }
            }
            if (disposedDuringFastCheck)
                return OpenTransientLease(owner);

            lock (ProcessGate)
            {
                if (!owner.IsDisposed && EnsureHandleOpenLocked(owner) != null)
                {
                    lock (handleGate)
                    {
                        while (closing && threadLeaseDepth.Value == 0)
                            Monitor.Wait(handleGate);
                        if (!owner.IsDisposed)
                        {
                            var active = handle is { IsInvalid: false, IsClosed: false }
                                ? handle
                                : EnsureHandleOpenLocked(owner);
                            if (active != null)
                            {
                                activeLeases++;
                                threadLeaseDepth.Value = threadLeaseDepth.Value + 1;
                                return new NativeHandleLease(this, active);
                            }
                        }
                    }
                }
            }

            return OpenTransientLease(owner);
        }

        internal bool TryAcquireExistingLease(out NativeHandleLease lease)
        {
            var isNested = threadLeaseDepth.Value > 0;
            lock (handleGate)
            {
                if ((!closing || isNested) && handle is { IsInvalid: false, IsClosed: false } existing)
                {
                    activeLeases++;
                    threadLeaseDepth.Value = threadLeaseDepth.Value + 1;
                    lease = new NativeHandleLease(this, existing);
                    return true;
                }
            }
            lease = default;
            return false;
        }

        internal void ReleaseLease()
        {
            lock (handleGate)
            {
                if (threadLeaseDepth.Value > 0) threadLeaseDepth.Value = threadLeaseDepth.Value - 1;
                if (activeLeases > 0) activeLeases--;
                if (activeLeases == 0 && closing)
                    Monitor.PulseAll(handleGate);
            }
        }

        internal void DetachInstance(EditStore owner)
        {
            EditStoreBackfillWorker.Shared.StopForStore(owner);
            owner.WaitForPendingBackup();

            var shouldClose = false;
            lock (handleGate)
            {
                if (instanceRefs > 0) instanceRefs--;
                shouldClose = instanceRefs == 0 && handle != null;
            }
            if (shouldClose)
                CloseResidentHandle(onlyIfUnreferenced: true);
        }

        internal void ForceClose()
        {
            EditStoreBackfillWorker.Shared.StopForDirectory(FullDir);
            EditStoreDailyBackupCoordinator.WaitAllForDirectory(FullDir);
            CloseResidentHandle(onlyIfUnreferenced: false);
        }

        private SafeStoreHandle? EnsureHandleOpenLocked(EditStore owner)
        {
            lock (handleGate)
            {
                if (!closing && handle is { IsInvalid: false, IsClosed: false } existing)
                    return existing;
                if (owner.IsDisposed && instanceRefs == 0)
                    return null;
            }

            var opened = owner.OpenNativeStoreWithRecovery(FullDir);
            Interlocked.Increment(ref openCount);
            lock (handleGate)
            {
                while (closing)
                    Monitor.Wait(handleGate);
                if (handle is { IsInvalid: false, IsClosed: false } raceWinner)
                {
                    opened.Dispose();
                    return raceWinner;
                }
                if (owner.IsDisposed && instanceRefs == 0)
                {
                    opened.Dispose();
                    return null;
                }
                handle = opened;
                return opened;
            }
        }

        private void CloseResidentHandle(bool onlyIfUnreferenced)
        {
            SafeStoreHandle? toDispose = null;
            lock (handleGate)
            {
                if (handle == null) return;
                if (onlyIfUnreferenced && instanceRefs > 0) return;
                closing = true;
                try
                {
                    while (activeLeases > 0)
                        Monitor.Wait(handleGate);
                    if (!onlyIfUnreferenced || instanceRefs == 0)
                    {
                        toDispose = handle;
                        handle = null;
                    }
                }
                finally
                {
                    closing = false;
                    Monitor.PulseAll(handleGate);
                }
            }
            toDispose?.Dispose();
        }
    }

    private static string NormalizeDirectoryKey(string directory) =>
        Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);

    private SharedNativeStore GetOrCreateSharedNativeStore(string fullDir, string dataDir) =>
        SharedNativeStores.GetOrAdd(fullDir, key => new SharedNativeStore(key, dataDir));

    private NativeHandleLease AcquireNativeLease() =>
        sharedNativeStore!.AcquireLease(this);

    internal IDisposable AcquireHandleLeaseForTests() =>
        AcquireNativeLease();

    /// <summary>
    /// 显式停掉指定编辑库目录的后台补算与备份，并释放常驻原生句柄（用于应用退出或测试清理临时目录）。
    /// </summary>
    public static void ReleaseNativeStore(string directory)
    {
        if (string.IsNullOrWhiteSpace(directory)) return;
        var key = NormalizeDirectoryKey(directory);
        if (SharedNativeStores.TryGetValue(key, out var slot))
            slot.ForceClose();
    }

    internal static void ReleaseNativeStoresUnder(string rootDirectory)
    {
        if (string.IsNullOrWhiteSpace(rootDirectory)) return;
        var prefix = NormalizeDirectoryKey(rootDirectory);
        var prefixWithSep = prefix + Path.DirectorySeparatorChar;
        foreach (var pair in SharedNativeStores.ToArray())
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(pair.Key, prefix) ||
                pair.Key.StartsWith(prefixWithSep, StringComparison.OrdinalIgnoreCase))
            {
                pair.Value.ForceClose();
            }
        }
    }

    /// <summary>
    /// 显式释放进程内全部编辑库常驻原生句柄（先停所有后台补算与备份并等待其结束）。
    /// </summary>
    public static void ReleaseAllNativeStores()
    {
        EditStoreBackfillWorker.Shared.StopAll();
        foreach (var slot in SharedNativeStores.Values.ToArray())
            slot.ForceClose();
    }

    internal static bool TryReadNotifySequenceForDirectory(string directory, out ulong sequence)
    {
        sequence = 0;
        if (string.IsNullOrWhiteSpace(directory)) return false;
        var key = NormalizeDirectoryKey(directory);
        if (!SharedNativeStores.TryGetValue(key, out var slot)) return false;
        if (!slot.TryAcquireExistingLease(out var lease)) return false;
        using (lease)
        {
            if (Native.sony2fuji_store_notify_sequence(lease.Handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seq) == Native.StatusOk)
            {
                sequence = seq;
                return true;
            }
        }
        return false;
    }

    private static bool HasAnyEditsBackupFile(string fullDir)
    {
        var backupDir = Path.Combine(fullDir, "Backups");
        if (!Directory.Exists(backupDir)) return false;
        try
        {
            return Directory.EnumerateFiles(backupDir, "edits-*.db").Any();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    private static HashSet<string> SnapshotCorruptDbNames(string fullDir)
    {
        var result = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        if (!Directory.Exists(fullDir)) return result;
        try
        {
            foreach (var candidate in Directory.EnumerateFiles(fullDir, "edits.db.corrupt-*"))
                result.Add(Path.GetFileName(candidate));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
        }
        return result;
    }

    private static bool HasNewCorruptDb(string fullDir, HashSet<string> before)
    {
        if (!Directory.Exists(fullDir)) return false;
        try
        {
            foreach (var candidate in Directory.EnumerateFiles(fullDir, "edits.db.corrupt-*"))
            {
                if (!before.Contains(Path.GetFileName(candidate)))
                    return true;
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
        }
        return false;
    }
}
