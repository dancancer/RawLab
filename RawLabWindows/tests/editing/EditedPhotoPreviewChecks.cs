using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;

internal static class EditedPhotoPreviewChecks
{
    private sealed record RenderInvocation(string Path, int Edge, bool Interactive, bool Statistics, bool Clipping, bool ViewportPreview);

    private sealed class RenderGate
    {
        private readonly object gate = new();
        private string? pauseFile;
        private ManualResetEventSlim entered = new(false);
        private ManualResetEventSlim release = new(false);

        internal void Arm(string fileName)
        {
            lock (gate)
            {
                pauseFile = fileName;
                entered = new(false);
                release = new(false);
            }
        }

        internal void WaitEntered(TimeSpan timeout)
        {
            ManualResetEventSlim signal;
            lock (gate) signal = entered;
            if (!signal.Wait(timeout))
                throw new TimeoutException("Timed out waiting for thumbnail worker to enter RenderThumbnail");
        }

        internal void Release()
        {
            ManualResetEventSlim signal;
            lock (gate)
            {
                pauseFile = null;
                signal = release;
            }
            signal.Set();
        }

        internal void OnRender(string path)
        {
            ManualResetEventSlim? enteredSignal = null;
            ManualResetEventSlim? releaseSignal = null;
            lock (gate)
            {
                if (pauseFile != null && string.Equals(Path.GetFileName(path), pauseFile, StringComparison.OrdinalIgnoreCase))
                {
                    enteredSignal = entered;
                    releaseSignal = release;
                }
            }
            if (enteredSignal != null && releaseSignal != null)
            {
                enteredSignal.Set();
                if (!releaseSignal.Wait(TimeSpan.FromSeconds(15)))
                    throw new TimeoutException("Timed out waiting for RenderGate release");
            }
        }
    }

    private sealed class TrackingPreviewSessionFactory(RenderGate gate)
    {
        private readonly object statsGate = new();
        private readonly List<RenderInvocation> calls = [];
        private int createdCount;
        private int disposedCount;
        private bool disposedWhileInUse;
        private bool doubleDisposed;

        internal int CreatedCount { get { lock (statsGate) return createdCount; } }
        internal int DisposedCount { get { lock (statsGate) return disposedCount; } }
        internal int LiveCount { get { lock (statsGate) return createdCount - disposedCount; } }
        internal bool DisposedWhileInUse { get { lock (statsGate) return disposedWhileInUse; } }
        internal bool DoubleDisposed { get { lock (statsGate) return doubleDisposed; } }
        internal RenderInvocation[] Calls { get { lock (statsGate) return calls.ToArray(); } }

        internal EditedPhotoPreviews.IPreviewRenderSession Create(int aiBackend, string aiDevice, string? aiModelDirectory, AppPaths appPaths)
        {
            lock (statsGate) createdCount++;
            return new TrackingSession(this, gate);
        }

        private sealed class TrackingSession(TrackingPreviewSessionFactory owner, RenderGate gate) : EditedPhotoPreviews.IPreviewRenderSession
        {
            private readonly object sessionGate = new();
            private bool inFlight;
            private bool disposed;

            public void SetCancellation(CancellationToken token) { }
            public void PrepareAI(string path, Adjustments settings, AIPreparation progress) { }

            public BitmapSource RenderThumbnail(string path, Adjustments settings, string? look, int edge,
                bool interactive, bool statistics, bool clipping, bool viewportPreview)
            {
                lock (sessionGate)
                {
                    if (disposed) throw new ObjectDisposedException(nameof(TrackingSession));
                    inFlight = true;
                }
                try
                {
                    lock (owner.statsGate)
                        owner.calls.Add(new(path, edge, interactive, statistics, clipping, viewportPreview));
                    gate.OnRender(path);
                    var pixels = new byte[4 * 4 * 4];
                    for (var i = 0; i < pixels.Length; i += 4) { pixels[i] = 40; pixels[i + 1] = 120; pixels[i + 2] = 200; pixels[i + 3] = 255; }
                    var bmp = BitmapSource.Create(4, 4, 96, 96, PixelFormats.Bgra32, null, pixels, 16);
                    bmp.Freeze();
                    return bmp;
                }
                finally
                {
                    lock (sessionGate) inFlight = false;
                }
            }

            public void Dispose()
            {
                var wasInFlight = false;
                var wasDisposed = false;
                lock (sessionGate)
                {
                    wasInFlight = inFlight;
                    wasDisposed = disposed;
                    disposed = true;
                }
                lock (owner.statsGate)
                {
                    if (wasInFlight) owner.disposedWhileInUse = true;
                    if (wasDisposed) owner.doubleDisposed = true;
                    else owner.disposedCount++;
                }
            }
        }
    }

    internal static async Task RunWorkerLifecycleAsync()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-edited-previews-worker-" + Guid.NewGuid());
        Directory.CreateDirectory(root);
        try
        {
            var paths = AppPaths.CreateIsolated(root);
            Directory.CreateDirectory(paths.Root);
            var store = new EditStore(paths.EditsDirectory);
            var gate = new RenderGate();
            var factory = new TrackingPreviewSessionFactory(gate);
            var underMemoryPressure = false;

            await using var previews = new EditedPhotoPreviews(
                store,
                paths.EditedPhotoPreviewCacheDirectory,
                paths,
                engineFactory: factory.Create,
                isUnderMemoryPressure: () => Volatile.Read(ref underMemoryPressure));

            PhotoEditState MakePhoto(string name)
            {
                var path = Path.Combine(root, name);
                File.WriteAllBytes(path, System.Text.Encoding.UTF8.GetBytes("photo-" + name));
                var state = store.ReadState(path);
                var settings = PhotoInput.PrepareInputSettings(path, new Adjustments());
                settings.Set(Parameter.Exposure, 0.8);
                return store.SaveState(state.Identity, new(state.Identity, settings.Capture(), null));
            }

            // 1. Batch reuse across consecutive concurrent thumbnails + queue-drain idle release + direct non-statistics call.
            var r1 = MakePhoto("batch-1.jpg");
            var r2 = MakePhoto("batch-2.jpg");
            gate.Arm("batch-1.jpg");
            var t1 = previews.ImageAsync(r1, null, 2, "", CancellationToken.None);
            gate.WaitEntered(TimeSpan.FromSeconds(10));
            var t2 = previews.ImageAsync(r2, null, 2, "", CancellationToken.None);
            gate.Release();
            await Task.WhenAll(t1, t2).ConfigureAwait(false);
            Check(previews.EngineBuildCount == 1 && factory.CreatedCount == 1,
                "EditedPhotoPreviews reuses a single render session across an active batch");
            Check(!previews.HasCachedEngine && factory.LiveCount == 0 && factory.DisposedCount == 1,
                "EditedPhotoPreviews releases and disposes its cached engine automatically when the queue drains");
            Check(factory.Calls.Length == 2 &&
                  factory.Calls.All(c => c.Edge == EditedPhotoPreviewKey.Edge && !c.Interactive && !c.Statistics && !c.Clipping && c.ViewportPreview),
                "EditedPhotoPreviews invokes direct non-statistics, non-clipping viewportPreview render without RenderPreview/previewCache");

            // Wave 2 after queue drained must build a fresh engine and release it on drain.
            var r3 = MakePhoto("wave2-1.jpg");
            _ = await previews.ImageAsync(r3, null, 2, "", CancellationToken.None).ConfigureAwait(false);
            Check(previews.EngineBuildCount == 2 && factory.CreatedCount == 2 && factory.DisposedCount == 2 && !previews.HasCachedEngine,
                "Wave 2 after queue-drain release builds a fresh render session and disposes it when idle");

            // 2. SetPaused(true) mid-render never disposes in-flight, disposes immediately after active render completes, and forces rebuild on resume.
            var r4 = MakePhoto("pause-1.jpg");
            var r5 = MakePhoto("pause-2.jpg");
            var buildsBeforePause = previews.EngineBuildCount;
            gate.Arm("pause-1.jpg");
            var t4 = previews.ImageAsync(r4, null, 2, "", CancellationToken.None);
            gate.WaitEntered(TimeSpan.FromSeconds(10));
            var t5 = previews.ImageAsync(r5, null, 2, "", CancellationToken.None);
            previews.SetPaused(true);
            Check(factory.LiveCount == 1 && !factory.DisposedWhileInUse,
                "SetPaused(true) does not dispose an in-flight render session mid-call");
            gate.Release();
            _ = await t4.ConfigureAwait(false);
            Check(!previews.HasCachedEngine && factory.LiveCount == 0 && !t5.IsCompleted,
                "SetPaused(true) disposes the cached engine immediately when the active render finishes while keeping queued work paused");
            previews.SetPaused(false);
            _ = await t5.ConfigureAwait(false);
            Check(previews.EngineBuildCount == buildsBeforePause + 2 && !previews.HasCachedEngine && factory.LiveCount == 0,
                "Resuming after SetPaused builds a fresh render session for queued thumbnails and disposes on drain");

            // Calling SetPaused(true) while already idle is a safe no-op.
            previews.SetPaused(true);
            previews.SetPaused(false);
            Check(!factory.DoubleDisposed && factory.LiveCount == 0,
                "SetPaused(true) while idle does not double-dispose");

            // 3. Memory pressure reclamation mid-batch disposes engine between consecutive items.
            var r6 = MakePhoto("pressure-1.jpg");
            var r7 = MakePhoto("pressure-2.jpg");
            var buildsBeforePressure = previews.EngineBuildCount;
            gate.Arm("pressure-1.jpg");
            var t6 = previews.ImageAsync(r6, null, 2, "", CancellationToken.None);
            gate.WaitEntered(TimeSpan.FromSeconds(10));
            var t7 = previews.ImageAsync(r7, null, 2, "", CancellationToken.None);
            Volatile.Write(ref underMemoryPressure, true);
            gate.Release();
            await Task.WhenAll(t6, t7).ConfigureAwait(false);
            Volatile.Write(ref underMemoryPressure, false);
            Check(previews.EngineBuildCount == buildsBeforePressure + 2 && !previews.HasCachedEngine && factory.LiveCount == 0,
                "Memory pressure forces disposal of cached render session between consecutive batch thumbnails");

            // 4. ReclaimEngineNow() mid-render defers disposal until active render finishes, then forces rebuild.
            var r8 = MakePhoto("reclaim-1.jpg");
            var r9 = MakePhoto("reclaim-2.jpg");
            var buildsBeforeReclaim = previews.EngineBuildCount;
            gate.Arm("reclaim-1.jpg");
            var t8 = previews.ImageAsync(r8, null, 2, "", CancellationToken.None);
            gate.WaitEntered(TimeSpan.FromSeconds(10));
            var t9 = previews.ImageAsync(r9, null, 2, "", CancellationToken.None);
            previews.ReclaimEngineNow();
            Check(factory.LiveCount == 1 && !factory.DisposedWhileInUse,
                "ReclaimEngineNow() defers disposal until the in-flight render exits");
            gate.Release();
            await Task.WhenAll(t8, t9).ConfigureAwait(false);
            Check(previews.EngineBuildCount == buildsBeforeReclaim + 2 && !previews.HasCachedEngine && factory.LiveCount == 0,
                "ReclaimEngineNow() disposes cached engine right after the active render so the next item rebuilds");

            Check(!factory.DisposedWhileInUse && !factory.DoubleDisposed && factory.CreatedCount == factory.DisposedCount,
                "Every created preview render session was disposed exactly once and never while in use");
            Console.WriteLine("PASS: Windows EditedPhotoPreviews batch reuse, queue-drain/pause/memory-pressure reclamation, and direct non-statistics render");
        }
        finally
        {
            if (Directory.Exists(root)) try { Directory.Delete(root, true); } catch { }
        }
    }

    internal static void Run()
    {
        var root=Path.Combine(Path.GetTempPath(),"rawlab-edited-previews-"+Guid.NewGuid());
        Directory.CreateDirectory(root);
        try {
            var path=Path.Combine(root,"photo.jpg");File.WriteAllBytes(path,[1,2,3]);
            var store=new EditStore(Path.Combine(root,"edits"));var record=store.ReadState(path);
            Check(!EditedPhotoPreviewKey.IsEdited(record),"No record is unedited");
            var settings=PhotoInput.PrepareInputSettings(path,new Adjustments());
            var defaults=new SavedEdit(record.Identity,settings.Capture(),null);
            record=store.SaveState(record.Identity,defaults);
            Check(!EditedPhotoPreviewKey.IsEdited(record),"Saved defaults are unedited");
            var dormantHdr=new HDRSettings {Mode=HDRMode.Sdr,Exposure=1.25,Contrast=20};
            var dormantDefault=new SavedEdit(record.Identity,defaults.Settings with {HDR=dormantHdr},null);
            Check(!EditedPhotoPreviewKey.IsEdited(store.SaveState(record.Identity,dormantDefault)),
                "Dormant HDR snapshot does not mark ordinary library record as edited");
            var dormantEditedState=dormantDefault.Settings.Restore();dormantEditedState.Set(Parameter.Exposure,.5);
            var dormantEdited=new SavedEdit(record.Identity,dormantEditedState.Capture(),null);
            Check(EditedPhotoPreviewKey.IsEdited(store.SaveState(record.Identity,dormantEdited)),
                "Active SDR edit with dormant HDR marks library record as edited");
            var dormantReset=EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All),dormantEdited);
            Check(dormantReset.Status==EditorResetStatus.Ready && dormantReset.Candidate!.Settings.HDR==dormantHdr &&
                !EditedPhotoPreviewKey.IsEdited(store.SaveState(record.Identity,dormantReset.Candidate)),
                "SDR all-reset clears library edited marker while keeping dormant HDR");
            store.SaveState(record.Identity,defaults);
            settings.Set(Parameter.Exposure,1);
            record=store.SaveState(record.Identity,new(record.Identity,settings.Capture(),null));
            Check(EditedPhotoPreviewKey.IsEdited(record),"Saved exposure is edited");
            var key=EditedPhotoPreviewKey.Create(record,null);
            Check(key==EditedPhotoPreviewKey.Create(record.Copy(),null),"Key is stable");
            Check(EditedPhotoPreviewKey.Create(record,null,rendererVersion:"1")!=EditedPhotoPreviewKey.Create(record,null,rendererVersion:"2"),"Renderer upgrade invalidates key");
            Check(key!=EditedPhotoPreviewKey.Create(record,null,edge:128),"Size participates in key");
            var lut=Path.Combine(root,"look.cube");File.WriteAllText(lut,"first");
            var lookRecord=record with {Edit=record.Edit! with {Look=lut}};
            var lookKey=EditedPhotoPreviewKey.Create(lookRecord,lut);
            File.WriteAllText(lut,"other");
            Check(lookKey!=EditedPhotoPreviewKey.Create(lookRecord,lut),"Resource content participates in key");
            var changed=0;store.Changed+=_=>changed++;
            store.SaveState(record.Identity,defaults);
            Check(changed==1 && !EditedPhotoPreviewKey.IsEdited(store.ReadState(path)),"Reset notifies and clears marker");
            store.SaveState(record.Identity,defaults);Check(changed==1,"Unchanged writes do not notify");
            var failing=new EditStore(Path.Combine(root,"edits"),(_,_)=>throw new IOException("injected"));
            var failedChanges=0;failing.Changed+=_=>failedChanges++;
            try {failing.SaveState(record.Identity,record.Edit);throw new Exception("Expected write failure");}catch(IOException){}
            Check(failedChanges==0,"Failed save never announces new state");
            var cache=new EditedPhotoPreviewCache(Path.Combine(root,"cache"),maximumEntries:2,maximumBytes:5);
            cache.Write(key,[1,2,3]);Check(cache.Read(key)!.SequenceEqual(new byte[]{1,2,3}),"Persistent cache roundtrip");
            cache.Write(lookKey,[4,5,6]);Check(cache.Read(key)==null && cache.Read(lookKey)!=null,"Byte budget evicts old entry");
            Check(new EditedPhotoPreviewCache(Path.Combine(root,"cache")).Read(lookKey)!=null,"Cache survives process restart");
            File.WriteAllBytes(path,[4,5,6,7]);
            Check(!EditedPhotoPreviewKey.IsEdited(store.ReadState(path)),"Replaced source does not inherit edit marker");
            using(var changedResource=new ManualResetEventSlim()) {
                using var watch=new PhotoPreviewResourceWatch(changedResource.Set);
                watch.Watch(new[]{lut});
                foreach(var content in new[]{"replacement-one","replacement-two"}) {
                    changedResource.Reset();
                    var temporary=lut+".new";File.WriteAllText(temporary,content);File.Move(temporary,lut,true);
                    Check(changedResource.Wait(TimeSpan.FromSeconds(5)),"Repeated atomic look replacement refreshes previews");
                }
                File.Delete(lut);Thread.Sleep(50);changedResource.Reset();
                File.WriteAllText(lut,"restored");
                Check(changedResource.Wait(TimeSpan.FromSeconds(5)),"Restored missing look refreshes previews");
            }
            Console.WriteLine("PASS: edited preview semantics, key invalidation, notifications, disk cache");
        } finally {Directory.Delete(root,true);}
    }
    private static void Check(bool value,string message) {if(!value)throw new Exception(message);}
}
