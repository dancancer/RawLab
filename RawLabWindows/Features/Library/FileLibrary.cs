using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;
public sealed class LibraryEntry : INotifyPropertyChanged, IThumbnailCacheOwner
{
    internal static readonly PhotoThumbnailCache<BitmapSource> SharedThumbnailCache = new(
        measureBytes: MeasureBitmapBytes,
        isUnderMemoryPressure: EditedPhotoPreviews.IsSystemMemoryUnderPressure);
    private static readonly ThumbnailWorkQueue WorkQueue = new(Math.Clamp(Environment.ProcessorCount / 2, 2, 4));
    internal static ThumbnailWorkQueue ThumbnailQueueForTests => WorkQueue;
    private static long MeasureBitmapBytes(BitmapSource image) =>
        Math.Max(1L, (long)image.PixelWidth * image.PixelHeight * Math.Max(4, (image.Format.BitsPerPixel + 7) / 8));

    public static readonly HashSet<string> RawExtensions = PhotoInput.RawExtensions;
    public static bool IsRaw(string path) => PhotoInput.IsRaw(path);
    public static readonly HashSet<string> RasterExtensions = PhotoInput.RasterExtensions;
    public static bool IsRaster(string path) => PhotoInput.IsRaster(path);
    public static bool IsImage(string path) => PhotoInput.IsSupportedImage(path);
    internal static bool IsDirectoryImageCandidate(string path) => PhotoInput.IsDirectoryImageCandidate(path);
    internal static string ImageFilter => string.Join(';',RawExtensions.Concat(RasterExtensions).Select(x=>"*."+x));
    public string Path { get; }
    public string Name => System.IO.Path.GetFileName(IsFolder ? System.IO.Path.TrimEndingDirectorySeparator(Path) : Path) is { Length: > 0 } name ? name : Path;
    public bool IsFolder { get; }
    private Task? directoryLoad;
    private bool directoryLoaded;
    private BitmapSource? thumbnail;
    private OriginalIdentity? thumbnailIdentity;
    private SynchronizationContext? uiContext;
    private bool thumbnailVisible;
    private bool thumbnailLoading;
    private bool upgradeToVisible;
    private long editStateEpoch = 1;
    private long syncedEditStateEpoch;
    private bool adjustedUpgradePending;
    private ThumbnailWorkHandle? thumbnailWorkHandle;
    private int thumbnailRequest;
    private CancellationTokenSource? thumbnailCancellation;
    private bool isEdited;
    private bool adjustedThumbnail;
    private string? adjustedRevisionKey;
    private string? previewNotice;
    private bool IsEditStateDirty => Volatile.Read(ref editStateEpoch) != syncedEditStateEpoch;
    private bool NeedsVisibleUpgrade(ThumbnailPriority priority, EditedPhotoPreviews? previews) =>
        priority == ThumbnailPriority.Visible && previews != null && IsEdited && (!adjustedThumbnail || adjustedUpgradePending);
    public bool IsEdited { get=>isEdited; private set {if(isEdited==value)return;isEdited=value;OnPropertyChanged();OnPropertyChanged(nameof(PhotoStatus));} }
    public string? PreviewNotice { get=>previewNotice is {} key ? Loc.Text(key) : null; private set {previewNotice=value;OnPropertyChanged();OnPropertyChanged(nameof(PhotoStatus));} }
    internal void RefreshPhotoStatus() {OnPropertyChanged(nameof(PreviewNotice));OnPropertyChanged(nameof(PhotoStatus));}
    public string PhotoStatus => string.Join(" · ",new[]{IsSelected ? Loc.Text("当前照片") : null,
        IsMarked ? Loc.Text("已选") : null,IsEdited ? Loc.Text("已编辑") : null,PreviewNotice}.Where(value=>value!=null));
    public BitmapSource? Thumbnail { get=>thumbnail; private set { thumbnail=value; OnPropertyChanged(); } }
    public LibraryEntry? Parent { get; internal set; }
    public ObservableCollection<LibraryEntry> Children { get; } = [];
    public ObservableCollection<LibraryEntry> Folders { get; } = [];
    public IReadOnlyList<LibraryEntry> Photos { get; private set; } = [];
    private bool isSelected;
    private bool isMarked;
    private bool isExpanded;
    public bool IsSelected { get=>isSelected; set { if(isSelected==value)return;isSelected=value;OnPropertyChanged();OnPropertyChanged(nameof(PhotoStatus)); } }
    public bool IsMarked { get=>isMarked; set { if(isMarked==value)return;isMarked=value;OnPropertyChanged();OnPropertyChanged(nameof(PhotoStatus)); } }
    public bool IsExpanded { get=>isExpanded; set { if(isExpanded==value)return;isExpanded=value;OnPropertyChanged(); } }
    public LibraryEntry(string path, bool folder)
    {
        Path = path;
        IsFolder = folder;
        if (folder)
        {
            var placeholder = new LibraryEntry("", false);
            Children.Add(placeholder);
            Folders.Add(placeholder);
        }
    }
    public async Task Load()
    {
        if (!IsFolder || directoryLoaded) return;
        var load = directoryLoad ??= ReadDirectory();
        try { await load; }
        finally { if (ReferenceEquals(load, directoryLoad)) directoryLoad = null; }
    }
    internal async Task Reload()
    {
        if (directoryLoad != null)
        {
            try { await Load(); }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        }
        directoryLoaded = false;
        await Load();
    }
    private async Task ReadDirectory()
    {
        var existing = Children.ToDictionary(entry => entry.Path, StringComparer.Ordinal);
        var retainedPhotos = existing.Values.Where(entry => entry.thumbnailVisible || entry.thumbnail != null)
            .Select(entry => entry.Path).ToHashSet(StringComparer.Ordinal);
        var paths = await Task.Run(() => new DirectoryInfo(Path).EnumerateFileSystemInfos()
            .Where(entry => (entry.Attributes & (FileAttributes.Hidden | FileAttributes.ReparsePoint)) == 0)
            .Where(entry => entry is DirectoryInfo || IsDirectoryImageCandidate(entry.FullName))
            .OrderBy(entry => entry is DirectoryInfo ? 0 : 1).ThenBy(entry => entry.Name, StringComparer.CurrentCultureIgnoreCase)
            .Select(entry => (entry.FullName, Folder: entry is DirectoryInfo,
                Identity: retainedPhotos.Contains(entry.FullName) ? ReadThumbnailIdentity(entry.FullName) : null)).ToArray());
        var entries = paths.Select(path =>
        {
            if (existing.TryGetValue(path.FullName, out var entry) && entry.IsFolder == path.Folder)
            {
                if ((!entry.thumbnailVisible && entry.thumbnail == null) ||
                    (path.Identity is { } current && entry.thumbnailIdentity?.SameFile(current) == true))
                    return entry;
                // Replacing the entry also lets the visible gallery request a new thumbnail.
                SharedThumbnailCache.InvalidateFile(entry.Path);
                entry.ReleaseThumbnail();
            }
            return new LibraryEntry(path.FullName, path.Folder) { Parent = this };
        }).ToArray();
        foreach (var removedPhoto in existing.Values.Except(entries).Where(entry => !entry.IsFolder))
        {
            SharedThumbnailCache.InvalidateFile(removedPhoto.Path);
            removedPhoto.ReleaseThumbnail();
        }
        Photos = entries.Where(entry => !entry.IsFolder).ToArray();
        // Keep existing folder instances and expansion state while refreshing children.
        foreach (var removed in Folders.Except(entries).ToArray()) Folders.Remove(removed);
        var index = 0;
        foreach (var child in entries.Where(entry => entry.IsFolder))
        {
            var position = Folders.IndexOf(child);
            if (position < 0) Folders.Insert(index, child);
            else if (position != index) Folders.Move(position, index);
            index++;
        }
        Children.Clear();
        foreach (var entry in entries) Children.Add(entry);
        directoryLoaded = true;
    }
    private static OriginalIdentity? ReadThumbnailIdentity(string path)
    {
        try { return OriginalIdentity.Read(path); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or Win32Exception) { return null; }
    }

    public Task LoadThumbnail() => LoadThumbnail(null, null, 2, "");

    internal async Task LoadThumbnail(
        EditedPhotoPreviews? previews,
        Func<SavedEdit, string?>? resolveLook,
        int aiBackend,
        string aiDevice,
        bool refresh = false,
        ThumbnailPriority priority = ThumbnailPriority.Visible,
        long generation = 0,
        int orderInBatch = 0)
    {
        if (IsFolder || string.IsNullOrEmpty(Path)) return;
        if (SynchronizationContext.Current is { } currentCtx) uiContext = currentCtx;

        var wasVisible = thumbnailVisible;
        thumbnailVisible = true;
        SharedThumbnailCache.SetOwnerActive(Path, this, active: true);

        if (wasVisible && !refresh)
        {
            if (thumbnailLoading)
            {
                thumbnailWorkHandle?.Promote(priority, generation, orderInBatch);
                if (priority == ThumbnailPriority.Visible) upgradeToVisible = true;
                return;
            }
            if (Thumbnail != null && !IsEditStateDirty && !NeedsVisibleUpgrade(priority, previews))
                return;
        }

        if (!refresh && Thumbnail != null && thumbnailIdentity != null && !IsEditStateDirty && !NeedsVisibleUpgrade(priority, previews))
            return;

        thumbnailCancellation?.Cancel();
        thumbnailCancellation?.Dispose();
        thumbnailCancellation = new();
        var cancellation = thumbnailCancellation.Token;
        var request = ++thumbnailRequest;
        thumbnailLoading = true;
        upgradeToVisible = priority == ThumbnailPriority.Visible;

        var snapshotThumb = Thumbnail;
        var snapshotIdentity = thumbnailIdentity;
        var snapshotAdjusted = adjustedThumbnail;
        var knownIdentity = !refresh && snapshotThumb != null ? snapshotIdentity : null;

        try
        {
            var workerResult = await EnqueueThumbnailLoadAsync(
                knownIdentity, snapshotThumb, snapshotIdentity, snapshotAdjusted,
                previews, priority, generation, orderInBatch, cancellation);
            if (request != thumbnailRequest) return;

            ApplyBaseThumbnailWorkerResult(workerResult);
            if (workerResult.StateError != null)
            {
                PreviewNotice = "预览未更新";
                return;
            }

            if (Volatile.Read(ref editStateEpoch) == workerResult.SampledEditEpoch)
                syncedEditStateEpoch = workerResult.SampledEditEpoch;

            if (previews != null && workerResult.State is { } record)
            {
                await ApplyEditedPreviewStateAsync(
                    previews, record, workerResult.Edited, resolveLook, aiBackend, aiDevice, request, cancellation);
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception)
        {
            if (request == thumbnailRequest) PreviewNotice = "预览未更新";
        }
        finally
        {
            if (request == thumbnailRequest)
            {
                thumbnailLoading = false;
                thumbnailWorkHandle = null;
            }
            if (!thumbnailVisible && !SharedThumbnailCache.SetOwnerActive(Path, this, active: false))
                ClearCachedThumbnailState();
        }
    }

    private sealed record ThumbnailWorkerResult(
        OriginalIdentity? Identity,
        PhotoEditState? State,
        Exception? StateError,
        bool Edited,
        bool MustLoadUnedited,
        BitmapSource? BaseImage,
        long SampledEditEpoch);

    private Task<ThumbnailWorkerResult> EnqueueThumbnailLoadAsync(
        OriginalIdentity? knownIdentity,
        BitmapSource? snapshotThumb,
        OriginalIdentity? snapshotIdentity,
        bool snapshotAdjusted,
        EditedPhotoPreviews? previews,
        ThumbnailPriority priority,
        long generation,
        int orderInBatch,
        CancellationToken cancellation)
    {
        var workTask = WorkQueue.EnqueueAsync(
            token =>
            {
                token.ThrowIfCancellationRequested();
                var sampledEditEpoch = Volatile.Read(ref editStateEpoch);
                var identity = knownIdentity ?? ReadThumbnailIdentity(Path);
                PhotoEditState? state = null;
                Exception? stateError = null;
                if (previews != null)
                {
                    try
                    {
                        state = identity != null
                            ? previews.ReadState(identity)
                            : EditedPhotoPreviewKey.ReadState(previews.Store, Path);
                    }
                    catch (Exception ex)
                    {
                        stateError = ex;
                    }
                }

                var edited = state != null && EditedPhotoPreviewKey.IsEdited(state);
                var identityMatches = identity != null && snapshotIdentity?.SameFile(identity) == true;
                var mustLoadUnedited = snapshotThumb == null || !identityMatches || (!edited && snapshotAdjusted);
                BitmapSource? baseImage = null;

                if (mustLoadUnedited)
                {
                    if (identity != null &&
                        SharedThumbnailCache.TryGetUnedited(Path, identity, out var cachedUnedited, this, active: !token.IsCancellationRequested))
                    {
                        baseImage = cachedUnedited;
                    }
                    else
                    {
                        token.ThrowIfCancellationRequested();
                        baseImage = RenderEngine.Thumbnail(Path);
                        if (identity != null && baseImage != null)
                            SharedThumbnailCache.StoreUnedited(Path, identity, baseImage, this, active: !token.IsCancellationRequested);
                    }
                }

                return new ThumbnailWorkerResult(identity, state, stateError, edited, mustLoadUnedited, baseImage, sampledEditEpoch);
            },
            priority,
            generation,
            orderInBatch,
            cancellation,
            out var handle);
        thumbnailWorkHandle = handle;
        return workTask;
    }

    private void ApplyBaseThumbnailWorkerResult(ThumbnailWorkerResult workerResult)
    {
        var identity = workerResult.Identity;
        if (identity != null && thumbnailIdentity != null && !thumbnailIdentity.SameFile(identity))
        {
            Thumbnail = null;
            adjustedThumbnail = false;
            adjustedRevisionKey = null;
            adjustedUpgradePending = false;
        }

        if (workerResult.MustLoadUnedited)
        {
            thumbnailIdentity = identity;
            Thumbnail = workerResult.BaseImage;
            adjustedThumbnail = false;
            adjustedRevisionKey = null;
            adjustedUpgradePending = false;
        }

        if (identity != null && Thumbnail != null)
            SharedThumbnailCache.SetOwnerActive(Path, this, active: thumbnailVisible);
    }

    private async Task ApplyEditedPreviewStateAsync(
        EditedPhotoPreviews previews,
        PhotoEditState record,
        bool edited,
        Func<SavedEdit, string?>? resolveLook,
        int aiBackend,
        string aiDevice,
        int request,
        CancellationToken cancellation)
    {
        IsEdited = edited;
        if (!IsEdited)
        {
            adjustedUpgradePending = false;
            PreviewNotice = null;
            return;
        }

        var look = record.Edit is { } edit ? resolveLook?.Invoke(edit) : null;
        var previewKey = previews.TryCreatePreviewKey(record, look, aiBackend, aiDevice);
        if (adjustedThumbnail && previewKey != null && string.Equals(adjustedRevisionKey, previewKey, StringComparison.Ordinal))
        {
            adjustedUpgradePending = false;
            PreviewNotice = null;
            return;
        }

        if (previewKey != null &&
            SharedThumbnailCache.TryGetAdjusted(Path, record.Identity, previewKey, out var cachedAdjusted, this, active: thumbnailVisible) &&
            cachedAdjusted != null)
        {
            thumbnailIdentity = record.Identity;
            Thumbnail = cachedAdjusted;
            adjustedThumbnail = true;
            adjustedRevisionKey = previewKey;
            adjustedUpgradePending = false;
            PreviewNotice = null;
            return;
        }

        adjustedUpgradePending = true;
        PreviewNotice = adjustedThumbnail ? "预览待更新" : "原始预览";
        if (!upgradeToVisible)
            return;

        var image = await previews.ImageAsync(record, look, aiBackend, aiDevice, cancellation);
        if (request != thumbnailRequest) return;
        thumbnailIdentity = record.Identity;
        Thumbnail = image;
        adjustedThumbnail = true;
        adjustedRevisionKey = previewKey;
        adjustedUpgradePending = false;
        PreviewNotice = null;
        if (previewKey != null)
            SharedThumbnailCache.StoreAdjusted(Path, record.Identity, previewKey, image, this, active: thumbnailVisible);
    }

    internal void MarkEditStateDirty() => Interlocked.Increment(ref editStateEpoch);

    private void ClearCachedThumbnailState()
    {
        thumbnailIdentity = null;
        adjustedThumbnail = false;
        adjustedRevisionKey = null;
        adjustedUpgradePending = false;
        Interlocked.Increment(ref editStateEpoch);
        Thumbnail = null;
    }

    internal void DeactivateThumbnail()
    {
        if (!thumbnailVisible) return;
        thumbnailVisible = false;
        thumbnailLoading = false;
        upgradeToVisible = false;
        thumbnailWorkHandle = null;
        ++thumbnailRequest;
        thumbnailCancellation?.Cancel();
        thumbnailCancellation?.Dispose();
        thumbnailCancellation = null;
        if (!SharedThumbnailCache.SetOwnerActive(Path, this, active: false))
            ClearCachedThumbnailState();
    }

    void IThumbnailCacheOwner.EvictCachedThumbnail()
    {
        void ClearIfInactive()
        {
            if (thumbnailVisible || SharedThumbnailCache.IsOwnerRetained(Path, this)) return;
            ClearCachedThumbnailState();
        }
        if (uiContext is { } ctx && SynchronizationContext.Current != ctx)
            ctx.Post(_ => ClearIfInactive(), null);
        else
            ClearIfInactive();
    }

    public void ReleaseThumbnail()
    {
        thumbnailVisible = false;
        thumbnailLoading = false;
        upgradeToVisible = false;
        thumbnailWorkHandle = null;
        ++thumbnailRequest;
        thumbnailCancellation?.Cancel();
        thumbnailCancellation?.Dispose();
        thumbnailCancellation = null;
        SharedThumbnailCache.DetachOwner(Path, this);
        ClearCachedThumbnailState();
    }
    public event PropertyChangedEventHandler? PropertyChanged;
    private void OnPropertyChanged([CallerMemberName]string? name=null)=>PropertyChanged?.Invoke(this,new(name));
    // 文件树的读屏名称取自 ToString：读目录或文件名，不读类型名
    public override string ToString()=>Name;
}
internal sealed class Library
{
    private string settingsPath;
    private readonly Action<string, string>? moveFile;
    private readonly Action<TimeSpan>? sleep;
    private readonly Func<TimeSpan>? elapsed;
    internal string SettingsPath { get => settingsPath; set => settingsPath = value; }
    public ObservableCollection<LibraryEntry> Roots { get; }=[];
    public Library() : this(null) { }
    internal Library(string? settingsPath, Action<string, string>? moveFile = null, Action<TimeSpan>? sleep = null, Func<TimeSpan>? elapsed = null)
    {
        this.settingsPath = settingsPath ?? AppPaths.Default.FoldersPath;
        this.moveFile = moveFile; this.sleep = sleep; this.elapsed = elapsed;
        try { foreach(var path in JsonSerializer.Deserialize<string[]>(File.ReadAllText(this.settingsPath)) ?? [])Roots.Add(new(path,true)); }
        catch(Exception ex) when(ex is IOException or UnauthorizedAccessException or JsonException) { }
    }
    public void Add(string path) { path=System.IO.Path.TrimEndingDirectorySeparator(System.IO.Path.GetFullPath(path)); if(!Roots.Any(r=>System.IO.Path.TrimEndingDirectorySeparator(r.Path).Equals(path,StringComparison.OrdinalIgnoreCase)))Roots.Add(new(path,true)); Save(); }
    public void Remove(LibraryEntry entry)
    {
        if (Roots.Remove(entry))
        {
            LibraryEntry.SharedThumbnailCache.InvalidateDirectory(entry.Path);
            Save();
        }
    }
    private void Save() => AtomicFileWrite.WriteText(settingsPath,JsonSerializer.Serialize(Roots.Select(r=>r.Path)),moveFile,sleep,elapsed);
}
