using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class PreviewRenderCoordinator
{
    private (BitmapSource Source, BitmapSource Mask, CaptureSharpeningSettings Settings, bool IsHdr)? captureSharpeningMaskOverlay;
    private bool captureSharpeningMaskPreviewActive;
    private int captureSharpeningMaskInFlight;
    private long captureSharpeningMaskRequestEpoch;
    private CaptureSharpeningSettings captureSharpeningMaskTarget = CaptureSharpeningSettings.Default;
    private bool captureSharpeningMaskTargetHdr;

    internal (BitmapSource Source, BitmapSource Mask, CaptureSharpeningSettings Settings, bool IsHdr)? CaptureSharpeningMaskOverlay
    {
        get => captureSharpeningMaskOverlay;
        set => captureSharpeningMaskOverlay = value;
    }

    internal bool CaptureSharpeningMaskPreviewActive
    {
        get => captureSharpeningMaskPreviewActive;
        set => captureSharpeningMaskPreviewActive = value;
    }

    internal int CaptureSharpeningMaskInFlight
    {
        get => captureSharpeningMaskInFlight;
        set => captureSharpeningMaskInFlight = value;
    }

    internal bool CaptureSharpeningMaskPending => captureSharpeningMaskInFlight > 0;

    internal long CaptureSharpeningMaskRequestEpoch
    {
        get => captureSharpeningMaskRequestEpoch;
        set => captureSharpeningMaskRequestEpoch = value;
    }

    internal void SetCaptureSharpeningMaskTarget(CaptureSharpeningSettings settings, bool isHdr)
    {
        captureSharpeningMaskTarget = settings;
        captureSharpeningMaskTargetHdr = isHdr;
    }

    internal bool ClearCaptureSharpeningMaskPreviewState()
    {
        var wasActive = captureSharpeningMaskPreviewActive || captureSharpeningMaskOverlay != null;
        captureSharpeningMaskPreviewActive = false;
        ++captureSharpeningMaskRequestEpoch;
        captureSharpeningMaskOverlay = null;
        return wasActive;
    }

    private BitmapSource? ResolveCaptureSharpeningMaskImage(BitmapSource? currentSource, out bool needRefresh)
    {
        if (captureSharpeningMaskOverlay is { } entry && !ReferenceEquals(entry.Source, currentSource))
            captureSharpeningMaskOverlay = null;

        var maskImage = captureSharpeningMaskPreviewActive ? captureSharpeningMaskOverlay?.Mask : null;
        needRefresh = captureSharpeningMaskPreviewActive &&
            !CaptureSharpeningMaskPending &&
            currentSource != null &&
            (captureSharpeningMaskOverlay is not { } current ||
             !ReferenceEquals(current.Source, currentSource) ||
             current.Settings != captureSharpeningMaskTarget ||
             current.IsHdr != captureSharpeningMaskTargetHdr);
        return maskImage;
    }
}
