using System.Windows;

namespace RawLab.Windows;

/// <summary>蒙版图层的复制、复制并反转，以及临时“只看这一层”的生命周期与画布专用参数入口。</summary>
public partial class MainWindow
{
    private string? isolatedMaskLayerId;

    internal string? ActiveIsolatedMaskLayerId =>
        !string.IsNullOrEmpty(isolatedMaskLayerId) &&
        !documentController.Closing &&
        documentController.File != null &&
        !documentController.Settings.IsHDREditing &&
        inspectorController.ToolMode == EditorToolMode.LocalMasks &&
        ShowsInspector &&
        workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Editing &&
        !canvasController.Transform.Active &&
        !IsAgentTakeoverLocked &&
        documentController.Settings.LocalMasks.Layers.Any(l => string.Equals(l.Id, isolatedMaskLayerId, StringComparison.Ordinal))
            ? isolatedMaskLayerId
            : null;

    internal bool ResultIsMaskIsolatedForTests => previewController.ResultIsMaskIsolated;
    internal string? AcceptedPhotoPreviewResourcesForTests => workspaceController.AcceptedPhotoPreviewResources;

    internal bool CanDuplicateMaskLayer =>
        !documentController.Closing &&
        documentController.Ready &&
        documentController.File != null &&
        !documentController.Settings.IsHDREditing &&
        !documentController.Exporting &&
        !documentController.Interacting &&
        documentController.EditGesture == null &&
        !ResultCanvas.LocalDragActive &&
        !ResultCanvas.ObjectSelectDragActive &&
        !canvasController.Transform.Active &&
        !IsAgentTakeoverLocked &&
        inspectorController.PendingAllReset == null &&
        documentController.Settings.LocalMasks.Layers.Count < LocalMaskLimits.MaxLayers;

    internal string? DuplicateMaskLayerDisabledReason
    {
        get
        {
            if (CanDuplicateMaskLayer) return null;
            if (documentController.Settings.IsHDREditing) return Loc.Text("HDR 模式暂不支持局部蒙版与污点修复");
            if (documentController.Settings.LocalMasks.Layers.Count >= LocalMaskLimits.MaxLayers)
                return Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。");
            if (IsAgentTakeoverLocked) return Loc.Text("Agent 接管中");
            if (documentController.Exporting) return Loc.Text("正在导出…");
            return null;
        }
    }

    internal bool CanToggleIsolateMaskLayer =>
        !documentController.Closing &&
        documentController.Ready &&
        documentController.File != null &&
        !documentController.Settings.IsHDREditing &&
        inspectorController.ToolMode == EditorToolMode.LocalMasks &&
        ShowsInspector &&
        workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Editing &&
        !documentController.Exporting &&
        !canvasController.Transform.Active &&
        !IsAgentTakeoverLocked &&
        inspectorController.PendingAllReset == null;

    /// <summary>只给主画布预览使用的参数入口；不影响导出、缩略图、快照、外观小图、助手、预设与保存记录。</summary>
    internal Adjustments ResolveCanvasPreviewSettings()
    {
        if (ResolveActiveAssistantPreviewSettings() is { } assistantPreview)
            return assistantPreview;
        return ActiveIsolatedMaskLayerId is { } layerId
            ? documentController.Settings.IsolatingMaskLayer(layerId)
            : documentController.Settings;
    }

    internal LocalMaskLayer? DuplicateMaskLayer(int layerIndex, bool invert)
    {
        if (!CanDuplicateMaskLayer) return null;
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
        {
            if (row.Commit()) continue;
            row.Number.Focus();
            return null;
        }
        ResultCanvas.CancelLocalDrag();
        CloseObjectSelect();

        if (!documentController.Settings.LocalMasks.TryDuplicateLayerAt(
                layerIndex,
                invert,
                Loc.Text("副本"),
                out var duplicated,
                out var failure,
                fallbackName: idx => Loc.Format("图层 {0}", idx + 1)))
        {
            if (failure == LocalMaskDuplicateFailure.StackBudgetExceeded)
                SubjectMask.NotifyStackFull();
            return null;
        }

        // 先把未保存改动存好，让复制图层总是单独一步撤销。
        if (!SaveEdits()) return null;
        subjectMask?.ClearStackFullNotice();
        CancelMaskRangeEyedropper();
        MaskEditor.SelectLayerAndComponentSilently(duplicated!.Index, duplicated.Layer.Components.Count > 0 ? 0 : -1);
        ApplyMaskStackEdit(duplicated.Stack, commit: true);
        return duplicated.Layer;
    }

    internal void ToggleIsolateMaskLayer(string layerId)
    {
        if (!CanToggleIsolateMaskLayer || string.IsNullOrEmpty(layerId)) return;
        if (string.Equals(isolatedMaskLayerId, layerId, StringComparison.Ordinal))
        {
            ExitMaskLayerIsolation(reschedule: true);
            return;
        }
        if (!documentController.Settings.LocalMasks.Layers.Any(l => string.Equals(l.Id, layerId, StringComparison.Ordinal)))
            return;
        CloseObjectSelect();
        isolatedMaskLayerId = layerId;
        previewController.ClearActiveWarmFrame();
        RefreshControls();
        if (documentController.File != null)
            Schedule();
    }

    internal void ExitMaskLayerIsolation(bool reschedule = true)
    {
        if (isolatedMaskLayerId == null) return;
        isolatedMaskLayerId = null;
        previewController.ClearActiveWarmFrame();
        if (!documentController.Closing && documentController.Ready)
            RefreshControls();
        if (reschedule && !documentController.Closing && documentController.Ready &&
            documentController.File != null && !canvasController.Transform.Active)
        {
            Schedule();
        }
    }

    internal void SyncMaskLayerIsolation(bool allowReschedule = true)
    {
        if (isolatedMaskLayerId == null || ActiveIsolatedMaskLayerId != null) return;
        isolatedMaskLayerId = null;
        previewController.ClearActiveWarmFrame();
        if (allowReschedule && !documentController.Closing && documentController.Ready &&
            documentController.File != null && !canvasController.Transform.Active)
        {
            Schedule();
        }
    }
}
