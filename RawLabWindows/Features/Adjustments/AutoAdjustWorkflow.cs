using System.Windows;
using System.Windows.Automation;
using System.Windows.Media;
using System.Windows.Media.Animation;

namespace RawLab.Windows;

public partial class MainWindow
{
    private CancellationTokenSource? autoAdjustCts;
    private bool autoAdjustSpinnerAnimating;

    internal Func<string, Adjustments, CancellationToken, AutoAdjustEstimate>? AutoAdjustOperationForTests { get; set; }

    internal string? AutoAdjustDisabledReason =>
        AutoAdjustLogic.DisabledReason(documentController.File, documentController.Settings);

    internal bool CanAutoAdjust =>
        !documentController.Closing &&
        documentController.File != null &&
        previewController.Result != null &&
        AutoAdjustDisabledReason == null &&
        !documentController.AutoAdjusting &&
        !documentController.Exporting &&
        !documentController.Interacting &&
        documentController.EditGesture == null &&
        !previewController.Scheduler.Busy &&
        !canvasController.Transform.Active &&
        !workspaceController.AiJob.State.IsRunning &&
        !IsAgentTakeoverLocked &&
        !contentChangedPromptActive &&
        !cloudOpenPending &&
        !inspectorController.TransferPreparing &&
        inspectorController.PendingAllReset == null &&
        inspectorController.QuickPreset.Phase != QuickPresetPhase.Preparing &&
        workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Editing;

    internal void CancelAutoAdjust()
    {
        var cts = autoAdjustCts;
        autoAdjustCts = null;
        var wasRunning = documentController.AutoAdjusting;
        documentController.AutoAdjusting = false;
        if (cts != null)
        {
            try { cts.Cancel(); } catch { }
        }
        if (wasRunning && !documentController.Closing && documentController.Ready)
            RefreshAutoAdjustControls();
    }

    private void RefreshAutoAdjustControls()
    {
        if (AutoAdjustButton == null || MenuAutoAdjust == null) return;
        if (documentController.AutoAdjusting &&
            (IsAgentTakeoverLocked || contentChangedPromptActive || cloudOpenPending || documentController.Exporting))
        {
            CancelAutoAdjust();
            return;
        }
        var busy = documentController.AutoAdjusting;
        var disabledReason = AutoAdjustDisabledReason;
        var enabled = CanAutoAdjust;
        var helpText = busy
            ? Loc.Text("正在自动调整…")
            : disabledReason ?? Loc.Text("自动调整");
        AutoAdjustButton.IsEnabled = enabled;
        MenuAutoAdjust.IsEnabled = enabled;
        AutoAdjustButton.ToolTip = helpText;
        MenuAutoAdjust.ToolTip = disabledReason;
        AutomationProperties.SetName(AutoAdjustButton, Loc.Text("自动调整"));
        AutomationProperties.SetItemStatus(AutoAdjustButton, busy ? Loc.Text("正在自动调整…") : "");
        AutomationProperties.SetHelpText(AutoAdjustButton, disabledReason ?? "");
        if (AutoAdjustIcon != null)
            AutoAdjustIcon.Opacity = busy ? 0.0 : 1.0;
        if (AutoAdjustSpinner != null)
            AutoAdjustSpinner.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        UpdateAutoAdjustSpinnerAnimation(busy);
    }

    private void UpdateAutoAdjustSpinnerAnimation(bool running)
    {
        if (AutoAdjustSpinnerRotate == null) return;
        var shouldAnimate = running && SystemParameters.ClientAreaAnimation;
        if (shouldAnimate)
        {
            if (autoAdjustSpinnerAnimating) return;
            var animation = new DoubleAnimation(0, 360, TimeSpan.FromMilliseconds(900))
            {
                RepeatBehavior = RepeatBehavior.Forever,
            };
            AutoAdjustSpinnerRotate.BeginAnimation(RotateTransform.AngleProperty, animation);
            autoAdjustSpinnerAnimating = true;
        }
        else if (autoAdjustSpinnerAnimating)
        {
            AutoAdjustSpinnerRotate.BeginAnimation(RotateTransform.AngleProperty, null);
            AutoAdjustSpinnerRotate.Angle = 0;
            autoAdjustSpinnerAnimating = false;
        }
    }

    private bool CanCommitAutoAdjustResult(string path, long photoRevision, long editRevision, Adjustments snapshot) =>
        !documentController.Closing &&
        documentController.File == path &&
        documentController.OpenRevision == photoRevision &&
        documentController.EditRevision == editRevision &&
        snapshot.Capture().SameAs(documentController.Settings.Capture()) &&
        !documentController.Exporting &&
        !documentController.Interacting &&
        documentController.EditGesture == null &&
        !canvasController.Transform.Active &&
        !workspaceController.AiJob.State.IsRunning &&
        !IsAgentTakeoverLocked &&
        !contentChangedPromptActive &&
        !cloudOpenPending &&
        !inspectorController.TransferPreparing &&
        inspectorController.PendingAllReset == null &&
        inspectorController.QuickPreset.Phase != QuickPresetPhase.Preparing &&
        workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Editing &&
        AutoAdjustDisabledReason == null;

    private static Exception WrapAutoAdjustFailure(Exception error)
    {
        if (error is AutoAdjustUnsupportedException) return error;
        var prefix = Loc.Format("无法自动调整：{0}", "");
        if (!string.IsNullOrEmpty(prefix) && error.Message.StartsWith(prefix, StringComparison.Ordinal))
            return error;
        return new InvalidOperationException(Loc.Format("无法自动调整：{0}", error.Message), error);
    }

    internal void TriggerAutoAdjustForTests() => AutoAdjustClicked(this, new RoutedEventArgs());

    private async void AutoAdjustClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || !CanAutoAdjust) return;
        // 先提交界面里尚未确认的数值输入，并把未落盘的改动存成独立一步，保证自动调整单独占一步撤销。
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
        {
            if (row.Commit()) continue;
            row.Number.Focus();
            return;
        }
        if (!SaveEdits()) return;
        if (documentController.File == null || !CanAutoAdjust) return;

        var path = documentController.File;
        var snapshot = documentController.Settings.Clone();
        var revision = documentController.EditRevision;
        var photoRevision = documentController.OpenRevision;
        var isRaw = !LibraryEntry.IsRaster(path);
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        var customOperation = AutoAdjustOperationForTests;

        using var cts = new CancellationTokenSource();
        autoAdjustCts = cts;
        documentController.AutoAdjusting = true;
        RefreshControls();

        try
        {
            var token = cts.Token;
            var estimate = await Task.Run(() =>
            {
                token.ThrowIfCancellationRequested();
                if (customOperation != null)
                    return customOperation(path, snapshot, token);
                using var meter = CreateRenderEngine(gpuMode: 1, aiBackend: aiBackend, aiDeviceID: aiDevice);
                return meter.EstimateAutoAdjust(path, snapshot, cancellationToken: token);
            });

            if (!ReferenceEquals(autoAdjustCts, cts)) return;
            autoAdjustCts = null;
            documentController.AutoAdjusting = false;
            if (cts.IsCancellationRequested || !CanCommitAutoAdjustResult(path, photoRevision, revision, snapshot))
                return;

            var next = AutoAdjustLogic.ApplyingAutoAdjust(estimate, documentController.Settings, isRaw);
            if (next.Capture().SameAs(documentController.Settings.Capture()))
                return;

            documentController.Settings = next;
            MarkEdited();
            Schedule();
        }
        catch (OperationCanceledException)
        {
            if (ReferenceEquals(autoAdjustCts, cts))
            {
                autoAdjustCts = null;
                documentController.AutoAdjusting = false;
            }
        }
        catch (Exception error)
        {
            if (!ReferenceEquals(autoAdjustCts, cts)) return;
            autoAdjustCts = null;
            documentController.AutoAdjusting = false;
            if (!cts.IsCancellationRequested &&
                !documentController.Closing &&
                documentController.File == path &&
                documentController.OpenRevision == photoRevision &&
                documentController.EditRevision == revision &&
                !documentController.Exporting &&
                !IsAgentTakeoverLocked)
            {
                Report(WrapAutoAdjustFailure(error));
            }
        }
        finally
        {
            if (ReferenceEquals(autoAdjustCts, cts))
            {
                autoAdjustCts = null;
                documentController.AutoAdjusting = false;
            }
            if (!documentController.Closing)
                RefreshControls();
        }
    }
}
