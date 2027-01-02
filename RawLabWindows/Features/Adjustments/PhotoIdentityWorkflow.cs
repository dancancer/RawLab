using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private const FileAttributes CloudOnlyFileAttributes =
        FileAttributes.Offline | (FileAttributes)0x00040000 | (FileAttributes)0x00400000;

    private long cloudOpenGeneration;
    private CancellationTokenSource? cloudOpenCts;
    private bool cloudOpenPending;
    private bool contentChangedPromptActive;
    private Task? pendingCloudOpenTask;
    private EditStore? maintainedEditStore;

    internal Func<string, bool>? IsCloudOnlyPhotoForTests { get; set; }
    internal Action<string, CancellationToken>? MaterializeCloudOnlyPhotoForTests { get; set; }
    internal TimeSpan? PhotoIdentityBackfillInitialDelayForTests { get; set; }
    internal TimeSpan? PhotoIdentityBackfillWriteDebounceForTests { get; set; }
    internal Func<DateTime>? StoreBackupDateProviderForTests { get; set; }
    internal bool CloudOpenPendingForTests => cloudOpenPending;
    internal Task? PendingCloudOpenTaskForTests => pendingCloudOpenTask;

    internal static bool DefaultIsCloudOnlyPhoto(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return false;
        try
        {
            var attrs = File.GetAttributes(path);
            return (attrs & CloudOnlyFileAttributes) != 0;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
        {
            return false;
        }
    }

    internal static void DefaultMaterializeCloudOnlyPhoto(string path, CancellationToken cancellationToken)
    {
        cancellationToken.ThrowIfCancellationRequested();
        using var stream = new FileStream(
            path,
            FileMode.Open,
            FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete,
            4096,
            FileOptions.SequentialScan);
        cancellationToken.ThrowIfCancellationRequested();
        Span<byte> firstByte = stackalloc byte[1];
        _ = stream.Read(firstByte);
    }

    private bool IsCloudOnlyPhoto(string path) =>
        (IsCloudOnlyPhotoForTests ?? DefaultIsCloudOnlyPhoto)(path);

    private void CancelPendingCloudOpen()
    {
        Interlocked.Increment(ref cloudOpenGeneration);
        var previous = Interlocked.Exchange(ref cloudOpenCts, null);
        if (previous != null)
        {
            try { previous.Cancel(); } catch { }
            try { previous.Dispose(); } catch { }
        }
        if (cloudOpenPending)
        {
            cloudOpenPending = false;
            RefreshAutoAdjustControls();
            RefreshRenderIndicator();
        }
    }

    private bool TryBeginCloudOnlyOpen(string path, BitmapSource? placeholder)
    {
        if (!IsCloudOnlyPhoto(path))
        {
            CancelPendingCloudOpen();
            return false;
        }

        CancelPendingCloudOpen();
        CancelAutoAdjust();
        ExitMaskLayerIsolation(reschedule: false);
        var generation = Interlocked.Increment(ref cloudOpenGeneration);
        var cts = new CancellationTokenSource();
        cloudOpenCts = cts;
        cloudOpenPending = true;
        RefreshAutoAdjustControls();
        RefreshRenderIndicator(atOnce: true);
        SetStatus(() => Loc.Text("正在显影…"));

        var store = documentController.Persistence.EnsureStore();
        var materialize = MaterializeCloudOnlyPhotoForTests ?? DefaultMaterializeCloudOnlyPhoto;

        pendingCloudOpenTask = Task.Run(() =>
        {
            HDRSourceInfo? openedHDR = null;
            PhotoIdentityResolution? preResolved = null;
            Exception? preResolvedUnusable = null;
            Exception? fatalError = null;
            try
            {
                materialize(path, cts.Token);
                cts.Token.ThrowIfCancellationRequested();
                if (!LibraryEntry.IsImage(path))
                    throw new InvalidOperationException(Loc.Text("请选择支持的照片文件。"));
                if (PhotoInput.IsHDRContainer(path)) PhotoInput.ProbeHDR(path, out openedHDR);
                else if (PhotoInput.IsRaw(path)) PhotoInput.ProbeCameraRaw(path, out openedHDR);
                cts.Token.ThrowIfCancellationRequested();
                try
                {
                    preResolved = store.InspectPhotoIdentity(path, allowCloudDownload: true);
                }
                catch (UnusableEditRecordException unusable)
                {
                    preResolvedUnusable = unusable;
                }
            }
            catch (OperationCanceledException) when (cts.Token.IsCancellationRequested)
            {
                return;
            }
            catch (Exception error)
            {
                fatalError = error;
            }

            if (Dispatcher.HasShutdownStarted || Dispatcher.HasShutdownFinished) return;
            _ = Dispatcher.BeginInvoke(new Action(() =>
            {
                if (Volatile.Read(ref cloudOpenGeneration) != generation || documentController.Closing)
                    return;

                cloudOpenPending = false;
                if (ReferenceEquals(cloudOpenCts, cts))
                {
                    cloudOpenCts = null;
                    cts.Dispose();
                }
                RefreshAutoAdjustControls();
                RefreshRenderIndicator();

                if (documentController.Exporting || IsAgentTakeoverLocked)
                    return;

                if (fatalError != null)
                {
                    // 取不下来就留在旧照片上并报错，旧照片可继续编辑与保存。
                    Report(fatalError);
                    return;
                }

                CloseQuickPresets();
                CancelParameterInputs();
                CancelViewingInput();
                if (!ResolveTransformDraft() || !SaveEditsOrConfirmSwitchPhoto())
                    return;

                CompleteOpenFile(
                    path,
                    placeholder,
                    openedHDR,
                    preResolved,
                    preResolvedUnusable,
                    alreadyPreparedForSwitch: true);
            }));
        });
        return true;
    }

    private PhotoContentChangedDecision? ConfirmContentChangedOnOpen(string input)
    {
        CancelAutoAdjust();
        ExitMaskLayerIsolation(reschedule: false);
        if (documentController.ConfirmContentChangedDecision != null)
        {
            contentChangedPromptActive = true;
            RefreshAutoAdjustControls();
            try { return documentController.ConfirmContentChangedDecision(input); }
            finally { contentChangedPromptActive = false; RefreshAutoAdjustControls(); }
        }
        if (!IsLoaded || !IsVisible) return null;

        contentChangedPromptActive = true;
        RefreshAutoAdjustControls();
        try
        {
            var dialog = new Window
            {
                Title = Loc.Text("沿用之前的调整？"),
                Owner = this,
                Width = 520,
                MaxHeight = Math.Max(240, ActualHeight - 80),
                SizeToContent = SizeToContent.Height,
                ResizeMode = ResizeMode.NoResize,
                ShowInTaskbar = false,
                WindowStartupLocation = WindowStartupLocation.CenterOwner
            };
            AutomationProperties.SetAutomationId(dialog, "editor.photoIdentity.contentChanged");
            KeyboardNavigation.SetTabNavigation(dialog, KeyboardNavigationMode.Cycle);

            var grid = new Grid { Margin = new Thickness(24) };
            grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
            grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
            grid.RowDefinitions.Add(new() { Height = GridLength.Auto });

            grid.Children.Add(new TextBlock
            {
                Text = Loc.Text("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。"),
                TextWrapping = TextWrapping.Wrap
            });

            var applyToRemaining = new CheckBox
            {
                Content = Loc.Text("其余照片也这样处理"),
                Margin = new Thickness(0, 14, 0, 0)
            };
            Grid.SetRow(applyToRemaining, 1);
            grid.Children.Add(applyToRemaining);

            bool? chosen = null;
            var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
            var keep = new Button { Content = Loc.Text("沿用"), IsDefault = true };
            keep.Click += (_, _) => { chosen = true; dialog.DialogResult = true; };
            var discard = new Button { Content = Loc.Text("不沿用"), Margin = new Thickness(8, 0, 0, 0) };
            discard.Click += (_, _) => { chosen = false; dialog.DialogResult = false; };
            actions.Children.Add(keep);
            actions.Children.Add(discard);
            Grid.SetRow(actions, 2);
            grid.Children.Add(actions);

            dialog.Content = grid;
            var focus = Keyboard.FocusedElement;
            _ = dialog.ShowDialog();
            if (focus is UIElement control && control.IsVisible) control.Focus();
            // 只有明确点击了“沿用”或“不沿用”才作数；关掉对话框当作没选，不动旧记录。
            return chosen is { } adopt
                ? new PhotoContentChangedDecision(adopt, applyToRemaining.IsChecked == true)
                : null;
        }
        finally
        {
            contentChangedPromptActive = false;
            RefreshAutoAdjustControls();
        }
    }

    private (bool? Adopt, bool Prompted) ConfirmBatchContentChanged(int count, IReadOnlyList<string> paths, Window? owner = null)
    {
        CancelAutoAdjust();
        if (documentController.ConfirmBatchContentChangedDecision != null)
        {
            contentChangedPromptActive = true;
            RefreshAutoAdjustControls();
            try { return (documentController.ConfirmBatchContentChangedDecision(count, paths), true); }
            finally { contentChangedPromptActive = false; RefreshAutoAdjustControls(); }
        }
        var host = owner ?? this;
        if (!host.IsLoaded || !host.IsVisible) return (null, false);

        contentChangedPromptActive = true;
        RefreshAutoAdjustControls();
        try
        {
            var dialog = new Window
            {
                Title = Loc.Format("有 {0} 张照片的内容变了", count),
                Owner = host,
                Width = 520,
                MaxHeight = Math.Max(240, host.ActualHeight - 80),
                SizeToContent = SizeToContent.Height,
                ResizeMode = ResizeMode.NoResize,
                ShowInTaskbar = false,
                WindowStartupLocation = WindowStartupLocation.CenterOwner
            };
            AutomationProperties.SetAutomationId(dialog, "editor.photoIdentity.batchContentChanged");
            KeyboardNavigation.SetTabNavigation(dialog, KeyboardNavigationMode.Cycle);

            var grid = new Grid { Margin = new Thickness(24) };
            grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
            grid.RowDefinitions.Add(new() { Height = GridLength.Auto });

            grid.Children.Add(new TextBlock
            {
                Text = Loc.Text("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。"),
                TextWrapping = TextWrapping.Wrap
            });

            bool? chosen = null;
            var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
            var keep = new Button { Content = Loc.Text("沿用"), IsDefault = true };
            keep.Click += (_, _) => { chosen = true; dialog.DialogResult = true; };
            var discard = new Button { Content = Loc.Text("不沿用"), Margin = new Thickness(8, 0, 0, 0) };
            discard.Click += (_, _) => { chosen = false; dialog.DialogResult = false; };
            actions.Children.Add(keep);
            actions.Children.Add(discard);
            Grid.SetRow(actions, 1);
            grid.Children.Add(actions);

            dialog.Content = grid;
            var focus = Keyboard.FocusedElement;
            _ = dialog.ShowDialog();
            if (focus is UIElement control && control.IsVisible) control.Focus();
            return (chosen, true);
        }
        finally
        {
            contentChangedPromptActive = false;
            RefreshAutoAdjustControls();
        }
    }

    // 返回是否继续：没有内容变化、明确选了“沿用/不沿用”或窗口不可见无法询问时继续；用户直接关掉询问框则取消本次操作。
    internal async Task<bool> ResolveBatchContentChangedIfNeededAsync(
        IEnumerable<string> paths,
        Window? owner = null,
        Func<bool>? isCancelled = null)
    {
        var unique = paths
            .Where(p => !string.IsNullOrWhiteSpace(p))
            .Select(Path.GetFullPath)
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .ToArray();
        if (unique.Length == 0) return true;

        EditStore store;
        try { store = documentController.Persistence.EnsureStore(); }
        catch { return true; }

        var pending = await Task.Run(() =>
        {
            var found = new List<(string Path, string Fingerprint)>();
            foreach (var p in unique)
            {
                if (isCancelled?.Invoke() == true || documentController.Closing) return found;
                try
                {
                    var res = store.InspectPhotoIdentity(p, allowCloudDownload: true);
                    if (res.NeedsDecision)
                        found.Add((p, res.CurrentFingerprint));
                }
                catch
                {
                }
            }
            return found;
        });

        if (isCancelled?.Invoke() == true || documentController.Closing)
            return false;
        if (pending.Count == 0)
            return true;

        var (decision, prompted) = ConfirmBatchContentChanged(pending.Count, pending.Select(x => x.Path).ToArray(), owner);
        if (isCancelled?.Invoke() == true || documentController.Closing)
            return false;
        if (decision is not { } adopt)
            return !prompted;

        await Task.Run(() =>
        {
            foreach (var item in pending)
            {
                if (isCancelled?.Invoke() == true || documentController.Closing) return;
                try
                {
                    _ = store.ApplyContentChangedDecision(
                        item.Path,
                        string.IsNullOrEmpty(item.Fingerprint) ? null : item.Fingerprint,
                        adopt);
                }
                catch
                {
                }
            }
        });
        return isCancelled?.Invoke() != true && !documentController.Closing;
    }

    private void StartStoreBackgroundMaintenance(EditStore? store, bool takeRecoveryNotice = true)
    {
        if (maintainedEditStore != null && !ReferenceEquals(maintainedEditStore, store))
        {
            maintainedEditStore.StopPhotoIdentityBackfill();
            maintainedEditStore.WaitForPendingBackup();
        }
        maintainedEditStore = store;
        if (store == null || !store.IsNativeSqliteBacked) return;

        store.SetPhotoIdentityBackfillPaused(documentController.Exporting);
        store.StartPhotoIdentityBackfill(
            initialDelay: PhotoIdentityBackfillInitialDelayForTests,
            writeDebounce: PhotoIdentityBackfillWriteDebounceForTests,
            onDiagnostic: ex => documentController.DiagnosticSession.RecordError("editPersistence", "photoIdentityBackfill", ex));
        store.StartDailyBackup(
            dateProvider: StoreBackupDateProviderForTests,
            onDiagnostic: (msg, ex) => documentController.DiagnosticSession.RecordError("editPersistence", "dailyBackup", ex ?? new IOException(msg)));

        if (takeRecoveryNotice)
            _ = CheckStoreRecoveryNoticeAsync(store);
    }

    internal async Task CheckStoreRecoveryNoticeAsync(EditStore store)
    {
        StoreRecoveryNotice? notice;
        try { notice = await store.TakeRecoveryNoticeAsync(); }
        catch { return; }
        if (notice == null || documentController.Closing) return;
        if (Dispatcher.HasShutdownStarted || Dispatcher.HasShutdownFinished) return;
        await Dispatcher.InvokeAsync(() =>
        {
            if (documentController.Closing || !ReferenceEquals(documentController.EditStore, store)) return;
            documentController.ActiveStoreRecoveryNotice = notice;
            RefreshStoreRecoveryBanner();
        });
    }

    private void RefreshStoreRecoveryBanner()
    {
        if (StoreRecoveryBanner == null || StoreRecoveryBannerText == null) return;
        if (documentController.ActiveStoreRecoveryNotice is { } notice)
        {
            StoreRecoveryBannerText.Text = notice.FormatMessage();
            StoreRecoveryBanner.Visibility = Visibility.Visible;
        }
        else
        {
            StoreRecoveryBannerText.Text = "";
            StoreRecoveryBanner.Visibility = Visibility.Collapsed;
        }
        RefreshHDRPresentation();
    }

    private void DismissStoreRecoveryBannerClicked(object sender, RoutedEventArgs e)
    {
        documentController.ActiveStoreRecoveryNotice = null;
        RefreshStoreRecoveryBanner();
    }

    private void ShutdownPhotoIdentityForClose()
    {
        CancelPendingCloudOpen();
        documentController.StopActiveStoreMaintenance();
        documentController.EditStore?.Dispose();
    }
}
