using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed class CanvasProbeCoordinatorTests
{
    private static readonly CanvasProbeMode[] AllColorProbes =
    [
        CanvasProbeMode.HslTarget,
        CanvasProbeMode.CurveTarget,
        CanvasProbeMode.WhiteBalance,
        CanvasProbeMode.PointColor
    ];

    private static void AssertExactlyActive(CanvasProbeCoordinator coordinator, CanvasProbeMode expected)
    {
        Assert.Equal(expected, coordinator.ActiveMode);
        Assert.Equal(expected != CanvasProbeMode.None, coordinator.AnyActive);
        Assert.Equal(expected == CanvasProbeMode.HslTarget, coordinator.IsHslTarget);
        Assert.Equal(expected == CanvasProbeMode.CurveTarget, coordinator.IsCurveTarget);
        Assert.Equal(expected == CanvasProbeMode.WhiteBalance, coordinator.IsWhiteBalance);
        Assert.Equal(expected == CanvasProbeMode.PointColor, coordinator.IsPointColor);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void InitialStateIsNoneAndDoesNotBlockBeforeHold()
    {
        var coordinator = new CanvasProbeCoordinator();
        AssertExactlyActive(coordinator, CanvasProbeMode.None);
        Assert.False(coordinator.BlocksBeforeHold);
        Assert.False(coordinator.ExitsOnInputCancel);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void ActivatingAnyModeExclusivelyDeactivatesPreviousMode()
    {
        var coordinator = new CanvasProbeCoordinator();

        foreach (var first in AllColorProbes)
        {
            foreach (var second in AllColorProbes)
            {
                if (first == second) continue;

                coordinator.CancelAll();

                var enterFirst = coordinator.Activate(first);
                Assert.True(enterFirst.Changed);
                Assert.Equal(CanvasProbeMode.None, enterFirst.PreviousMode);
                Assert.Equal(first, enterFirst.ActiveMode);
                AssertExactlyActive(coordinator, first);

                var repeatFirst = coordinator.Activate(first);
                Assert.False(repeatFirst.Changed);
                Assert.Equal(first, repeatFirst.PreviousMode);
                Assert.Equal(first, repeatFirst.ActiveMode);

                var switchToSecond = coordinator.Activate(second);
                Assert.True(switchToSecond.Changed);
                Assert.Equal(first, switchToSecond.PreviousMode);
                Assert.Equal(second, switchToSecond.ActiveMode);
                AssertExactlyActive(coordinator, second);
            }
        }

        Assert.Throws<ArgumentOutOfRangeException>(() => coordinator.Activate((CanvasProbeMode)99));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void DeactivateOnlyClearsMatchingMode()
    {
        var coordinator = new CanvasProbeCoordinator();
        coordinator.Activate(CanvasProbeMode.CurveTarget);

        var mismatch = coordinator.Deactivate(CanvasProbeMode.HslTarget);
        Assert.False(mismatch.Changed);
        Assert.Equal(CanvasProbeMode.CurveTarget, mismatch.PreviousMode);
        Assert.Equal(CanvasProbeMode.CurveTarget, mismatch.ActiveMode);
        AssertExactlyActive(coordinator, CanvasProbeMode.CurveTarget);

        var none = coordinator.Deactivate(CanvasProbeMode.None);
        Assert.False(none.Changed);

        var matched = coordinator.Deactivate(CanvasProbeMode.CurveTarget);
        Assert.True(matched.Changed);
        Assert.Equal(CanvasProbeMode.CurveTarget, matched.PreviousMode);
        Assert.Equal(CanvasProbeMode.None, matched.ActiveMode);
        AssertExactlyActive(coordinator, CanvasProbeMode.None);

        Assert.Throws<ArgumentOutOfRangeException>(() => coordinator.Deactivate((CanvasProbeMode)99));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void BlocksBeforeHoldCoversAllFourColorProbes()
    {
        var coordinator = new CanvasProbeCoordinator();
        Assert.False(coordinator.BlocksBeforeHold);

        foreach (var mode in AllColorProbes)
        {
            coordinator.Activate(mode);
            Assert.True(coordinator.BlocksBeforeHold);
        }

        coordinator.CancelAll();
        Assert.False(coordinator.BlocksBeforeHold);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void CancelTransientDeactivatesWhiteBalanceAndPointColorButKeepsTargetModes()
    {
        var coordinator = new CanvasProbeCoordinator();

        var idle = coordinator.CancelTransient();
        Assert.False(idle.Changed);
        Assert.Equal(CanvasProbeMode.None, idle.ActiveMode);

        // 窗口失活等瞬时取消必须退出白平衡与点颜色吸管。
        foreach (var eyedropper in new[] { CanvasProbeMode.WhiteBalance, CanvasProbeMode.PointColor })
        {
            coordinator.Activate(eyedropper);
            Assert.True(coordinator.ExitsOnInputCancel);

            var transition = coordinator.CancelTransient();
            Assert.True(transition.Changed);
            Assert.Equal(eyedropper, transition.PreviousMode);
            Assert.Equal(CanvasProbeMode.None, transition.ActiveMode);
            AssertExactlyActive(coordinator, CanvasProbeMode.None);
        }

        // HSL 与曲线目标调整保持模式开启，仅由宿主取消在途拖动/采样。
        foreach (var target in new[] { CanvasProbeMode.HslTarget, CanvasProbeMode.CurveTarget })
        {
            coordinator.Activate(target);
            Assert.False(coordinator.ExitsOnInputCancel);

            var transition = coordinator.CancelTransient();
            Assert.False(transition.Changed);
            Assert.Equal(target, transition.PreviousMode);
            Assert.Equal(target, transition.ActiveMode);
            AssertExactlyActive(coordinator, target);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void CancelAllDeactivatesEveryColorProbe()
    {
        var coordinator = new CanvasProbeCoordinator();

        foreach (var mode in AllColorProbes)
        {
            coordinator.Activate(mode);

            var transition = coordinator.CancelAll();
            Assert.True(transition.Changed);
            Assert.Equal(mode, transition.PreviousMode);
            Assert.Equal(CanvasProbeMode.None, transition.ActiveMode);
            AssertExactlyActive(coordinator, CanvasProbeMode.None);

            var repeat = coordinator.CancelAll();
            Assert.False(repeat.Changed);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void DeactivateForToolPreservesMatchingProbeAndCancelsOthers()
    {
        var coordinator = new CanvasProbeCoordinator();
        var pairs = new[]
        {
            (CanvasProbeMode.HslTarget, EditorAdjustmentTool.Hsl),
            (CanvasProbeMode.CurveTarget, EditorAdjustmentTool.ToneCurve),
            (CanvasProbeMode.WhiteBalance, EditorAdjustmentTool.WhiteBalance),
            (CanvasProbeMode.PointColor, EditorAdjustmentTool.PointColor),
        };

        foreach (var (mode, matchingTool) in pairs)
        {
            Assert.Equal(mode, CanvasProbeCoordinator.ModeForTool(matchingTool));

            coordinator.Activate(mode);

            var kept = coordinator.DeactivateForTool(matchingTool);
            Assert.False(kept.Changed);
            Assert.Equal(mode, kept.ActiveMode);

            var cleared = coordinator.DeactivateForTool(EditorAdjustmentTool.Exposure);
            Assert.True(cleared.Changed);
            Assert.Equal(mode, cleared.PreviousMode);
            Assert.Equal(CanvasProbeMode.None, cleared.ActiveMode);
        }

        Assert.Equal(CanvasProbeMode.None, CanvasProbeCoordinator.ModeForTool(EditorAdjustmentTool.Exposure));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void TryConsumeEscapeConsumesActiveColorProbeAndFallsThroughWhenNone()
    {
        var coordinator = new CanvasProbeCoordinator();

        Assert.False(coordinator.TryConsumeEscape(out var idle));
        Assert.False(idle.Changed);
        Assert.Equal(CanvasProbeMode.None, idle.ActiveMode);

        foreach (var mode in AllColorProbes)
        {
            coordinator.Activate(mode);

            Assert.True(coordinator.TryConsumeEscape(out var transition));
            Assert.True(transition.Changed);
            Assert.Equal(mode, transition.PreviousMode);
            Assert.Equal(CanvasProbeMode.None, transition.ActiveMode);
            AssertExactlyActive(coordinator, CanvasProbeMode.None);

            Assert.False(coordinator.TryConsumeEscape(out var after));
            Assert.False(after.Changed);
        }
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void CrossImageReferenceProbeMappingDistinguishesSnapshotAndExternalImages()
    {
        var controller = new CanvasInteractionController
        {
            SourceNativeSize = (4000, 3000)
        };
        var activeSettings = new Adjustments
        {
            Geometry = new GeometrySettings(CropX: 0.4, CropY: 0.4, CropWidth: 0.2, CropHeight: 0.2)
        };
        var snapshotGeom = new GeometrySettings();

        var insideSource = controller.Inspection.PinAnchor(0.5, 0.5)!.Value;
        var outsideSource = controller.Inspection.PinAnchor(0.05, 0.05)!.Value;

        // Cross-photo external reference maps via active output [0, 1]^2; cropped-out anchor returns null.
        var externalRef = ReferenceSourceKind.ExternalImage("C:\\ref\\external.png");
        var extInside = controller.InspectionReferenceDisplayPoint(
            insideSource, externalRef, null, null, null, activeSettings);
        Assert.NotNull(extInside);
        Assert.InRange(extInside!.Value.X, 0.49, 0.51);
        Assert.InRange(extInside.Value.Y, 0.49, 0.51);

        var extOutside = controller.InspectionReferenceDisplayPoint(
            outsideSource, externalRef, null, null, null, activeSettings);
        Assert.Null(extOutside);

        // Snapshot reference projects through snapshot's own geometrySettings even when cropped out on active.
        var snapRef = ReferenceSourceKind.Snapshot("11111111-1111-4111-8111-111111111111", "Uncropped");
        var snapOutside = controller.InspectionReferenceDisplayPoint(
            outsideSource, snapRef, (4000, 3000), snapshotGeom, null, activeSettings);
        Assert.NotNull(snapOutside);
        Assert.InRange(snapOutside!.Value.X, 0.049, 0.051);
        Assert.InRange(snapOutside.Value.Y, 0.049, 0.051);
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void CrossImageReferenceProbeReadsRgbAndHsbViaNativeInspection()
    {
        var controller = new CanvasInteractionController
        {
            SourceNativeSize = (32, 32)
        };
        var activeBmp = System.Windows.Media.Imaging.BitmapSource.Create(
            8, 8, 96, 96, System.Windows.Media.PixelFormats.Bgra32, null,
            Enumerable.Range(0, 64).SelectMany(_ => new byte[] { 20, 40, 220, 255 }).ToArray(), 32);
        activeBmp.Freeze();
        var refBmp = System.Windows.Media.Imaging.BitmapSource.Create(
            8, 8, 96, 96, System.Windows.Media.PixelFormats.Bgra32, null,
            Enumerable.Range(0, 64).SelectMany(_ => new byte[] { 230, 110, 30, 255 }).ToArray(), 32);
        refBmp.Freeze();

        var activeFrame = new RenderedImage(activeBmp, null, new uint[768], 0, 0, 0f, null, 0, NativeWidth: 8, NativeHeight: 8);
        var refFrame = new RenderedImage(refBmp, null, new uint[768], 0, 0, 0f, null, 0, NativeWidth: 8, NativeHeight: 8);
        var refSource = ReferenceSourceKind.ExternalImage("C:\\ref\\blue.png");
        var settings = new Adjustments();

        controller.UpdateInspectionHover(new System.Windows.Point(0.5, 0.5));
        var actSample = controller.SampleInspectionLive(false, null, activeFrame, settings);
        var refSample = controller.SampleInspectionReferenceLive(refSource, refFrame, null, null, activeFrame, settings);

        Assert.NotNull(actSample);
        Assert.NotNull(refSample);
        Assert.True(actSample!.Value.R > actSample.Value.B);
        Assert.True(refSample!.Value.B > refSample.Value.R);
        Assert.InRange(refSample.Value.HueDeg, 195, 235);
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void SnapshotLiveProbeAndReferenceHoverMapThroughSnapshotAndActiveGeometry()
    {
        var controller = new CanvasInteractionController
        {
            SourceNativeSize = (1000, 1000)
        };
        // Snapshot: uncropped, unrotated 16x16 bitmap with distinct quadrant colors (TL=red, TR=green, BL=blue, BR=yellow)
        // 16x16 guarantees 3x3 inspection patch (radiusPixels=1) stays purely inside each quadrant.
        const int dim = 16;
        var pixels = new byte[dim * dim * 4];
        for (int y = 0; y < dim; y++)
        {
            for (int x = 0; x < dim; x++)
            {
                int i = (y * dim + x) * 4;
                bool right = x >= dim / 2;
                bool bottom = y >= dim / 2;
                (byte b, byte g, byte r) = (bottom, right) switch
                {
                    (false, false) => ((byte)20, (byte)20, (byte)230),   // Red
                    (false, true) => ((byte)30, (byte)220, (byte)30),   // Green
                    (true, false) => ((byte)230, (byte)40, (byte)20),   // Blue
                    (true, true) => ((byte)20, (byte)230, (byte)230),   // Yellow
                };
                pixels[i] = b;
                pixels[i + 1] = g;
                pixels[i + 2] = r;
                pixels[i + 3] = 255;
            }
        }
        var snapBmp = System.Windows.Media.Imaging.BitmapSource.Create(
            dim, dim, 96, 96, System.Windows.Media.PixelFormats.Bgra32, null, pixels, dim * 4);
        snapBmp.Freeze();

        var activeBmp = System.Windows.Media.Imaging.BitmapSource.Create(
            dim, dim, 96, 96, System.Windows.Media.PixelFormats.Bgra32, null, pixels, dim * 4);
        activeBmp.Freeze();

        var activeFrame = new RenderedImage(activeBmp, null, new uint[768], 0, 0, 0f, null, 0, NativeWidth: dim, NativeHeight: dim);
        var refFrame = new RenderedImage(snapBmp, null, new uint[768], 0, 0, 0f, null, 0, NativeWidth: dim, NativeHeight: dim);
        var snapRef = ReferenceSourceKind.Snapshot("22222222-2222-4222-8222-222222222222", "Rotated");

        // Active is cropped to bottom-right quadrant [0.55..0.95, 0.55..0.95] (Yellow in uncropped source).
        // Snapshot is rotated 90 degrees (QuarterTurns=1, full crop).
        var activeSettings = new Adjustments
        {
            Geometry = new GeometrySettings(CropX: 0.55, CropY: 0.55, CropWidth: 0.4, CropHeight: 0.4)
        };
        var snapGeom = new GeometrySettings(QuarterTurns: 1);

        controller.UpdateInspectionHover(new System.Windows.Point(0.1, 0.1));
        var srcPt = GeometryCoordinateMapper.OutputNormToSourceNorm(0.1, 0.1, 1000, 1000, activeSettings.Geometry);
        Assert.NotNull(srcPt);
        var expectedViaCore = GeometryCoordinateMapper.SourceNormToOutputNorm(srcPt!.Value.X, srcPt.Value.Y, 1000, 1000, snapGeom);
        var actualRefLive = controller.InspectionReferenceLiveOutputPoint(
            snapRef, (1000, 1000), snapGeom, activeFrame, activeSettings);

        Assert.NotNull(expectedViaCore);
        Assert.Equal(expectedViaCore, actualRefLive);
        // Active (0.1, 0.1) in crop [0.55..0.95] projects far from raw (0.1, 0.1)
        Assert.True(Math.Abs(actualRefLive!.Value.X - 0.1) > 0.2 && Math.Abs(actualRefLive.Value.Y - 0.1) > 0.2);

        // Verify uncropped-source color at projected coordinate vs raw (0.1, 0.1):
        // Active cropped to [0.65..0.95]^2; hovering (0.25, 0.25) -> source (0.725, 0.725) strictly interior to Yellow BR quadrant.
        var croppedQuadSettings = new Adjustments
        {
            Geometry = new GeometrySettings(CropX: 0.65, CropY: 0.65, CropWidth: 0.3, CropHeight: 0.3)
        };
        var uncroppedSnapGeom = new GeometrySettings();
        controller.UpdateInspectionHover(new System.Windows.Point(0.25, 0.25));
        var projectedSample = controller.SampleInspectionReferenceLive(
            snapRef, refFrame, uncroppedSnapGeom, (1000, 1000), activeFrame, croppedQuadSettings);
        Assert.NotNull(projectedSample);
        Assert.True(projectedSample!.Value.G > 200 && projectedSample.Value.R > 200 && projectedSample.Value.B < 50,
            $"Expected Yellow BR quadrant via projected snapshot coordinate, got R={projectedSample.Value.R} G={projectedSample.Value.G} B={projectedSample.Value.B}");

        // Hovering on reference pane (NeutralCanvas) in snapshot mode maps reference output -> source -> active output.
        var activeWithSubCrop = new Adjustments
        {
            Geometry = new GeometrySettings(CropX: 0.5, CropY: 0.5, CropWidth: 0.5, CropHeight: 0.5)
        };
        Assert.True(controller.UpdateReferenceInspectionHover(
            new System.Windows.Point(0.75, 0.75), snapRef, (1000, 1000), uncroppedSnapGeom, activeFrame, activeWithSubCrop));
        Assert.NotNull(controller.Inspection.LiveOutputPoint);
        Assert.InRange(controller.Inspection.LiveOutputPoint!.Value.X, 0.49, 0.51);
        Assert.InRange(controller.Inspection.LiveOutputPoint.Value.Y, 0.49, 0.51);

        // Hovering a region on snapshot that is cropped out on active sets Active LiveOutputPoint to null while keeping reference crosshair at (0.1, 0.1).
        Assert.True(controller.UpdateReferenceInspectionHover(
            new System.Windows.Point(0.1, 0.1), snapRef, (1000, 1000), uncroppedSnapGeom, activeFrame, activeWithSubCrop));
        Assert.Null(controller.Inspection.LiveOutputPoint);
        var refCross = controller.InspectionReferenceLiveOutputPoint(
            snapRef, (1000, 1000), uncroppedSnapGeom, activeFrame, activeWithSubCrop);
        Assert.NotNull(refCross);
        Assert.InRange(refCross!.Value.X, 0.09, 0.11);
        Assert.InRange(refCross.Value.Y, 0.09, 0.11);
    }
}
