using System.IO;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RawLab.Windows;

internal enum ObjectMaskDownloadPhase { Idle, Downloading, Installing }

internal sealed record ObjectSelectUiSnapshot(
    bool IsOpen,
    bool CanSelect,
    bool CanStepBack,
    bool CanFinish,
    bool IsUnsupported,
    ObjectSelectState.Hint? Hint,
    ObjectMaskDownloadPhase DownloadPhase,
    int DoneMegabytes,
    int TotalMegabytes,
    ulong ModelArchiveBytes,
    AIModelPackageErrorCode? DownloadError,
    ulong RequiredBytes);

public partial class MainWindow
{
    private readonly ObjectSelectState objectSelectState = new();
    private readonly DispatcherTimer objectSelectSlowTimer = new() { Interval = TimeSpan.FromMilliseconds(200) };
    private readonly SemaphoreSlim objectOverlayGate = new(1, 1);

    private ObjectMaskModel? objectMaskModel;
    private ObjectMaskRunner? objectSelectRunner;
    private bool objectSelectSlow;
    private bool objectSelectUnsupported;
    private bool objectPanTipOpen;
    private (string? File, long OpenRevision) objectSelectPhotoKey;
    private (string Path, long OpenRevision, LensSettings Lens, X3fMode X3fMode, string Mark)? objectLensMarkCache;

    // 复用单一专属 RenderEngine，避免 X3F 普通模式每次叠加渲染重复全图解码；关闭工具时释放。
    private RenderEngine? objectOverlayEngine;
    private int objectOverlayEngineCreationCount;
    private int objectOverlayInFlight;
    private long objectOverlayRequestEpoch;
    private GeometrySettings? objectOverlayGeometry;
    private int objectOverlayEdge;

    private CancellationTokenSource? objectDownloadCts;
    private ObjectMaskDownloadPhase objectDownloadPhase;
    private int objectDownloadDoneMb;
    private int objectDownloadTotalMb;
    private AIModelPackageErrorCode? objectDownloadError;
    private ulong objectDownloadRequiredBytes;

    internal Func<IObjectMaskCore>? ObjectMaskCoreFactoryForTests { get; set; }
    internal Func<SubjectMaskPicture>? ObjectMaskPictureOverrideForTests { get; set; }
    internal Func<ObjectSelection, BitmapSource?>? ObjectMaskOverlayOverrideForTests { get; set; }
    internal TimeSpan? ObjectMaskSettleDelayForTests { get; set; }
    internal ObjectSelectState ObjectSelectStateForTests => objectSelectState;
    internal void SetObjectMaskModelForTests(ObjectMaskModel model) => objectMaskModel = model;
    internal bool HasObjectOverlayEngineForTests => Volatile.Read(ref objectOverlayEngine) != null;
    internal int ObjectOverlayEngineCreationCountForTests => objectOverlayEngineCreationCount;
    internal int ObjectOverlayThreadForTests { get; private set; }
    internal Adjustments? LastObjectOverlaySettingsForTests { get; private set; }
    internal Func<BitmapSource?>? RenderObjectOverlayBitmapForTests { get; set; }
    internal void SelectObjectForTests() => SelectObject();
    internal void FinishObjectSelectForTests() => FinishObjectSelect();
    internal void CancelObjectSelectForTests() => CancelObjectSelect();
    internal void StepBackObjectSelectForTests() => StepBackObjectSelect();
    internal void DownloadObjectModelForTests() => DownloadObjectModel();
    internal bool CanSelectObjectForTests => CanSelectObject;
    internal void ApplyAdoptedEditToUiForTests(PhotoEditState saved) => ApplyAdoptedEditToUi(saved, documentController.CurrentEditRecord);

    private ObjectMaskModel ObjectModel => objectMaskModel ??= ObjectMaskModel.Create(documentController.Paths.ObjectMaskModelDirectory);
    private bool IsObjectSelectOpen => objectSelectState.IsOpen;
    /// <summary>点过面板上的开关后键盘焦点留在那里；指针在放大的照片上时，空格仍用来移动照片，而不是再按一次开关。</summary>
    private bool ObjectSelectTakesSpace => IsObjectSelectOpen && viewport.IsZoomed && (ResultCanvas.PointerOverPhoto || NeutralCanvas.PointerOverPhoto);
    private bool IsObjectSelectQueueBusy => objectSelectRunner?.IsBusy == true;
    private bool IsObjectOverlayBusy => Volatile.Read(ref objectOverlayInFlight) > 0;
    private bool IsObjectSelectModelDownloading => objectDownloadPhase != ObjectMaskDownloadPhase.Idle;

    internal static int ResolveObjectOverlayEdge(int previewLongEdge, bool hasFineEdge)
    {
        var cap = hasFineEdge ? 2048 : 960;
        var preview = previewLongEdge <= 0 ? 2048 : Math.Max(256, previewLongEdge);
        return Math.Min(preview, cap);
    }

    private void InitializeObjectSelect()
    {
        objectSelectSlowTimer.Tick += (_, _) =>
        {
            objectSelectSlowTimer.Stop();
            if (!objectSelectState.IsFinding || objectSelectSlow) return;
            objectSelectSlow = true;
            RefreshObjectSelectUi();
        };
        ResultCanvas.ObjectSelectBoxDrawn += box => ChangeObjectSelect(s => s.Draw(box));
        ResultCanvas.ObjectSelectClicked += (x, y, hit) => ChangeObjectSelect(s => s.Click(x, y, hit));
        MaskEditor.BindObject(new(SelectObject, StepBackObjectSelect, CancelObjectSelect, FinishObjectSelect, DownloadObjectModel));
        PreviewKeyDown += ObjectSelectPreviewKeyDown;
    }

    private ObjectSelectUiSnapshot CurrentObjectSelectUi() => new(
        IsOpen: objectSelectState.IsOpen,
        CanSelect: CanSelectObject,
        CanStepBack: objectSelectState.CanStepBack,
        CanFinish: objectSelectState.CanFinish,
        IsUnsupported: objectSelectUnsupported,
        Hint: objectSelectUnsupported ? ObjectSelectState.Hint.FromNotice(ObjectSelectState.NoticeKind.Unsupported) : objectSelectState.GetHint(objectSelectSlow),
        DownloadPhase: objectDownloadPhase,
        DoneMegabytes: objectDownloadDoneMb,
        TotalMegabytes: objectDownloadTotalMb,
        ModelArchiveBytes: objectMaskModel?.DownloadBytes ?? 0,
        DownloadError: objectDownloadError,
        RequiredBytes: objectDownloadRequiredBytes);

    internal void SelectObject()
    {
        if (!CanSelectObject || !CommitPendingParameterInputs()) return;
        ResultCanvas.CancelLocalDrag();
        CancelAllCanvasProbes(includeInspectionPin: true);
        if (ObjectMaskPhotoNow() is not { } photo) return;
        var hasRoom = documentController.Settings.LocalMasks.HasRoomForObjectMask();
        objectDownloadError = null;
        objectPanTipOpen = !workspaceController.InspectorPreferenceStore.Read().ObjectPanTipHidden;
        ChangeObjectSelect(s => s.Open(photo, hasRoom));
        // 点击按钮后把焦点交回画布，否则按回车或空格会再次触发按钮。
        if (objectSelectState.IsOpen) ResultCanvas.Focus();
    }

    internal void StepBackObjectSelect()
    {
        if (!objectSelectState.CanStepBack) return;
        ChangeObjectSelect(s => s.StepBack());
        if (objectSelectState.IsOpen) ResultCanvas.Focus();
    }

    internal void FinishObjectSelect()
    {
        if (!objectSelectState.CanFinish || !CommitPendingParameterInputs()) return;
        ChangeObjectSelect(s => s.Finish());
    }

    /// <summary>「取消」按钮或 Esc。正在拖框时先只取消这次拖动；取消工具时同时停掉模型下载。</summary>
    internal void CancelObjectSelect()
    {
        if (ResultCanvas.CancelObjectSelectDrag()) return;
        if (objectSelectState.IsOpen && IsObjectSelectModelDownloading)
            CancelObjectModelDownload();
        CloseObjectSelect();
    }

    /// <summary>切到别的图层、新建蒙版或启用画布吸管：没按完成就等于取消，后台下载不中断。</summary>
    private void CloseObjectSelect()
    {
        if (!objectSelectState.IsOpen) return;
        ChangeObjectSelect(s => s.Cancel());
    }

    private void LeaveObjectSelect() => ChangeObjectSelect(s => s.Leave());

    private void StopObjectSelectForClose()
    {
        CancelObjectModelDownload();
        LeaveObjectSelect();
        DisposeObjectOverlayEngine();
    }

    /// <summary>Esc 优先级：先取消正在进行的拖动（物体框选或局部工具），再取消「选择物体」工具。</summary>
    private bool HandleLocalEscape()
    {
        if (ResultCanvas.CancelObjectSelectDrag()) return true;
        if (ResultCanvas.CancelLocalDrag()) return true;
        if (objectSelectState.IsOpen && ShowsPhotoWorkspace)
        {
            CancelObjectSelect();
            return true;
        }
        return false;
    }

    /// <summary>撤消先退回工具里的步骤；正拖框时吞掉撤销，不误撤照片历史。</summary>
    private bool HandleObjectSelectUndo()
    {
        if (!ShowsPhotoWorkspace) return false;
        if (ResultCanvas.ObjectSelectDragActive) return true;
        if (!objectSelectState.CanStepBack) return false;
        StepBackObjectSelect();
        return true;
    }

    private void ObjectSelectPreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key is not (Key.Return or Key.Enter) || CurrentKeyboardModifiers != ModifierKeys.None) return;
        if (!ShowsPhotoWorkspace || !objectSelectState.IsOpen || !objectSelectState.CanFinish) return;
        var focused = Keyboard.FocusedElement as DependencyObject;
        var source = e.OriginalSource as DependencyObject;
        if (!CanToggleSidebarsOnTab(focused, source)) return;
        FinishObjectSelect();
        e.Handled = true;
    }

    private void SyncObjectSelect()
    {
        var photoKey = (documentController.File, documentController.OpenRevision);
        var keyChanged = photoKey != objectSelectPhotoKey;
        objectSelectPhotoKey = photoKey;

        if (keyChanged || LocalCanvasMode != LocalCanvasEditMode.LocalMasks)
        {
            if (objectSelectState.IsOpen || objectSelectRunner != null || objectSelectState.Notice != null)
                LeaveObjectSelect();
        }
        else if (objectSelectState.IsOpen)
        {
            if (ObjectMaskPhotoNow() is { } photo)
            {
                ChangeObjectSelect(s => s.PhotoChanged(photo));
                if (objectSelectState.IsOpen &&
                    objectSelectState.Selection is { } sel &&
                    (objectOverlayGeometry != documentController.Settings.Geometry ||
                     objectOverlayEdge != ResolveObjectOverlayEdge(ResultCanvas.PreviewLongEdge, sel.HasFineEdge)))
                {
                    RefreshObjectSelectOverlay();
                }
            }
            else
            {
                LeaveObjectSelect();
            }
        }
        RefreshObjectSelectUi();
    }

    private void ChangeObjectSelect(Func<ObjectSelectState, IReadOnlyList<ObjectSelectState.Effect>> change)
    {
        var wasOpen = objectSelectState.IsOpen;
        var previousSelection = objectSelectState.Selection;
        var effects = change(objectSelectState);

        if (objectSelectState.Notice == ObjectSelectState.NoticeKind.Unsupported)
            objectSelectUnsupported = true;

        var isOpen = objectSelectState.IsOpen;
        var selectionChanged = !Equals(objectSelectState.Selection, previousSelection);
        ResultCanvas.SetObjectSelectState(isOpen, objectSelectState.Prompt);

        if (wasOpen && !isOpen)
        {
            Interlocked.Increment(ref objectOverlayRequestEpoch);
            ResultCanvas.SetObjectSelectOverlayBitmap(null);
            DisposeObjectOverlayEngine();
        }
        else if (isOpen && selectionChanged)
        {
            RefreshObjectSelectOverlay();
        }

        UpdateObjectSelectSlowTimer();
        RefreshObjectSelectUi();
        if (wasOpen != isOpen) SyncMaskOverlayBitmap();

        foreach (var effect in effects)
            PerformObjectSelectEffect(effect);
    }

    private void PerformObjectSelectEffect(ObjectSelectState.Effect effect)
    {
        if (effect.Kind == ObjectSelectState.EffectKind.Write)
        {
            WriteObjectSelect(effect.Ticket!.Value, effect.Selection!);
            return;
        }
        var runner = EnsureObjectMaskRunner();
        runner.Perform(effect, RenderObjectPicture, documentController.Settings.LocalMasks.FreeRasterBudget());
    }

    private ObjectMaskRunner EnsureObjectMaskRunner() =>
        objectSelectRunner ??= new ObjectMaskRunner(
            CreateObjectMaskCore(),
            ChangeObjectSelect,
            action =>
            {
                if (!Dispatcher.HasShutdownStarted) Dispatcher.BeginInvoke(action);
            },
            onQueueIdle: () =>
            {
                if (!Dispatcher.HasShutdownStarted)
                    Dispatcher.BeginInvoke(() => { if (documentController.Closing) FinishClose(); });
            },
            settleDelay: ObjectMaskSettleDelayForTests);

    private IObjectMaskCore CreateObjectMaskCore()
    {
        if (ObjectMaskCoreFactoryForTests != null) return ObjectMaskCoreFactoryForTests();
        var model = ObjectModel;
        return new ObjectMaskSession(
            model,
            fineModelDirectories: () => SubjectModels.Directories(),
            aiDeviceProvider: () => workspaceController.AiPreference.DeviceID,
            isDeviceAvailable: id => RenderEngine.GetAIDevices(refresh: true).IsAvailable(id),
            // 核心在后台队列上报信；读显卡设置的控件要回到界面线程，否则抛出的异常会盖掉已经算好的结果。
            log: message =>
            {
                if (!Dispatcher.HasShutdownStarted)
                    Dispatcher.BeginInvoke(() => workspaceController.AiDiagnostics.Capture(
                        new InvalidOperationException(message),
                        new("object_mask", workspaceController.AiPreference.DeviceID, RequestedAIBackend, documentController.File,
                            Devices: RenderEngine.GetAIDevices().JSON, ModelDirectory: documentController.Paths.ObjectMaskModelDirectory)));
            },
            onModelDamaged: () =>
            {
                if (!Dispatcher.HasShutdownStarted)
                    Dispatcher.BeginInvoke(() =>
                    {
                        objectDownloadError = AIModelPackageErrorCode.MemberVerificationFailed;
                        RefreshObjectSelectUi();
                    });
            });
    }

    private void RenderObjectPicture(CancellationToken token, Action<SubjectMaskPicture?, Exception?> deliver)
    {
        if (ObjectMaskPictureOverrideForTests is { } fake)
        {
            _ = Task.Run(() =>
            {
                try
                {
                    token.ThrowIfCancellationRequested();
                    deliver(fake(), null);
                }
                catch (Exception ex) { deliver(null, ex); }
            }, CancellationToken.None);
            return;
        }
        if (documentController.File is not { } file)
        {
            deliver(null, new ObjectMaskFailureException(ObjectMaskFailure.Failed));
            return;
        }
        var settings = documentController.Settings.Clone();
        var gpuMode = RequestedGpuMode;
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        _ = Task.Run(async () =>
        {
            try
            {
                var picture = await RenderSubjectPictureAsync(file, settings, gpuMode, aiBackend, aiDevice, token).ConfigureAwait(false);
                deliver(picture, null);
            }
            catch (Exception ex) { deliver(null, ex); }
        }, CancellationToken.None);
    }

    private void WriteObjectSelect(ObjectSelectState.Ticket ticket, ObjectSelection selection)
    {
        if (ObjectMaskPhotoNow() is not { } now || !objectSelectState.MayWrite(ticket, now)) return;
        if (!CanWriteDetectedMask)
        {
            _ = Task.Delay(100).ContinueWith(_ =>
            {
                if (!Dispatcher.HasShutdownStarted)
                    Dispatcher.BeginInvoke(() => WriteObjectSelect(ticket, selection));
            }, TaskScheduler.Default);
            return;
        }
        // 先结束之前的防抖编辑，使新写入的物体图层自成一步撤销。
        if (editSaveTimer.IsEnabled) SaveEdits();
        var written = AddObjectLayer(selection.Raster);
        ChangeObjectSelect(s => written ? s.Written(ticket) : s.NotWritten(ticket));
    }

    private bool AddObjectLayer(LocalMaskRasterParams raster)
    {
        RefreshLocalSubEditors(EditorToolMode.LocalMasks);
        return MaskEditor.AddImageLayer(Loc.Text("物体"), raster);
    }

    private void RefreshObjectSelectOverlay()
    {
        var epoch = Interlocked.Increment(ref objectOverlayRequestEpoch);
        objectOverlayGeometry = documentController.Settings.Geometry;
        if (!objectSelectState.IsOpen || objectSelectState.Selection is not { } selection || documentController.File is not { } file)
        {
            ResultCanvas.SetObjectSelectOverlayBitmap(null);
            return;
        }
        var edge = ResolveObjectOverlayEdge(ResultCanvas.PreviewLongEdge, selection.HasFineEdge);
        objectOverlayEdge = edge;

        if (ObjectMaskOverlayOverrideForTests is { } fakeOverlay)
        {
            ResultCanvas.SetObjectSelectOverlayBitmap(fakeOverlay(selection));
            return;
        }

        var layer = new LocalMaskLayer(
            id: "obj-preview",
            name: "",
            components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, raster: selection.Raster)]);
        var shown = documentController.Settings.Clone();
        // 选区只要照片的长宽比：普通模式要解码整张 X3F 才知道尺寸，Legacy 读文件头就有。
        if (PhotoInput.IsNormalX3f(file, shown))
        {
            shown.X3fMode = X3fMode.Legacy;
            shown.Lens = new LensSettings();
        }
        shown.AIDenoiseEnabled = false;
        shown.LocalMasks = new LocalMaskStackSettings([layer]);
        var lut = documentController.Lut;
        var gpuMode = RequestedGpuMode;
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;

        // 锁空着时 WaitAsync 立即返回，后面的建引擎和出图就会留在界面线程上；X3F 普通模式要在这里完整解码。
        Interlocked.Increment(ref objectOverlayInFlight);
        _ = Task.Run(() => RenderObjectOverlayAsync(epoch, file, shown, lut, layer.Id, edge, gpuMode, aiBackend, aiDevice));
    }

    private async Task RenderObjectOverlayAsync(
        long epoch, string file, Adjustments shown, string? lut, string layerId, int edge,
        int gpuMode, int aiBackend, string aiDevice)
    {
        BitmapSource? bitmap = null;
        try
        {
            await objectOverlayGate.WaitAsync().ConfigureAwait(false);
            try
            {
                if (epoch != Interlocked.Read(ref objectOverlayRequestEpoch)) return;
                ObjectOverlayThreadForTests = Environment.CurrentManagedThreadId;
                LastObjectOverlaySettingsForTests = shown;
                var engine = Volatile.Read(ref objectOverlayEngine);
                if (engine == null)
                {
                    engine = CreateRenderEngine(gpuMode: gpuMode, aiBackend: aiBackend, aiDeviceID: aiDevice);
                    Volatile.Write(ref objectOverlayEngine, engine);
                    Interlocked.Increment(ref objectOverlayEngineCreationCount);
                }
                engine.SetGpuMode(gpuMode);
                engine.SetAIDevice(aiDevice);
                bitmap = RenderObjectOverlayBitmapForTests != null
                    ? RenderObjectOverlayBitmapForTests()
                    : engine.RenderMaskOverlay(
                        file, shown, lut, edge, interactive: true,
                        layerIndex: 0, layerId: layerId, opacity: 0.55f, applyGeometry: true);
            }
            catch (Exception)
            {
                bitmap = null;
            }
            finally { objectOverlayGate.Release(); }
        }
        finally
        {
            CompleteObjectOverlayWork();
        }

        if (Dispatcher.HasShutdownStarted || documentController.Closing) return;
        _ = Dispatcher.BeginInvoke(() =>
        {
            if (documentController.Closing || !objectSelectState.IsOpen || epoch != Interlocked.Read(ref objectOverlayRequestEpoch))
                return;
            ResultCanvas.SetObjectSelectOverlayBitmap(bitmap);
        });
    }

    private void DisposeObjectOverlayEngine()
    {
        if (Volatile.Read(ref objectOverlayEngine) == null && Volatile.Read(ref objectOverlayInFlight) == 0) return;
        Interlocked.Increment(ref objectOverlayInFlight);
        _ = Task.Run(async () =>
        {
            try
            {
                await objectOverlayGate.WaitAsync().ConfigureAwait(false);
                try
                {
                    Volatile.Read(ref objectOverlayEngine)?.Dispose();
                    Volatile.Write(ref objectOverlayEngine, null);
                }
                finally { objectOverlayGate.Release(); }
            }
            finally { CompleteObjectOverlayWork(); }
        });
    }

    private void CompleteObjectOverlayWork()
    {
        if (Interlocked.Decrement(ref objectOverlayInFlight) == 0 && documentController.Closing && !Dispatcher.HasShutdownStarted)
            Dispatcher.BeginInvoke(() => { if (documentController.Closing) FinishClose(); });
    }

    private void UpdateObjectSelectSlowTimer()
    {
        if (!objectSelectState.IsFinding)
        {
            objectSelectSlowTimer.Stop();
            objectSelectSlow = false;
            return;
        }
        if (!objectSelectSlowTimer.IsEnabled && !objectSelectSlow)
            objectSelectSlowTimer.Start();
    }

    private ObjectMaskPhoto? ObjectMaskPhotoNow()
    {
        if (documentController.File is not { } file || documentController.Settings.IsHDREditing) return null;
        var openRev = documentController.OpenRevision;
        var lens = documentController.Settings.Lens;
        var x3f = documentController.Settings.X3fMode;
        if (objectLensMarkCache is not { } cached ||
            cached.Path != file || cached.OpenRevision != openRev ||
            cached.Lens != lens || cached.X3fMode != x3f)
        {
            var mark = SubjectMaskLensMark.Of(new Adjustments { Lens = lens, X3fMode = x3f }, file);
            cached = (file, openRev, lens, x3f, mark);
            objectLensMarkCache = cached;
        }
        return new ObjectMaskPhoto(openRev, cached.Mark, x3f);
    }

    private bool CommitPendingParameterInputs()
    {
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
        {
            if (row.Commit()) continue;
            row.Number.Focus();
            return false;
        }
        return true;
    }

    internal void DownloadObjectModel()
    {
        if (IsObjectSelectModelDownloading) return;
        var model = ObjectModel;
        objectDownloadCts?.Cancel();
        objectDownloadCts?.Dispose();
        var cts = new CancellationTokenSource();
        objectDownloadCts = cts;
        objectDownloadError = null;
        objectDownloadRequiredBytes = 0;
        objectDownloadTotalMb = Math.Max(1, ObjectModelMegabytes(model.DownloadBytes));
        objectDownloadDoneMb = 0;
        objectDownloadPhase = ObjectMaskDownloadPhase.Downloading;
        RefreshObjectSelectUi();
        _ = RunObjectModelDownloadAsync(model, cts);
    }

    private async Task RunObjectModelDownloadAsync(ObjectMaskModel model, CancellationTokenSource current)
    {
        try
        {
            await model.DownloadAsync(current.Token, step =>
            {
                if (Dispatcher.HasShutdownStarted) return;
                Dispatcher.BeginInvoke(() =>
                {
                    if (objectDownloadCts != current) return;
                    objectDownloadPhase = step.Kind == AIModelInstallPhaseKind.Downloading
                        ? ObjectMaskDownloadPhase.Downloading
                        : ObjectMaskDownloadPhase.Installing;
                    var done = Math.Min(ObjectModelMegabytes(step.CompletedBytes), objectDownloadTotalMb);
                    if (step.Kind == AIModelInstallPhaseKind.Downloading && objectDownloadDoneMb == done && done > 0) return;
                    objectDownloadDoneMb = done;
                    RefreshObjectSelectUi();
                });
            });
        }
        catch (Exception error)
        {
            if (objectDownloadCts != current) return;
            objectDownloadCts = null;
            objectDownloadPhase = ObjectMaskDownloadPhase.Idle;
            var pkgError = error as AIModelPackageException;
            if (pkgError?.Code != AIModelPackageErrorCode.Cancelled && error is not OperationCanceledException)
            {
                objectDownloadError = pkgError?.Code ?? AIModelPackageErrorCode.FileSystemError;
                objectDownloadRequiredBytes = pkgError?.RequiredBytes ?? 0;
                workspaceController.AiDiagnostics.Capture(
                    error,
                    new("object_mask_download", workspaceController.AiPreference.DeviceID, RequestedAIBackend,
                        documentController.File, ModelDirectory: documentController.Paths.ObjectMaskModelDirectory));
            }
            RefreshObjectSelectUi();
            return;
        }
        if (objectDownloadCts != current) return;
        objectDownloadCts = null;
        objectDownloadPhase = ObjectMaskDownloadPhase.Idle;
        objectDownloadError = null;
        ChangeObjectSelect(s => s.ModelInstalled());
    }

    private void CancelObjectModelDownload()
    {
        if (objectDownloadCts == null) return;
        var cts = objectDownloadCts;
        objectDownloadCts = null;
        objectDownloadPhase = ObjectMaskDownloadPhase.Idle;
        cts.Cancel();
        cts.Dispose();
        RefreshObjectSelectUi();
    }

    private async Task RemoveObjectModelAsync()
    {
        if (IsObjectSelectModelDownloading) return;
        LeaveObjectSelect();
        var runner = objectSelectRunner;
        if (runner != null) await runner.WaitForIdleAsync();
        await Task.Run(() => ObjectModel.Remove());
        RefreshObjectSelectUi();
    }

    private SettingsWindow.ObjectModelActions ObjectModelSettings => new(
        UsedBytes: () => ObjectModel.UsedBytes(),
        RemoveAsync: RemoveObjectModelAsync,
        InUse: () => IsObjectSelectModelDownloading);

    private void RefreshObjectSelectUi()
    {
        MaskEditor.RefreshObject(CurrentObjectSelectUi());
        // 模型还没装好或所选显卡不在时工具用不了，先不提示怎样移动照片。
        ObjectPanTip.Visibility = objectPanTipOpen && objectSelectState.IsOpen &&
            objectSelectState.GetHint(slow: false) != ObjectSelectState.Hint.ModelMissing &&
            objectSelectState.Notice != ObjectSelectState.NoticeKind.DeviceMissing
            ? Visibility.Visible
            : Visibility.Collapsed;
    }

    private void CloseObjectPanTipClicked(object sender, RoutedEventArgs e)
    {
        objectPanTipOpen = false;
        RefreshObjectSelectUi();
    }

    private void NeverShowObjectPanTipClicked(object sender, RoutedEventArgs e)
    {
        CloseObjectPanTipClicked(sender, e);
        try { workspaceController.InspectorPreferenceStore.HideObjectPanTip(); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { Report(error); }
    }

    private static int ObjectModelMegabytes(ulong bytes) => (int)((bytes + 500_000UL) / 1_000_000UL);
}
