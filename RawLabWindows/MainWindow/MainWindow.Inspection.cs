using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void InitializeInspection()
    {
        bool PointAllowed(PhotoCanvas canvas, Point point) => new FrameworkElement[]
        {
            NeutralLabel, FilmLabel, InfoOverlay, StoreRecoveryBanner, ExternalReloadBanner, HslTargetBanner, InspectionOverlayChip, FocusPointUnavailableChip, InspectionHud
        }.All(element => !element.IsVisible || !new Rect(element.TranslatePoint(new Point(), canvas), element.RenderSize).Contains(point));

        NeutralCanvas.IsNeutralOrReferencePane = true;
        ResultCanvas.InspectionAllowed = p => PointAllowed(ResultCanvas, p);
        NeutralCanvas.InspectionAllowed = p => PointAllowed(NeutralCanvas, p);
        ResultCanvas.InspectionHoverChanged += pt => UpdateInspectionHover(pt);
        NeutralCanvas.InspectionHoverChanged += pt => UpdateReferenceInspectionHover(pt);
        ResultCanvas.InspectionPinRequested += pt => PinInspectionAnchor(pt.X, pt.Y);
        NeutralCanvas.InspectionPinRequested += pt => PinInspectionAnchorFromReference(pt.X, pt.Y);
        RefreshInspection();
    }

    private (int Width, int Height)? EffectiveInspectionSourceSize() =>
        canvasController.EffectiveInspectionSourceSize(previewController.Result, documentController.Settings);

    private void UpdateInspectionHover(Point? normPoint)
    {
        if (canvasController.UpdateInspectionHover(normPoint))
        {
            RefreshInspectionReadoutAndCursor();
            if (normPoint == null) RefreshScopesLiveHoverClearedImmediately();
            if (scopesPreferences.IsPanelExpanded || ShouldComputeToneCurveLociOnly() || normPoint == null)
                RefreshScopesIfNeeded();
        }
    }

    private void UpdateReferenceInspectionHover(Point? normPoint)
    {
        if (canvasController.UpdateReferenceInspectionHover(
                normPoint,
                previewController.ReferenceSource,
                previewController.ReferenceSourceSize,
                previewController.ReferenceGeometrySettings,
                previewController.Result,
                documentController.Settings))
        {
            RefreshInspectionReadoutAndCursor();
            if (canvasController.Inspection.LiveOutputPoint == null) RefreshScopesLiveHoverClearedImmediately();
            if (scopesPreferences.IsPanelExpanded || ShouldComputeToneCurveLociOnly() || canvasController.Inspection.LiveOutputPoint == null)
                RefreshScopesIfNeeded();
        }
    }

    private void PinInspectionAnchor(double outX, double outY)
    {
        if (EffectiveInspectionSourceSize() is not { } srcSize) return;
        var src = GeometryCoordinateMapper.OutputNormToSourceNorm(outX, outY, srcSize.Width, srcSize.Height, documentController.Settings.Geometry);
        if (src is not { } s) return;
        if (canvasController.Inspection.PinAnchor(s.X, s.Y) != null)
        {
            if (!scopesPreferences.IsPanelExpanded || canvasController.Inspection.MonitorEnabled)
                canvasController.InspectionBodyCollapsed = false;
            var hadReference = ReferenceCurrent;
            RefreshInspection();
            if (!hadReference) Schedule();
        }
    }

    private void PinInspectionAnchorFromReference(double refOutX, double refOutY)
    {
        if (previewController.ReferenceSource is { Kind: ReferenceSourceKindType.Snapshot } &&
            (previewController.ReferenceSourceSize ?? EffectiveInspectionSourceSize()) is { } refSize &&
            previewController.ReferenceGeometrySettings is { } refGeom)
        {
            var src = GeometryCoordinateMapper.OutputNormToSourceNorm(refOutX, refOutY, refSize.Width, refSize.Height, refGeom);
            if (src is not { } s) return;
            if (canvasController.Inspection.PinAnchor(s.X, s.Y) != null)
            {
                if (!scopesPreferences.IsPanelExpanded || canvasController.Inspection.MonitorEnabled)
                    canvasController.InspectionBodyCollapsed = false;
                var hadReference = ReferenceCurrent;
                RefreshInspection();
                if (!hadReference) Schedule();
            }
            return;
        }
        PinInspectionAnchor(refOutX, refOutY);
    }

    private (double X, double Y)? InspectionDisplayPoint(InspectionAnchor anchor) =>
        canvasController.InspectionDisplayPoint(anchor, previewController.Result, documentController.Settings);

    private (double X, double Y)? InspectionReferenceDisplayPoint(InspectionAnchor anchor) =>
        canvasController.InspectionReferenceDisplayPoint(
            anchor,
            previewController.ReferenceSource,
            previewController.ReferenceSourceSize,
            previewController.ReferenceGeometrySettings,
            previewController.Result,
            documentController.Settings);

    private InspectionColorSample? SampleInspectionLive(bool showingBefore) =>
        canvasController.SampleInspectionLive(
            showingBefore,
            ReferenceCurrent ? previewController.NeutralResult : null,
            previewController.Result,
            documentController.Settings);

    private InspectionColorSample? SampleInspectionReferenceLive() =>
        canvasController.SampleInspectionReferenceLive(
            previewController.ReferenceSource,
            previewController.ReferenceFrame,
            previewController.ReferenceGeometrySettings,
            previewController.ReferenceSourceSize,
            previewController.Result,
            documentController.Settings);

    private BitmapSource? EnsureInspectionOverlayBitmap(BitmapSource? baseBitmap) =>
        canvasController.EnsureInspectionOverlayBitmap(
            baseBitmap,
            documentController.OpenRevision,
            () => documentController.OpenRevision,
            () => documentController.Closing,
            action => Dispatcher.BeginInvoke(action),
            RefreshViewingFrames);

    private void RefreshInspectionReadoutAndCursor()
    {
        var isReference = previewController.IsReferenceViewActive;
        var showingBefore = !isReference && previewController.View.HoldingBefore && ReferenceCurrent;
        var live = SampleInspectionLive(showingBefore);
        var liveRef = isReference ? SampleInspectionReferenceLive() : null;
        var geometryEditing = canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry;
        var showCrosshair = isReference && canvasController.Inspection.MonitorEnabled && !geometryEditing;
        ResultCanvas.SetInspectionLivePoint(showCrosshair && canvasController.Inspection.LiveOutputPoint is { } actPt
            ? new Point(actPt.X, actPt.Y)
            : null);
        NeutralCanvas.SetInspectionLivePoint(showCrosshair &&
            canvasController.InspectionReferenceLiveOutputPoint(
                previewController.ReferenceSource,
                previewController.ReferenceSourceSize,
                previewController.ReferenceGeometrySettings,
                previewController.Result,
                documentController.Settings) is { } refCrossPt
            ? new Point(refCrossPt.X, refCrossPt.Y)
            : null);
        Histogram.SetLuminanceCursor(live?.Luminance);
        ReferenceHistogram.SetLuminanceCursor(liveRef?.Luminance);

        if (isReference)
        {
            InspectionReferenceReadoutRow.Visibility = Visibility.Visible;
            var refPrefix = Loc.Text("参考");
            if (liveRef is { } rs)
            {
                InspectionReferenceSwatch.Background = new SolidColorBrush(Color.FromRgb(rs.R, rs.G, rs.B));
                InspectionReferenceLiveRgb.Text = $"{refPrefix} RGB {rs.RgbText}";
                InspectionReferenceLiveHsb.Text = $"HSB {rs.HsbText}";
            }
            else
            {
                InspectionReferenceSwatch.Background = Brushes.Transparent;
                InspectionReferenceLiveRgb.Text = $"{refPrefix} RGB -- -- --";
                InspectionReferenceLiveHsb.Text = "HSB --° --% --%";
            }

            var actPrefix = Loc.Text("当前");
            if (live is { } s)
            {
                InspectionSwatch.Background = new SolidColorBrush(Color.FromRgb(s.R, s.G, s.B));
                InspectionLiveRgb.Text = $"{actPrefix} RGB {s.RgbText}";
                InspectionLiveHsb.Text = $"HSB {s.HsbText}";
            }
            else
            {
                InspectionSwatch.Background = Brushes.Transparent;
                InspectionLiveRgb.Text = $"{actPrefix} RGB -- -- --";
                InspectionLiveHsb.Text = "HSB --° --% --%";
            }
        }
        else
        {
            InspectionReferenceReadoutRow.Visibility = Visibility.Collapsed;
            if (live is { } s)
            {
                InspectionSwatch.Background = new SolidColorBrush(Color.FromRgb(s.R, s.G, s.B));
                InspectionLiveRgb.Text = $"RGB {s.RgbText}";
                InspectionLiveHsb.Text = $"HSB {s.HsbText}";
            }
            else
            {
                InspectionSwatch.Background = Brushes.Transparent;
                InspectionLiveRgb.Text = "RGB -- -- --";
                InspectionLiveHsb.Text = "HSB --° --% --%";
            }
        }
    }

    private void RefreshInspection() => RefreshInspection(refreshScopes: true);

    private void RefreshInspection(bool refreshScopes)
    {
        if (!IsLoaded && InspectionHud == null) return;
        var inspection = canvasController.Inspection;
        var hasResult = previewController.Result != null && documentController.File != null;
        var geometryEditing = canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry;

        ResultCanvas.InspectionMonitorEnabled = inspection.MonitorEnabled && hasResult && !geometryEditing;
        NeutralCanvas.InspectionMonitorEnabled = inspection.MonitorEnabled && hasResult && !geometryEditing;
        ResultCanvas.InspectionPinMode = inspection.PinModeEnabled && hasResult && !geometryEditing;
        NeutralCanvas.InspectionPinMode = inspection.PinModeEnabled && hasResult && !geometryEditing;
        ResultCanvas.InspectionOverlayActive = inspection.Overlay.IsActive() && hasResult && !geometryEditing;
        NeutralCanvas.InspectionOverlayActive = inspection.Overlay.IsActive() && hasResult && !geometryEditing;

        var markers = new List<(int Index, double X, double Y, bool Selected)>();
        var refMarkers = new List<(int Index, double X, double Y, bool Selected)>();
        var isReference = previewController.IsReferenceViewActive;
        for (var i = 0; i < inspection.Anchors.Count; i++)
        {
            var anchor = inspection.Anchors[i];
            var selected = inspection.SelectedAnchorId == anchor.Id;
            if (InspectionDisplayPoint(anchor) is { } pt)
                markers.Add((i + 1, pt.X, pt.Y, selected));
            if (isReference && InspectionReferenceDisplayPoint(anchor) is { } rpt)
                refMarkers.Add((i + 1, rpt.X, rpt.Y, selected));
        }
        ResultCanvas.SetInspectionMarkers(markers);
        NeutralCanvas.SetInspectionMarkers(refMarkers);

        var overlay = inspection.Overlay;
        InspectionMonitorMenu.IsEnabled = hasResult && !geometryEditing;
        InspectionFocusPointMenu.IsEnabled = hasResult && !geometryEditing;
        InspectionOverlayMenu.IsEnabled = hasResult && !geometryEditing;
        ToolbarInspectionMonitor.IsEnabled = hasResult && !geometryEditing;
        InspectionMonitorMenu.IsChecked = inspection.MonitorEnabled;
        ToolbarInspectionMonitor.IsChecked = inspection.MonitorEnabled;
        InspectionFocusPointMenu.IsChecked = inspection.FocusPointOverlayEnabled;
        ToolbarInspectionFocusPoint.IsChecked = inspection.FocusPointOverlayEnabled;
        ToolbarInspectionPin.IsChecked = inspection.PinModeEnabled;
        ToolbarInspectionPin.IsEnabled = hasResult && !geometryEditing && (inspection.CanPinMore || inspection.PinModeEnabled);
        ToolbarInspectionClear.IsEnabled = inspection.Anchors.Count > 0;
        InspectionPinModeButton.IsChecked = inspection.PinModeEnabled;
        InspectionPinModeButton.IsEnabled = hasResult && !geometryEditing && (inspection.CanPinMore || inspection.PinModeEnabled);
        InspectionClearAnchorsButton.Visibility = inspection.Anchors.Count > 0 ? Visibility.Visible : Visibility.Collapsed;

        MenuOverlayNone.IsChecked = ToolbarOverlayNone.IsChecked = overlay == InspectionOverlayMode.None;
        MenuOverlaySketch.IsChecked = ToolbarOverlaySketch.IsChecked = overlay == InspectionOverlayMode.SketchLuminance;
        MenuOverlayWarmCool.IsChecked = ToolbarOverlayWarmCool.IsChecked = overlay == InspectionOverlayMode.WarmCoolBW;
        MenuOverlayHeatmap.IsChecked = ToolbarOverlayHeatmap.IsChecked = overlay == InspectionOverlayMode.OversaturationHeatmap;
        MenuOverlaySkin.IsChecked = ToolbarOverlaySkin.IsChecked = overlay == InspectionOverlayMode.SkinHueAmplification;
        MenuOverlayGray50.IsChecked = ToolbarOverlayGray50.IsChecked = overlay == InspectionOverlayMode.NeutralGray50;
        InspectionGray50Button.IsEnabled = hasResult && !geometryEditing;
        InspectionOverlayButton.IsEnabled = hasResult && !geometryEditing;
        InspectionGray50Button.Tag = overlay == InspectionOverlayMode.NeutralGray50 ? "selected" : null;
        InspectionOverlayButton.Tag = inspection.MonitorEnabled || inspection.PinModeEnabled || overlay.IsActive() || inspection.FocusPointOverlayEnabled ? "selected" : null;

        if (hasResult && !geometryEditing && overlay.IsActive())
        {
            InspectionOverlayChip.Visibility = Visibility.Visible;
            InspectionOverlayLabel.Text = CanvasInteractionController.OverlayModeTitle(overlay);
        }
        else
        {
            InspectionOverlayChip.Visibility = Visibility.Collapsed;
        }

        var hideFocusPointForPane = !hasResult || geometryEditing || overlay.IsActive() ||
            previewController.View.HoldingBefore || ResultCanvas.ComparisonEnabled;
        var focusProjection = hideFocusPointForPane
            ? null
            : canvasController.ActiveFocusPointProjection(
                documentController.File,
                documentController.OpenRevision,
                previewController.Result,
                documentController.Settings,
                previewController.Engine);
        ResultCanvas.SetFocusPointProjection(focusProjection);
        NeutralCanvas.SetFocusPointProjection(null);

        var unavailableStatus = !hasResult || geometryEditing || overlay.IsActive() || previewController.View.HoldingBefore
            ? null
            : canvasController.FocusPointUnavailableStatus(
                documentController.File,
                documentController.OpenRevision,
                previewController.Result,
                documentController.Settings,
                previewController.Engine);
        if (unavailableStatus is { } fpStatus)
        {
            FocusPointUnavailableLabel.Text = Loc.Text(fpStatus.UnavailableReasonKey() ?? "对焦点不可用");
            FocusPointUnavailableChip.Margin = InspectionOverlayChip.Visibility == Visibility.Visible
                ? new Thickness(0, 6, 0, 0)
                : new Thickness(0);
            FocusPointUnavailableChip.Visibility = Visibility.Visible;
        }
        else
        {
            FocusPointUnavailableChip.Visibility = Visibility.Collapsed;
            FocusPointUnavailableLabel.Text = "";
        }

        InspectionAnchorsPanel.Children.Clear();
        var reference = isReference ? previewController.ReferenceFrame : (ReferenceCurrent ? previewController.NeutralResult : null);
        for (var i = 0; i < inspection.Anchors.Count; i++)
        {
            var anchor = inspection.Anchors[i];
            var isSelected = inspection.SelectedAnchorId == anchor.Id;
            var pt = InspectionDisplayPoint(anchor);
            var refPt = isReference ? InspectionReferenceDisplayPoint(anchor) : pt;
            var before = refPt is { } bp && reference?.Image is { } bi ? InspectionOverlayRenderer.SampleBitmap(bi, bp.X, bp.Y) : null;
            var after = pt is { } ap && previewController.Result?.Image is { } ai ? InspectionOverlayRenderer.SampleBitmap(ai, ap.X, ap.Y) : null;

            var card = new Border
            {
                CornerRadius = new CornerRadius(4),
                Padding = new Thickness(6, 4, 6, 4),
                Margin = new Thickness(0, 3, 0, 0),
                BorderThickness = new Thickness(1),
            };
            if (isSelected)
            {
                card.SetResourceReference(Border.BackgroundProperty, "SelectedSurface");
                card.SetResourceReference(Border.BorderBrushProperty, "Accent");
            }
            else
            {
                card.Background = Brushes.Transparent;
                card.BorderBrush = Brushes.Transparent;
            }

            var row = new DockPanel();
            var remove = new Button
            {
                Content = "×",
                Padding = new Thickness(5, 0, 5, 0),
                MinHeight = 22,
                ToolTip = Loc.Text("移除"),
                Margin = new Thickness(6, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
                Tag = anchor.Id,
            };
            remove.SetResourceReference(FrameworkElement.StyleProperty, "QuietButton");
            remove.Click += (_, _) =>
            {
                inspection.RemoveAnchor(anchor.Id);
                RefreshInspection();
            };
            DockPanel.SetDock(remove, Dock.Right);
            row.Children.Add(remove);

            var beforeText = before is { } bs ? $"{bs.RgbText} · {bs.HsbText}" : "--";
            var afterText = after is { } asmp ? $"{asmp.RgbText} · {asmp.HsbText}" : "--";
            var textStack = new StackPanel
            {
                Background = Brushes.Transparent,
                Cursor = Cursors.Hand,
                VerticalAlignment = VerticalAlignment.Center,
            };
            var beforeLine = new TextBlock
            {
                Text = isReference ? $"#{i + 1} {Loc.Text("参考")} {beforeText}" : $"#{i + 1} {Loc.Text("调整前")} {beforeText}",
                TextTrimming = TextTrimming.CharacterEllipsis,
            };
            beforeLine.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            beforeLine.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            Typography.SetNumeralAlignment(beforeLine, FontNumeralAlignment.Tabular);

            var afterLine = new TextBlock
            {
                Text = isReference ? $"   {Loc.Text("当前")} {afterText}" : $"   {Loc.Text("调整后")} {afterText}",
                TextTrimming = TextTrimming.CharacterEllipsis,
                Margin = new Thickness(0, 1, 0, 0),
            };
            afterLine.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            afterLine.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
            Typography.SetNumeralAlignment(afterLine, FontNumeralAlignment.Tabular);

            textStack.Children.Add(beforeLine);
            textStack.Children.Add(afterLine);
            textStack.MouseLeftButtonDown += (_, _) =>
            {
                inspection.SelectedAnchorId = anchor.Id;
                RefreshInspection(refreshScopes: false);
            };
            row.Children.Add(textStack);
            card.Child = row;
            InspectionAnchorsPanel.Children.Add(card);
        }

        RefreshInspectionReadoutAndCursor();

        var docked = ShowsInspector;
        if (inspection.Anchors.Count == 0)
            canvasController.InspectionBodyCollapsed = false;
        var bodyVisible = !canvasController.InspectionBodyCollapsed && (inspection.MonitorEnabled || inspection.Anchors.Count > 0);
        if (docked && !ReferenceEquals(InspectionContent.Parent, InspectionInlineHost))
        {
            if (InspectionHud.Child == InspectionContent) InspectionHud.Child = null;
            InspectionInlineHost.Children.Add(InspectionContent);
        }
        else if (!docked && !ReferenceEquals(InspectionContent.Parent, InspectionHud))
        {
            if (InspectionContent.Parent == InspectionInlineHost) InspectionInlineHost.Children.Remove(InspectionContent);
            InspectionHud.Child = InspectionContent;
        }

        InspectionSurface.Visibility = docked && hasResult && !geometryEditing ? Visibility.Visible : Visibility.Collapsed;
        InspectionInlineHost.Visibility = bodyVisible ? Visibility.Visible : Visibility.Collapsed;
        InspectionFloatingTitle.Visibility = docked ? Visibility.Collapsed : Visibility.Visible;
        InspectionChevron.RenderTransform = bodyVisible ? Transform.Identity : new RotateTransform(-90);
        InspectionInlineButton.ToolTip = Loc.Text(bodyVisible ? "收起取样监视" : "展开取样监视");
        InspectionAnchorCountBadge.Text = inspection.Anchors.Count > 0
            ? $"{inspection.Anchors.Count.ToString(CultureInfo.InvariantCulture)}/{InspectionAnchor.MaxCount.ToString(CultureInfo.InvariantCulture)}"
            : "";

        InspectionHud.Margin = (previewController.Compare || previewController.View.HoldingBefore) ? new Thickness(14, 14, 14, 48) : new Thickness(14);
        InspectionHud.Visibility = !docked && hasResult && !geometryEditing && bodyVisible ? Visibility.Visible : Visibility.Collapsed;
        RefreshHDRPresentation();
        SyncScopesSelectionAndPresentation();
        if (refreshScopes) RefreshScopesIfNeeded();
    }

    private void InspectionMonitorClicked(object sender, RoutedEventArgs e)
    {
        var inspection = canvasController.Inspection;
        if (ReferenceEquals(sender, InspectionInlineButton))
        {
            var expanded = !canvasController.InspectionBodyCollapsed && (inspection.MonitorEnabled || inspection.Anchors.Count > 0);
            if (expanded)
            {
                inspection.MonitorEnabled = false;
                inspection.PinModeEnabled = false;
                canvasController.InspectionBodyCollapsed = true;
            }
            else
            {
                canvasController.InspectionBodyCollapsed = false;
                inspection.MonitorEnabled = true;
            }
        }
        else
        {
            inspection.MonitorEnabled = !inspection.MonitorEnabled;
            if (inspection.MonitorEnabled)
            {
                canvasController.InspectionBodyCollapsed = false;
            }
            else
            {
                inspection.PinModeEnabled = false;
                if (inspection.Anchors.Count > 0)
                    canvasController.InspectionBodyCollapsed = true;
            }
        }
        var hadReference = ReferenceCurrent;
        RefreshInspection();
        if (inspection.MonitorEnabled && !hadReference) Schedule();
    }

    private void InspectionPinModeClicked(object sender, RoutedEventArgs e)
    {
        canvasController.InspectionBodyCollapsed = false;
        canvasController.Inspection.MonitorEnabled = true;
        canvasController.Inspection.PinModeEnabled = !canvasController.Inspection.PinModeEnabled;
        if (canvasController.Inspection.PinModeEnabled)
        {
            CloseObjectSelect();
            CancelAllCanvasProbes();
        }
        RefreshInspection();
    }

    private void InspectionClearAnchorsClicked(object sender, RoutedEventArgs e)
    {
        canvasController.InspectionBodyCollapsed = false;
        canvasController.Inspection.ClearAnchors();
        RefreshInspection();
    }

    private void InspectionMenuButtonClicked(object sender, RoutedEventArgs e) =>
        ZoomClicked(InspectionOverlayButton, e);

    private void InspectionOverlayItemClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.Result == null || (canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry)) return;
        if (sender is MenuItem { Tag: string tag } && Enum.TryParse<InspectionOverlayMode>(tag, out var mode))
        {
            canvasController.Inspection.SelectOverlay(mode);
            RefreshViewingFrames();
        }
    }

    private void ToggleGray50Clicked(object sender, RoutedEventArgs e)
    {
        if (previewController.Result == null || (canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry)) return;
        canvasController.Inspection.ToggleNeutralGray50();
        RefreshViewingFrames();
    }

    private void InspectionOverlayClearClicked(object sender, RoutedEventArgs e)
    {
        if (canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry) return;
        canvasController.Inspection.SelectOverlay(InspectionOverlayMode.None);
        RefreshViewingFrames();
    }

    private void RequestFocusPointInspection()
    {
        canvasController.RequestFocusPointInspection(
            documentController.File,
            documentController.OpenRevision,
            () => documentController.File,
            () => documentController.OpenRevision,
            () => documentController.Closing,
            action => Dispatcher.BeginInvoke(action),
            RefreshInspection);
    }

    private void InspectionFocusPointClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.Result == null || (canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry))
        {
            RefreshInspection();
            return;
        }
        var next = !canvasController.Inspection.FocusPointOverlayEnabled;
        canvasController.Inspection.FocusPointOverlayEnabled = next;
        if (next)
            RequestFocusPointInspection();
        RefreshInspection();
    }
}
