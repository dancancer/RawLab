using System;
using System.Collections.Generic;
using System.Windows;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private readonly ScopesCoordinator scopesCoordinator = new();
    private ScopeCardPreferences scopesPreferences = new();
    private ScopesSnapshot? scopesSnapshot;
    private ScopesRenderedImages? scopesImages;
    private IReadOnlyList<ToneCurveScopeLocus> toneCurveScopeLoci = [];
    private bool lastToneCurveExpandedForScopes;
    private ToneCurveSettings? lastToneCurveSettingsForScopes;

    internal bool ScopesNeedsReference =>
        previewController.Result != null &&
        documentController.File != null &&
        !IsGeometryTransformEditing &&
        (scopesPreferences.IsPanelExpanded || ShouldComputeToneCurveLociOnly()) &&
        scopesPreferences.ComparisonSide == ScopeComparisonSide.Before;

    private bool IsGeometryTransformEditing =>
        canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry;

    private void InitializeScopes()
    {
        scopesPreferences = workspaceController.ScopesPreferenceStore.Read();
        if (ScopesPanelHost == null)
        {
            return;
        }

        ScopesPanelHost.ToggleExpandedRequested += () => SetScopesPanelExpanded(!scopesPreferences.IsPanelExpanded);
        ScopesPanelHost.ComparisonSideChanged += SetScopesComparisonSide;
        ScopesPanelHost.PinModeToggled += () => InspectionPinModeClicked(this, new RoutedEventArgs());
        ScopesPanelHost.AnchorSelected += SelectInspectionAnchorFromScopes;
        ScopesPanelHost.AnchorRemoved += RemoveInspectionAnchorFromScopes;
        ScopesPanelHost.ClearAnchorsRequested += () => InspectionClearAnchorsClicked(this, new RoutedEventArgs());
        ScopesPanelHost.CardCollapseToggled += ToggleScopeCardCollapsed;
        ScopesPanelHost.CardMoveRequested += MoveScopeCard;

        ResultCanvas.InspectionAnchorTapped += HandleInspectionAnchorCanvasTap;
        NeutralCanvas.InspectionAnchorTapped += HandleInspectionAnchorCanvasTap;

        if (AdjustmentPanel != null)
        {
            AdjustmentPanel.SizeChanged += (_, _) => UpdateScopesMaxBodyHeight();
            UpdateScopesMaxBodyHeight();
        }
        RefreshScopesPresentation();
    }

    private void UpdateScopesMaxBodyHeight()
    {
        if (DiagnosticsScroller == null || AdjustmentPanel == null)
        {
            return;
        }
        var height = AdjustmentPanel.ActualHeight;
        if (height <= 0)
        {
            height = ActualHeight > 96 ? ActualHeight - 96 : 824;
        }
        if (scopesPreferences.IsPanelExpanded)
        {
            DiagnosticsScroller.MaxHeight = Math.Clamp(height - 215, 320, 620);
        }
        else
        {
            DiagnosticsScroller.MaxHeight = Math.Clamp(height * 0.45, 180, 400);
        }
    }

    private void SetScopesPanelExpanded(bool expanded)
    {
        if (scopesPreferences.IsPanelExpanded == expanded)
        {
            return;
        }
        scopesPreferences = scopesPreferences.WithPanelExpanded(expanded);
        SaveScopesPreferences();
        UpdateScopesMaxBodyHeight();
        var hadReference = ReferenceCurrent;
        RefreshScopesPresentation();
        RefreshScopesIfNeeded();
        if (ScopesNeedsReference && !hadReference)
        {
            Schedule();
        }
    }

    private void SetScopesComparisonSide(ScopeComparisonSide side)
    {
        if (scopesPreferences.ComparisonSide == side)
        {
            return;
        }
        scopesPreferences = scopesPreferences.WithComparisonSide(side);
        SaveScopesPreferences();
        var hadReference = ReferenceCurrent;
        RefreshScopesPresentation();
        RefreshScopesIfNeeded();
        if (ScopesNeedsReference && !hadReference)
        {
            Schedule();
        }
    }

    private void ToggleScopeCardCollapsed(ScopeCardKind kind)
    {
        scopesPreferences = scopesPreferences.ToggleCardCollapsed(kind);
        SaveScopesPreferences();
        RefreshScopesPresentation();
        RefreshScopesIfNeeded();
    }

    private void MoveScopeCard(ScopeCardKind kind, int offset)
    {
        var next = scopesPreferences.MoveCard(kind, offset);
        if (next == scopesPreferences)
        {
            return;
        }
        scopesPreferences = next;
        SaveScopesPreferences();
        RefreshScopesPresentation();
    }

    private void SaveScopesPreferences()
    {
        try
        {
            workspaceController.ScopesPreferenceStore.Save(scopesPreferences);
        }
        catch (Exception ex) when (ex is System.IO.IOException or UnauthorizedAccessException)
        {
        }
    }

    private void SelectInspectionAnchorFromScopes(Guid anchorId)
    {
        var inspection = canvasController.Inspection;
        inspection.SelectedAnchorId = inspection.SelectedAnchorId == anchorId ? null : anchorId;
        RefreshInspection(refreshScopes: false);
    }

    private void RemoveInspectionAnchorFromScopes(Guid anchorId)
    {
        canvasController.Inspection.RemoveAnchor(anchorId);
        RefreshInspection();
    }

    private void HandleInspectionAnchorCanvasTap(int indexOneBased, bool altPressed)
    {
        var inspection = canvasController.Inspection;
        var index = indexOneBased - 1;
        if (index < 0 || index >= inspection.Anchors.Count)
        {
            return;
        }
        var anchor = inspection.Anchors[index];
        var removed = false;
        if (altPressed || (inspection.SelectedAnchorId == anchor.Id && inspection.PinModeEnabled))
        {
            inspection.RemoveAnchor(anchor.Id);
            removed = true;
        }
        else
        {
            inspection.SelectedAnchorId = anchor.Id;
        }
        RefreshInspection(refreshScopes: removed);
    }

    private bool ShouldComputeToneCurveLociOnly()
    {
        if (scopesPreferences.IsPanelExpanded)
        {
            return false;
        }
        if (documentController.File == null || previewController.Result == null || IsGeometryTransformEditing)
        {
            return false;
        }
        if (!inspectorController.IsToolExpanded(EditorAdjustmentTool.ToneCurve))
        {
            return false;
        }
        return canvasController.Inspection.Anchors.Count > 0 || canvasController.Inspection.LiveOutputPoint != null;
    }

    private void ClearScopesCache()
    {
        scopesCoordinator.CancelAll(purgeCaches: true);
        scopesSnapshot = null;
        scopesImages = null;
        toneCurveScopeLoci = [];
        CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
        RefreshScopesPresentation();
    }

    private void RefreshScopesLiveHoverClearedImmediately()
    {
        if (canvasController.Inspection.LiveOutputPoint != null)
        {
            return;
        }
        if (scopesSnapshot != null && scopesSnapshot.LiveProbe != null)
        {
            scopesSnapshot = scopesSnapshot with { LiveProbe = null };
        }
        RebuildToneCurveScopeLoci();
        CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
        RefreshScopesPresentation();
    }

    private void SyncScopesWithToneCurveState(bool curveExpanded)
    {
        var currentCurve = documentController.Settings.EditingCurve;
        var expandedChanged = curveExpanded != lastToneCurveExpandedForScopes;
        var curveChanged = curveExpanded && !Equals(lastToneCurveSettingsForScopes, currentCurve);
        lastToneCurveExpandedForScopes = curveExpanded;
        lastToneCurveSettingsForScopes = curveExpanded ? currentCurve : null;

        CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
        if (expandedChanged || (curveChanged && ShouldComputeToneCurveLociOnly()))
        {
            RefreshScopesIfNeeded();
        }
    }

    private void RefreshScopesIfNeeded()
    {
        var hasPhoto = documentController.File != null && previewController.Result != null;
        var geometryEditing = IsGeometryTransformEditing;
        if (!hasPhoto || geometryEditing)
        {
            scopesCoordinator.CancelAll(purgeCaches: !hasPhoto);
            scopesSnapshot = null;
            scopesImages = null;
            toneCurveScopeLoci = [];
            CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
            RefreshScopesPresentation();
            return;
        }

        var needFull = scopesPreferences.IsPanelExpanded;
        var needCurveOnly = ShouldComputeToneCurveLociOnly();
        if (!needFull && !needCurveOnly)
        {
            scopesCoordinator.CancelAll(purgeCaches: false);
            scopesSnapshot = null;
            scopesImages = null;
            toneCurveScopeLoci = [];
            CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
            RefreshScopesPresentation();
            return;
        }

        var activeSide = scopesPreferences.ComparisonSide;
        RenderedImage? activeFrame;
        if (activeSide == ScopeComparisonSide.Before)
        {
            if (!ReferenceCurrent || previewController.NeutralResult == null)
            {
                scopesCoordinator.CancelAll(purgeCaches: false);
                scopesSnapshot = null;
                scopesImages = null;
                toneCurveScopeLoci = [];
                CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
                RefreshScopesPresentation();
                return;
            }
            activeFrame = previewController.NeutralResult;
        }
        else
        {
            activeFrame = previewController.Result;
        }

        if (activeFrame == null)
        {
            scopesCoordinator.CancelAll(purgeCaches: false);
            scopesSnapshot = null;
            scopesImages = null;
            toneCurveScopeLoci = [];
            CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
            RefreshScopesPresentation();
            return;
        }

        var inspection = canvasController.Inspection;
        var anchorQueries = new List<ScopeProbeQuery>(inspection.Anchors.Count);
        foreach (var anchor in inspection.Anchors)
        {
            if (InspectionDisplayPoint(anchor) is { } pt &&
                double.IsFinite(pt.X) && double.IsFinite(pt.Y) &&
                pt.X is >= 0.0 and <= 1.0 && pt.Y is >= 0.0 and <= 1.0)
            {
                anchorQueries.Add(ScopeProbeQuery.FromInspection(pt.X, pt.Y, radiusPx: 1));
            }
            else
            {
                anchorQueries.Add(new ScopeProbeQuery(0.5, 0.5, RadiusPx: 1, Active: false));
            }
        }

        ScopeProbeQuery? liveQuery = null;
        if (inspection.LiveOutputPoint is { } livePt &&
            double.IsFinite(livePt.X) && double.IsFinite(livePt.Y) &&
            livePt.X is >= 0.0 and <= 1.0 && livePt.Y is >= 0.0 and <= 1.0)
        {
            liveQuery = ScopeProbeQuery.FromInspection(livePt.X, livePt.Y, radiusPx: 1);
        }

        var options = new ScopesComputeOptions
        {
            IncludeLumaWaveform = needFull && !scopesPreferences.CollapsedCards.Contains(ScopeCardKind.LumaWaveform),
            IncludeWaveformStats = needFull && !scopesPreferences.CollapsedCards.Contains(ScopeCardKind.LumaWaveform),
            IncludeRgbParade = needFull && !scopesPreferences.CollapsedCards.Contains(ScopeCardKind.RgbParade),
            IncludeVectorscope = needFull && !scopesPreferences.CollapsedCards.Contains(ScopeCardKind.Vectorscope),
            WaveformCols = 256,
            WaveformRows = 128,
            ParadeCols = 160,
            ParadeRows = 128,
            VectorscopeSize = 192,
            SampleStride = 0,
            ToneCurveSampleMode = Native.ScopeToneCurveSampleMode.IsOutput,
            ToneCurve = activeSide == ScopeComparisonSide.After ? documentController.Settings.EditingCurve : null,
            Anchors = anchorQueries,
            LiveProbe = liveQuery,
        };

        var expectedRevision = documentController.OpenRevision;
        var frame = activeFrame;
        scopesCoordinator.Schedule(
            frame,
            () =>
            {
                try
                {
                    if (frame.DisplayResource is DxgiDisplayResource dxgi)
                    {
                        if (!dxgi.TryRetainDisplay())
                            return null;
                        try
                        {
                            return frame.Image;
                        }
                        finally
                        {
                            dxgi.ReleaseDisplay();
                        }
                    }
                    return frame.Image;
                }
                catch
                {
                    return null;
                }
            },
            options,
            result =>
            {
                if (documentController.Closing ||
                    documentController.OpenRevision != expectedRevision ||
                    documentController.File == null ||
                    IsGeometryTransformEditing)
                {
                    return;
                }
                if (!scopesPreferences.IsPanelExpanded && !ShouldComputeToneCurveLociOnly())
                {
                    return;
                }
                scopesSnapshot = result.Snapshot;
                scopesImages = result.Images;
                if (canvasController.Inspection.LiveOutputPoint == null && scopesSnapshot.LiveProbe != null)
                {
                    scopesSnapshot = scopesSnapshot with { LiveProbe = null };
                }
                RebuildToneCurveScopeLoci();
                CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
                RefreshScopesPresentation();
            },
            callbackDispatcher: Dispatcher);
    }

    private void RebuildToneCurveScopeLoci()
    {
        if (IsGeometryTransformEditing || scopesSnapshot == null)
        {
            toneCurveScopeLoci = [];
            return;
        }
        var inspection = canvasController.Inspection;
        var loci = new List<ToneCurveScopeLocus>(inspection.Anchors.Count + 1);
        for (var i = 0; i < inspection.Anchors.Count; i++)
        {
            if (i >= scopesSnapshot.Anchors.Count)
            {
                break;
            }
            if (scopesSnapshot.Anchors[i] is not { } probe)
            {
                continue;
            }
            var anchor = inspection.Anchors[i];
            loci.Add(new ToneCurveScopeLocus(
                $"anchor-{anchor.Id:D}",
                IsLive: false,
                IsSelected: inspection.SelectedAnchorId == anchor.Id,
                AnchorNumber: i + 1,
                Probe: probe));
        }
        if (inspection.LiveOutputPoint != null && scopesSnapshot.LiveProbe is { } live)
        {
            loci.Add(new ToneCurveScopeLocus(
                "live",
                IsLive: true,
                IsSelected: false,
                AnchorNumber: null,
                Probe: live));
        }
        toneCurveScopeLoci = loci;
    }

    private void SyncScopesSelectionAndPresentation()
    {
        RebuildToneCurveScopeLoci();
        CurveEditor?.SetScopeLoci(toneCurveScopeLoci);
        RefreshScopesPresentation();
    }

    private void RefreshScopesPresentation()
    {
        if (ScopesPanelHost == null)
        {
            return;
        }
        var hasPhoto = documentController.File != null && previewController.Result != null;
        var geometryEditing = IsGeometryTransformEditing;
        var inspection = canvasController.Inspection;

        var anchorDisplay = new List<ScopeAnchorDisplayInfo>(inspection.Anchors.Count);
        for (var i = 0; i < inspection.Anchors.Count; i++)
        {
            var anchor = inspection.Anchors[i];
            var probe = scopesSnapshot != null && i < scopesSnapshot.Anchors.Count
                ? scopesSnapshot.Anchors[i]
                : null;
            anchorDisplay.Add(new ScopeAnchorDisplayInfo(
                anchor.Id,
                i + 1,
                probe?.R ?? 0f,
                probe?.G ?? 0f,
                probe?.B ?? 0f,
                probe?.Luma ?? 0f,
                inspection.SelectedAnchorId == anchor.Id));
        }

        var liveProbe = inspection.LiveOutputPoint != null ? scopesSnapshot?.LiveProbe : null;
        UpdateScopesMaxBodyHeight();
        ScopesPanelHost.SetState(
            scopesPreferences,
            hasPhoto,
            geometryEditing,
            nextCanSelectBefore: hasPhoto && !geometryEditing,
            pinModeActive: inspection.PinModeEnabled,
            anchorDisplay,
            liveProbe,
            toneCurveScopeLoci,
            scopesSnapshot,
            scopesImages);
        RefreshAssistantPanel();
    }
}
