using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private bool CanUseWbProbe =>
        canvasController.CanUseWbProbe(
            documentController.File,
            documentController.Settings,
            documentController.Closing,
            documentController.Exporting);

    private void InitializeWbProbe()
    {
        WhiteBalanceEditor.EyedropperToggled += SetWbProbeMode;
        ResultCanvas.WbProbeClicked += BeginWbProbe;
        ResultCanvas.WbProbeCancelled += CancelWbProbe;
        ResultCanvas.WbProbeRejected += () =>
        {
            canvasController.WbProbeNotice = Loc.Text("请在调整后的照片区域取色。");
            RefreshWbProbe();
        };
    }

    private void SetWbProbeMode(bool enabled)
    {
        if (enabled && CanUseWbProbe)
        {
            ActivateCanvasProbe(CanvasProbeMode.WhiteBalance);
        }
        else
        {
            if (enabled) CancelCanvasProbeInputs();
            canvasController.CanvasProbes.Deactivate(CanvasProbeMode.WhiteBalance);
            canvasController.ResetWbProbeState();
        }
        RefreshWbProbe();
    }

    private void CancelWbProbe() => SetWbProbeMode(false);

    private void RefreshWbProbe()
    {
        var active = canvasController.CanvasProbes.IsWhiteBalance;
        var settings = documentController.Settings;
        var file = documentController.File;
        var wbExpanded = inspectorController.IsToolExpanded(EditorAdjustmentTool.WhiteBalance) &&
            !inspectorController.IsModalMode &&
            !canvasController.Transform.Active;
        ResultCanvas.WbProbeEnabled = ShowsInspector && active && wbExpanded && CanUseWbProbe && !IsAgentTakeoverLocked;
        if (wbExpanded)
        {
            var raster = file != null && PhotoInput.IsRaster(file) && !settings.IsHDREditing;
            var rasterMasterRecipe = raster && settings.IsLegacyMasterRecipeActive;
            var notice = canvasController.WbProbeSampling
                ? Loc.Text("正在取色…")
                : canvasController.WbProbeNotice ?? (active && CanUseWbProbe ? Loc.Text("点击照片中的中性灰区域取样，按 Esc 退出。") : null);
            WhiteBalanceEditor.Refresh(
                settings,
                WhiteBalanceEditor.IsEnabled && (settings.IsHDREditing || (raster && !rasterMasterRecipe) || (!raster && settings.AsShot != null)),
                isRaster: raster,
                wbProbeAvailable: CanUseWbProbe && previewController.Result != null,
                wbProbeEnabled: active,
                wbProbeNotice: notice);
        }
    }

    private void BeginWbProbe(Point point) => canvasController.BeginWbProbe(point, CanvasHost, RefreshWbProbe);
    private void AcceptWbProbe(RenderWork work, RenderEngine.WbProbeSample? sample, bool current) => canvasController.AcceptWbProbe(work, sample, current, CanvasHost, RefreshWbProbe);
}
