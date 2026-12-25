using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed record RenderedImage(
    BitmapSource? Image,
    BitmapSource? Clipping,
    uint[] Histogram,
    double Shadows,
    double Highlights,
    float Baseline,
    (double Temperature, double Tint)? WhiteBalance,
    int Backend,
    LensInfo? Lens = null,
    int NativeWidth = 0,
    int NativeHeight = 0,
    HDRRenderedPair? HDR = null,
    Native.GpuFallbackReason FallbackReason = Native.GpuFallbackReason.None,
    string? GpuError = null,
    bool SupportsRawDetail = false,
    CaptureSharpeningReport? CaptureSharpeningReport = null,
    string? X3fNotice = null)
{
    private Func<BitmapSource>? lazyImageFactory;
    private BitmapSource? materializedImage = Image;
    private ImageSource? explicitDisplayImage;
    private IDisposable? displayResource;
    private DxgiDisplayResource? displaySurfaceResource;

    public BitmapSource Image
    {
        get
        {
            var current = Volatile.Read(ref materializedImage);
            if (current != null) return current;
            var factory = lazyImageFactory ?? throw new InvalidOperationException("RenderedImage has no image backing.");
            var created = factory();
            Interlocked.CompareExchange(ref materializedImage, created, null);
            return Volatile.Read(ref materializedImage)!;
        }
        init => materializedImage = value;
    }

    public ImageSource DisplayImage
    {
        get => explicitDisplayImage ?? displaySurfaceResource?.GetDisplayImage() ?? Image;
        init => explicitDisplayImage = value;
    }

    public int PixelWidth { get; init; } = Image?.PixelWidth ?? 0;
    public int PixelHeight { get; init; } = Image?.PixelHeight ?? 0;

    public IDisposable? DisplayResource
    {
        get => displayResource;
        init
        {
            displayResource = value;
            displaySurfaceResource = value as DxgiDisplayResource;
        }
    }

    internal static RenderedImage FromDisplaySurface(
        DxgiDisplayResource displayResource,
        BitmapSource? clipping,
        uint[] histogram,
        double shadows,
        double highlights,
        float baseline,
        (double Temperature, double Tint)? whiteBalance,
        int backend,
        LensInfo? lens = null,
        int nativeWidth = 0,
        int nativeHeight = 0,
        HDRRenderedPair? hdr = null,
        Native.GpuFallbackReason fallbackReason = Native.GpuFallbackReason.None,
        string? gpuError = null,
        bool supportsRawDetail = false,
        CaptureSharpeningReport? captureSharpeningReport = null,
        string? x3fNotice = null)
    {
        return new RenderedImage(
            null,
            clipping,
            histogram,
            shadows,
            highlights,
            baseline,
            whiteBalance,
            backend,
            lens,
            nativeWidth,
            nativeHeight,
            hdr,
            fallbackReason,
            gpuError,
            supportsRawDetail,
            captureSharpeningReport,
            x3fNotice)
        {
            lazyImageFactory = () => displayResource.FallbackImage,
            PixelWidth = displayResource.PixelWidth,
            PixelHeight = displayResource.PixelHeight,
            DisplayResource = displayResource
        };
    }
}

internal sealed record PreviewFrame(RenderedImage Neutral, RenderedImage Result, bool InputProfileDegraded = false);

internal sealed record EmbeddedPreview(BitmapSource? Image, int Width, int Height);
