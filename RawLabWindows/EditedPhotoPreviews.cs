using System.IO;
using System.Runtime.InteropServices;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed class EditedPhotoPreviews : IAsyncDisposable
{
    internal interface IPreviewRenderSession : IDisposable
    {
        void SetCancellation(CancellationToken token);
        void PrepareAI(string path, Adjustments settings, AIPreparation progress);
        BitmapSource RenderThumbnail(string path, Adjustments settings, string? look, int edge,
            bool interactive, bool statistics, bool clipping, bool viewportPreview);
    }

    private sealed class RenderEnginePreviewSession(int aiBackend, string aiDevice, string? aiModelDirectory, AppPaths appPaths) : IPreviewRenderSession
    {
        private readonly RenderEngine engine = new(gpuMode: 1, aiBackend: aiBackend, aiDeviceID: aiDevice, aiModelDirectory: aiModelDirectory, appPaths: appPaths);
        public void SetCancellation(CancellationToken token) => engine.SetCancellation(token);
        public void PrepareAI(string path, Adjustments settings, AIPreparation progress) => engine.PrepareAI(path, settings, progress);
        public BitmapSource RenderThumbnail(string path, Adjustments settings, string? look, int edge,
            bool interactive, bool statistics, bool clipping, bool viewportPreview)
        {
            var rendered = engine.Render(path, settings, look, edge,
                interactive: interactive, statistics: statistics, clipping: clipping, viewportPreview: viewportPreview)
                ?? throw new InvalidOperationException(Loc.Text("预览未更新"));
            return rendered.Image;
        }
        public void Dispose() => engine.Dispose();
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MemoryStatusEx
    {
        public uint Length;
        public uint MemoryLoad;
        public ulong TotalPhys;
        public ulong AvailPhys;
        public ulong TotalPageFile;
        public ulong AvailPageFile;
        public ulong TotalVirtual;
        public ulong AvailVirtual;
        public ulong AvailExtendedVirtual;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GlobalMemoryStatusEx(ref MemoryStatusEx buffer);

    internal static bool IsSystemMemoryUnderPressure()
    {
        var status = new MemoryStatusEx { Length = (uint)Marshal.SizeOf<MemoryStatusEx>() };
        if (GlobalMemoryStatusEx(ref status))
        {
            var minFreePhys = Math.Min(1024UL * 1024 * 1024, status.TotalPhys / 4);
            return status.MemoryLoad >= 85
                || status.AvailPhys < minFreePhys
                || status.AvailPageFile < 1024UL * 1024 * 1024;
        }
        var gcInfo = GC.GetGCMemoryInfo();
        return gcInfo.HighMemoryLoadThresholdBytes > 0
            && gcInfo.MemoryLoadBytes >= gcInfo.HighMemoryLoadThresholdBytes;
    }

    private readonly AppPaths resolvedPaths;
    internal EditStore Store { get; }
    private readonly EditedPhotoPreviewCache cache;
    private readonly Func<int, string, string?, AppPaths, IPreviewRenderSession> engineFactory;
    private readonly Func<bool> isUnderMemoryPressure;
    private readonly SemaphoreSlim queue = new(1, 1);
    private readonly CancellationTokenSource lifetime = new();
    private readonly object gate = new();
    private readonly HashSet<Task> tasks = [];
    private TaskCompletionSource<bool>? resume;
    private AIDenoiseJob? preparing;
    private bool activeAIWork;
    private PhotoPreviewResourceWatch? resourceWatch;
    private IPreviewRenderSession? cachedEngine;
    private (int aiBackend, string aiDevice, string? aiModelDirectory)? cachedEngineKey;
    private bool engineInUse;
    private bool releaseEngineAfterUse;
    private int pendingRenders;
    private int engineBuildCount;

    internal EditedPhotoPreviews(
        EditStore store,
        string? cacheDirectory = null,
        AppPaths? appPaths = null,
        Func<int, string, string?, AppPaths, IPreviewRenderSession>? engineFactory = null,
        Func<bool>? isUnderMemoryPressure = null)
    {
        Store = store;
        resolvedPaths = appPaths ?? AppPaths.Default;
        cache = new(cacheDirectory ?? resolvedPaths.EditedPhotoPreviewCacheDirectory);
        this.engineFactory = engineFactory ?? CreateDefaultEngine;
        this.isUnderMemoryPressure = isUnderMemoryPressure ?? IsSystemMemoryUnderPressure;
    }

    private static IPreviewRenderSession CreateDefaultEngine(
        int aiBackend, string aiDevice, string? aiModelDirectory, AppPaths paths) =>
        new RenderEnginePreviewSession(aiBackend, aiDevice, aiModelDirectory, paths);

    internal event Action<string>? Ready;
    internal event Action<bool>? AIPreparationChanged;
    internal Action<string,string,X3fMode,AppPaths> ValidateAIInputHook { get; set; } = (path,device,x3fMode,paths) =>
        RenderEngine.ValidateAIInput(path,device,x3fMode,paths);
    internal bool Paused { get { lock(gate)return resume!=null; } }
    internal bool IsPreparingAI { get { lock(gate)return preparing!=null || activeAIWork; } }
    internal int EngineBuildCount { get { lock (gate) return engineBuildCount; } }
    internal bool HasCachedEngine { get { lock (gate) return cachedEngine != null; } }
    internal void RefreshAll()=>Ready?.Invoke("");

    private IPreviewRenderSession? DetachCachedEngineLocked()
    {
        var detached = cachedEngine;
        cachedEngine = null;
        cachedEngineKey = null;
        releaseEngineAfterUse = false;
        return detached;
    }

    internal void ReclaimEngineNow()
    {
        IPreviewRenderSession? toDispose = null;
        lock (gate)
        {
            if (engineInUse)
            {
                releaseEngineAfterUse = true;
            }
            else
            {
                toDispose = DetachCachedEngineLocked();
            }
        }
        toDispose?.Dispose();
    }

    internal void SetPaused(bool paused)
    {
        TaskCompletionSource<bool>? previous = null;
        AIDenoiseJob? cancel = null;
        IPreviewRenderSession? toDispose = null;
        lock (gate)
        {
            if (paused)
            {
                resume ??= new(TaskCreationOptions.RunContinuationsAsynchronously);
                cancel = preparing;
                if (engineInUse)
                {
                    releaseEngineAfterUse = true;
                }
                else
                {
                    toDispose = DetachCachedEngineLocked();
                }
            }
            else
            {
                previous = resume;
                resume = null;
            }
        }
        cancel?.Cancel();
        toDispose?.Dispose();
        if (previous != null)
        {
            previous.TrySetResult(true);
            Ready?.Invoke("");
        }
    }
    private async Task WaitForEditor(CancellationToken cancellation)
    {
        Task? wait;lock(gate)wait=resume?.Task;
        if(wait!=null)await wait.WaitAsync(cancellation).ConfigureAwait(false);
    }

    private IPreviewRenderSession AcquireEngine((int aiBackend, string aiDevice, string? aiModelDirectory) engineKey)
    {
        IPreviewRenderSession? stale = null;
        lock (gate)
        {
            if (cachedEngine != null && cachedEngineKey == engineKey && !releaseEngineAfterUse && resume == null)
            {
                engineInUse = true;
                return cachedEngine;
            }
            stale = DetachCachedEngineLocked();
        }
        stale?.Dispose();
        var created = engineFactory(engineKey.aiBackend, engineKey.aiDevice, engineKey.aiModelDirectory, resolvedPaths);
        lock (gate)
        {
            cachedEngine = created;
            cachedEngineKey = engineKey;
            engineBuildCount++;
            engineInUse = true;
            releaseEngineAfterUse = resume != null || lifetime.IsCancellationRequested;
            return created;
        }
    }

    private void ReleaseEngineAfterUse(bool forceDiscard)
    {
        var pressure = !forceDiscard && isUnderMemoryPressure();
        IPreviewRenderSession? toDispose = null;
        lock (gate)
        {
            engineInUse = false;
            if (forceDiscard || pressure || releaseEngineAfterUse || resume != null || lifetime.IsCancellationRequested || pendingRenders <= 1)
            {
                toDispose = DetachCachedEngineLocked();
            }
        }
        toDispose?.Dispose();
    }

    internal Task<PhotoEditState> ReadStateAsync(string path,CancellationToken cancellation) =>
        Task.Run(()=>EditedPhotoPreviewKey.ReadState(Store,path),cancellation);
    internal PhotoEditState ReadState(OriginalIdentity identity) =>
        EditedPhotoPreviewKey.ReadState(Store,identity);
    internal string? TryCreatePreviewKey(PhotoEditState record,string? look,int aiBackend,string aiDevice)
    {
        record=EditedPhotoPreviewKey.PrepareState(record);
        if(!EditedPhotoPreviewKey.IsEdited(record) || record.Edit==null)return null;
        try {
            return EditedPhotoPreviewKey.Create(record,look,aiBackend:aiBackend,aiDevice:aiDevice,
                hdrLookDirectory:resolvedPaths.HdrLooksDirectory,hdrCameraProfileDirectory:resolvedPaths.HdrCameraProfilesDirectory,
                aiModelDirectory:RenderEngine.ResolveAIModelDirectory(resolvedPaths));
        } catch {return null;}
    }

    internal Task<BitmapSource> ImageAsync(PhotoEditState record,string? look,int aiBackend,string aiDevice,CancellationToken cancellation)
    {
        record=EditedPhotoPreviewKey.PrepareState(record);
        if(record.Edit is {} edit) {
            resourceWatch ??=new PhotoPreviewResourceWatch(()=>Ready?.Invoke(""));
            resourceWatch.Watch(EditedPhotoPreviewKey.ResourcePaths(edit.Settings,look,resolvedPaths.HdrLooksDirectory,resolvedPaths.HdrCameraProfilesDirectory,RenderEngine.ResolveAIModelDirectory(resolvedPaths)));
        }
        lock (gate) pendingRenders++;
        var task=RenderAsync(record,look,aiBackend,aiDevice,cancellation);
        Track(task);return task;
    }
    private async Task<BitmapSource> RenderAsync(PhotoEditState record,string? look,int aiBackend,string aiDevice,CancellationToken cancellation)
    {
        var acquiredQueue = false;
        try {
            using var linked=CancellationTokenSource.CreateLinkedTokenSource(cancellation,lifetime.Token);
            var token=linked.Token;
            await queue.WaitAsync(token).ConfigureAwait(false);
            acquiredQueue = true;
            await WaitForEditor(token).ConfigureAwait(false);
            return await Task.Run(async()=> {
                token.ThrowIfCancellationRequested();
                var aiModelDirectory=RenderEngine.ResolveAIModelDirectory(resolvedPaths);
                var key=EditedPhotoPreviewKey.Create(record,look,aiBackend:aiBackend,aiDevice:aiDevice,
                    hdrLookDirectory:resolvedPaths.HdrLooksDirectory,hdrCameraProfileDirectory:resolvedPaths.HdrCameraProfilesDirectory,aiModelDirectory:aiModelDirectory);
                RequireCurrent(record,look,key,aiBackend,aiDevice);
                BitmapSource? cached=null;
                try {if(cache.Read(key) is {} bytes)cached=Decode(bytes);}
                catch(Exception error) when(error is IOException or NotSupportedException or System.FormatException or ArgumentException) { }
                if(cached!=null) {
                    token.ThrowIfCancellationRequested();
                    RequireCurrent(record,look,key,aiBackend,aiDevice);return cached;
                }
                if(record.Edit is not {} edit)throw new AdjustmentOperationExpiredException();
                if(edit.Look!=null && look==null || edit.Settings.MasterRecipeID!=null && look==null)
                    throw new FileNotFoundException(Loc.Text("外观不可用。"));
                var engineKey=(aiBackend,aiDevice,aiModelDirectory);
                var engine=AcquireEngine(engineKey);
                var settings=edit.Settings.Restore();
                settings.RepairLegacyNormalX3f(record.Identity.Path);
                settings=RenderEngine.PrepareInputSettings(record.Identity.Path,settings);
                var usesAI=settings.ActiveAIDenoise;
                if(usesAI) {
                    lock(gate) activeAIWork=true;
                    AIPreparationChanged?.Invoke(true);
                }
                BitmapSource frame;
                var discardEngine = false;
                try {
                    engine.SetCancellation(token);
                    if(usesAI) {
                        ValidateAIInputHook(record.Identity.Path,aiDevice,settings.X3fMode,resolvedPaths);
                        var identity=AIDenoiseIdentity.Read(record.Identity.Path,settings,aiBackend,aiDevice);
                        var job=new AIDenoiseJob((id,snapshot,progress)=>engine.PrepareAI(id.Source.Path,snapshot,progress));
                        using var cancel=token.Register(job.Cancel);
                        bool ready;
                        try {
                            Task<bool> preparation;
                            lock(gate) {
                                if(resume!=null)throw new OperationCanceledException();
                                preparing=job;
                                preparation=job.StartAsync(identity,settings);
                            }
                            ready=await preparation.ConfigureAwait(false);
                        }
                        finally {
                            lock(gate){if(ReferenceEquals(preparing,job))preparing=null;}
                        }
                        token.ThrowIfCancellationRequested();
                        if(!ready && job.State.Status==AIDenoiseStatus.Cancelled)throw new OperationCanceledException();
                        if(!ready)throw new InvalidOperationException(job.State.Error ?? Loc.Text("预览未更新"));
                    }
                    token.ThrowIfCancellationRequested();
                    var thread=Thread.CurrentThread;var priority=thread.Priority;
                    try {
                        thread.Priority=ThreadPriority.BelowNormal;
                        frame=engine.RenderThumbnail(
                            record.Identity.Path, settings, look, EditedPhotoPreviewKey.Edge,
                            interactive: false, statistics: false, clipping: false, viewportPreview: true);
                    } finally {thread.Priority=priority;}
                } catch(Exception error) when(error is not OperationCanceledException) {
                    discardEngine = true;
                    throw;
                } finally {
                    try { engine.SetCancellation(CancellationToken.None); }
                    catch { discardEngine = true; }
                    ReleaseEngineAfterUse(discardEngine);
                    if(usesAI) {
                        var stillActive=false;
                        lock(gate) { activeAIWork=false; stillActive=preparing!=null; }
                        if(!stillActive) AIPreparationChanged?.Invoke(false);
                    }
                }
                token.ThrowIfCancellationRequested();
                RequireCurrent(record,look,key,aiBackend,aiDevice);
                var encoded=Encode(frame);
                try {cache.Write(key,encoded);}catch(Exception error) when(error is IOException or UnauthorizedAccessException) { }
                var image=Decode(encoded);
                token.ThrowIfCancellationRequested();RequireCurrent(record,look,key,aiBackend,aiDevice);
                return image;
            },token).ConfigureAwait(false);
        } finally {
            IPreviewRenderSession? toDispose = null;
            lock (gate) {
                pendingRenders = Math.Max(0, pendingRenders - 1);
                if (!engineInUse && cachedEngine != null &&
                    (pendingRenders == 0 || releaseEngineAfterUse || resume != null || lifetime.IsCancellationRequested)) {
                    toDispose = DetachCachedEngineLocked();
                }
            }
            toDispose?.Dispose();
            if (acquiredQueue) queue.Release();
        }
    }

    internal Task AcceptAsync(PhotoEditState record,BitmapSource image,string? look,string expectedResources,int aiBackend,string aiDevice)
    {
        var task=Task.Run(()=> {
            lifetime.Token.ThrowIfCancellationRequested();
            var aiModelDirectory=RenderEngine.ResolveAIModelDirectory(resolvedPaths);
            if(!EditedPhotoPreviewKey.IsEdited(record) ||
                EditedPhotoPreviewKey.ResourceFingerprint(record.Edit!.Settings,look,aiBackend,aiDevice,
                    resolvedPaths.HdrLooksDirectory,resolvedPaths.HdrCameraProfilesDirectory,aiModelDirectory)!=expectedResources)return;
            var key=EditedPhotoPreviewKey.Create(record,look,aiBackend:aiBackend,aiDevice:aiDevice,
                hdrLookDirectory:resolvedPaths.HdrLooksDirectory,hdrCameraProfileDirectory:resolvedPaths.HdrCameraProfilesDirectory,aiModelDirectory:aiModelDirectory);
            RequireCurrent(record,look,key,aiBackend,aiDevice);
            var encoded=Encode(image);
            RequireCurrent(record,look,key,aiBackend,aiDevice);
            cache.Write(key,encoded);
            Ready?.Invoke(record.Identity.Path);
        },lifetime.Token);
        Track(task);return task;
    }
    private void RequireCurrent(PhotoEditState record,string? look,string key,int backend,string device)
    {
        if(!record.SameAs(EditedPhotoPreviewKey.ReadState(Store,record.Identity.Path)) ||
            key!=EditedPhotoPreviewKey.Create(record,look,aiBackend:backend,aiDevice:device,
                hdrLookDirectory:resolvedPaths.HdrLooksDirectory,hdrCameraProfileDirectory:resolvedPaths.HdrCameraProfilesDirectory,
                aiModelDirectory:RenderEngine.ResolveAIModelDirectory(resolvedPaths)))throw new AdjustmentOperationExpiredException();
    }
    internal static byte[] Encode(BitmapSource image)
    {
        var scale=Math.Min(1,(double)EditedPhotoPreviewKey.Edge/Math.Max(image.PixelWidth,image.PixelHeight));
        BitmapSource small=image;
        if(scale<1) {small=new TransformedBitmap(image,new ScaleTransform(scale,scale));small.Freeze();}
        var encoder=new PngBitmapEncoder();encoder.Frames.Add(BitmapFrame.Create(small));
        using var stream=new MemoryStream();encoder.Save(stream);return stream.ToArray();
    }
    private static BitmapSource Decode(byte[] data)
    {
        using var stream=new MemoryStream(data,writable:false);
        var image=BitmapFrame.Create(stream,BitmapCreateOptions.PreservePixelFormat,BitmapCacheOption.OnLoad);
        image.Freeze();return image;
    }
    private void Track(Task task)
    {
        lock(gate)tasks.Add(task);
        _=task.ContinueWith(completed=>{lock(gate)tasks.Remove(completed);},CancellationToken.None,
            TaskContinuationOptions.ExecuteSynchronously,TaskScheduler.Default);
    }
    public async ValueTask DisposeAsync()
    {
        resourceWatch?.Dispose();
        lifetime.Cancel();
        TaskCompletionSource<bool>? previous;
        lock (gate) { previous = resume; resume = null; }
        previous?.TrySetResult(true);
        Task[] pending;
        lock (gate) pending = tasks.ToArray();
        try { await Task.WhenAll(pending).ConfigureAwait(false); } catch { }
        IPreviewRenderSession? toDispose;
        lock (gate) toDispose = DetachCachedEngineLocked();
        toDispose?.Dispose();
        queue.Dispose();
        lifetime.Dispose();
    }
}
