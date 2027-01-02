using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void InitializeHslTarget()
    {
        HslEditor.TargetChanged += SetHslTargetMode;
        HslEditor.TargetInputCancelled += CancelHslTarget;
        CurveEditor.TargetChanged += SetCurveTargetMode;
        CurveEditor.TargetInputCancelled += CancelCurveTarget;
        ResultCanvas.HslTargetStarted += point => { if (canvasController.CanvasProbes.IsCurveTarget) BeginCurveTarget(point); else BeginHslTarget(point); };
        ResultCanvas.HslTargetMoved += delta => { if (canvasController.CanvasProbes.IsCurveTarget) MoveCurveTarget(delta); else MoveHslTarget(delta); };
        ResultCanvas.HslTargetEnded += () => { if (canvasController.CanvasProbes.IsCurveTarget) EndCurveTarget(); else EndHslTarget(); };
        ResultCanvas.HslTargetCancelled += () => { if (canvasController.CanvasProbes.IsCurveTarget) CancelCurveTarget(); else CancelHslTarget(); };
        ResultCanvas.HslTargetKey += delta => { if (canvasController.CanvasProbes.IsCurveTarget) KeyCurveTarget(delta); else KeyHslTarget(delta); };
        ResultCanvas.HslTargetRejected += () =>
        {
            if (canvasController.CanvasProbes.IsCurveTarget)
            {
                CancelCurveTarget();
                canvasController.CurveTargetNotice = HslTargetAvailability.Outside;
                RefreshCurveTarget();
            }
            else
            {
                CancelHslTarget();
                canvasController.HslTargetNotice = HslTargetAvailability.Outside;
                RefreshHslTarget();
            }
        };
        ResultCanvas.HslTargetAllowed = point => new FrameworkElement[]
        {
            NeutralLabel, FilmLabel, InfoOverlay, StoreRecoveryBanner, ExternalReloadBanner, HslTargetBanner, InspectionOverlayChip, FocusPointUnavailableChip, InspectionHud
        }.All(element => !element.IsVisible || !new Rect(element.TranslatePoint(new Point(), ResultCanvas), element.RenderSize).Contains(point));
    }

    private void SetHslTargetMode(bool enabled, int axis)
    {
        CancelHslTarget();
        canvasController.HslTargetAxis = axis;
        if (enabled) ActivateCanvasProbe(CanvasProbeMode.HslTarget);
        else canvasController.CanvasProbes.Deactivate(CanvasProbeMode.HslTarget);
        RefreshHslTarget();
    }

    private void RefreshHslTarget()
    {
        var hslActive = canvasController.CanvasProbes.IsHslTarget &&
            inspectorController.IsToolExpanded(EditorAdjustmentTool.Hsl) &&
            !inspectorController.IsModalMode &&
            !canvasController.Transform.Active;
        var curveActive = canvasController.CanvasProbes.IsCurveTarget &&
            inspectorController.IsToolExpanded(EditorAdjustmentTool.ToneCurve) &&
            !inspectorController.IsModalMode &&
            !canvasController.Transform.Active;
        ResultCanvas.HslTargetEnabled = (hslActive || curveActive) && !IsAgentTakeoverLocked;
        HslTargetBanner.Visibility = ResultCanvas.HslTargetEnabled && AdjustmentPanel.Visibility != Visibility.Visible ? Visibility.Visible : Visibility.Collapsed;
        HslTargetBannerCaption.Text = Loc.Text(curveActive ? "拖动照片调整曲线；退出目标模式后可平移。" : "拖动照片调整颜色；退出目标模式后可平移。");
        if (curveActive)
        {
            var chTitle = canvasController.CurveTargetIsParametric
                ? Loc.Text("参数曲线")
                : canvasController.CurveTargetChannel switch
                {
                    ToneCurveChannel.Red => Loc.Text("红"),
                    ToneCurveChannel.Green => Loc.Text("绿"),
                    ToneCurveChannel.Blue => Loc.Text("蓝"),
                    _ => "RGB"
                };
            HslTargetBannerTitle.Text = Loc.Format("目标调整：{0}", chTitle);
            ResultCanvas.HslTargetPoint = canvasController.CurveTargetPoint;
        }
        else
        {
            HslTargetBannerTitle.Text = Loc.Format("目标调整：{0}", Loc.Text(canvasController.HslTargetAxis switch { 1 => "饱和度", 2 => "明度", _ => "色相" }));
            ResultCanvas.HslTargetPoint = canvasController.HslTargetPoint;
        }
        HslEditor.SetTarget(canvasController.CanvasProbes.IsHslTarget, canvasController.HslTargetAxis,
            canvasController.HslTarget.Waiting, canvasController.HslTarget.Selection, canvasController.HslTargetNotice);
        RefreshHDRPresentation();
    }

    private void ExitHslTargetClicked(object sender, RoutedEventArgs e)
    {
        if (canvasController.CanvasProbes.IsCurveTarget) SetCurveTargetMode(false, canvasController.CurveTargetChannel, canvasController.CurveTargetIsParametric);
        if (canvasController.CanvasProbes.IsHslTarget) SetHslTargetMode(false, canvasController.HslTargetAxis);
    }

    private void BeginHslTarget(Point point, double? keyDelta = null) => canvasController.BeginHslTarget(point, keyDelta, CanvasHost, RefreshHslTarget);
    private void AcceptHslTarget(RenderWork work, HslTargetSample sample, bool current) => canvasController.AcceptHslTarget(work, sample, current, CanvasHost, RefreshHslTarget);
    private void MoveHslTarget(double delta) => canvasController.MoveHslTarget(delta, CanvasHost);
    private void EndHslTarget() => canvasController.EndHslTarget(CanvasHost, RefreshHslTarget);
    private void CancelHslTarget() => canvasController.CancelHslTarget(true, CanvasHost, RefreshHslTarget);
    private void KeyHslTarget(double delta) => canvasController.KeyHslTarget(delta, CanvasHost, RefreshHslTarget);

    private void SetCurveTargetMode(bool enabled, ToneCurveChannel channel, bool isParametric = false)
    {
        CancelCurveTarget();
        canvasController.CurveTargetChannel = isParametric ? ToneCurveChannel.Rgb : channel;
        canvasController.CurveTargetIsParametric = isParametric;
        if (enabled) ActivateCanvasProbe(CanvasProbeMode.CurveTarget);
        else canvasController.CanvasProbes.Deactivate(CanvasProbeMode.CurveTarget);
        RefreshCurveTarget();
    }

    private void RefreshCurveTarget()
    {
        RefreshHslTarget();
        CurveEditor.SetTarget(
            canvasController.CanvasProbes.IsCurveTarget,
            canvasController.CurveTargetChannel,
            canvasController.CurveTargetIsParametric,
            canvasController.CurveTarget.Waiting,
            canvasController.CurveTarget.Selection,
            canvasController.CurveTargetNotice,
            canvasController.CurveTarget.SelectedParametricBand);
    }

    private void BeginCurveTarget(Point point, double? keyDelta = null) => canvasController.BeginCurveTarget(point, keyDelta, CanvasHost, RefreshCurveTarget);
    private void AcceptCurveTarget(RenderWork work, HslTargetSample sample, bool current) => canvasController.AcceptCurveTarget(work, sample, current, CanvasHost, RefreshCurveTarget);
    private void MoveCurveTarget(double delta) => canvasController.MoveCurveTarget(delta, CanvasHost);
    private void EndCurveTarget() => canvasController.EndCurveTarget(CanvasHost, RefreshCurveTarget);
    private void CancelCurveTarget() => canvasController.CancelCurveTarget(true, CanvasHost, RefreshCurveTarget);
    private void KeyCurveTarget(double delta) => canvasController.KeyCurveTarget(delta, CanvasHost, RefreshCurveTarget);
}
