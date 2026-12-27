using System;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
[Trait("Category", "Model")]
public sealed class DxgiDisplayTests
{
    private sealed class DisposableProbe : IDisposable
    {
        private int disposed;
        public bool IsDisposed => Volatile.Read(ref disposed) != 0;
        public int DisposeCount => Volatile.Read(ref disposed);
        public void Dispose() => Interlocked.Increment(ref disposed);
    }

    private static BitmapSource CreateSolidBitmap(int width = 8, int height = 6)
    {
        var stride = width * 4;
        var pixels = new byte[stride * height];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = 0x10;
            pixels[i + 1] = 0x80;
            pixels[i + 2] = 0xE0;
            pixels[i + 3] = 0xFF;
        }
        var bitmap = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bitmap.Freeze();
        return bitmap;
    }

    [Fact]
    public void RenderedImage_LazyReadback_DefersCpuMaterializationUntilImageAccessed()
    {
        var probe = new DisposableProbe();
        var readbackCalls = 0;
        using var resource = new DxgiDisplayResource(
            probe,
            pixelWidth: 16,
            pixelHeight: 12,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => false,
            fallbackFactory: () =>
            {
                Interlocked.Increment(ref readbackCalls);
                return CreateSolidBitmap(16, 12);
            });

        var rendered = RenderedImage.FromDisplaySurface(
            resource,
            clipping: null,
            histogram: new uint[768],
            shadows: 0.01,
            highlights: 0.02,
            baseline: 0.5f,
            whiteBalance: (5500.0, 4.0),
            backend: 3,
            nativeWidth: 160,
            nativeHeight: 120);

        Assert.Equal(0, Volatile.Read(ref readbackCalls));
        Assert.Equal(16, rendered.PixelWidth);
        Assert.Equal(12, rendered.PixelHeight);
        Assert.Same(resource, rendered.DisplayResource);

        var mask = CreateSolidBitmap(16, 12);
        var withMask = rendered with { Clipping = mask };
        Assert.Equal(0, Volatile.Read(ref readbackCalls));
        Assert.Equal(16, withMask.PixelWidth);
        Assert.Equal(12, withMask.PixelHeight);
        Assert.Same(resource, withMask.DisplayResource);

        var cpuImage = withMask.Image;
        Assert.Equal(1, Volatile.Read(ref readbackCalls));
        Assert.Equal(16, cpuImage.PixelWidth);
        Assert.Same(cpuImage, withMask.Image);
        Assert.Equal(1, Volatile.Read(ref readbackCalls));
    }

    [StaFact]
    public void DxgiDisplayResource_WhenD3D9UnavailableOrWarp_FallsBackToCpuBitmap()
    {
        var probe = new DisposableProbe();
        var readbackCalls = 0;
        using var resource = new DxgiDisplayResource(
            probe,
            pixelWidth: 10,
            pixelHeight: 8,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => true,
            fallbackFactory: () =>
            {
                Interlocked.Increment(ref readbackCalls);
                return CreateSolidBitmap(10, 8);
            });

        var display = resource.GetDisplayImage();
        Assert.False(resource.UsingD3DImage);
        Assert.True(resource.FallbackMaterialized);
        Assert.Equal(1, readbackCalls);
        Assert.Same(resource.FallbackImage, display);
    }

    [StaFact]
    public void DxgiDisplayResource_FrontBufferLoss_NotifiesAndSwitchesToFallback()
    {
        var probe = new DisposableProbe();
        var fallbackEvents = 0;
        using var resource = new DxgiDisplayResource(
            probe,
            pixelWidth: 12,
            pixelHeight: 9,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => true,
            fallbackFactory: () => CreateSolidBitmap(12, 9));

        resource.DisplayFallbackRequested += (_, _) => Interlocked.Increment(ref fallbackEvents);
        resource.NotifyFrontBufferLostForTest();

        Assert.Equal(1, Volatile.Read(ref fallbackEvents));
        Assert.False(resource.UsingD3DImage);
        Assert.Same(resource.FallbackImage, resource.GetDisplayImage());
    }

    [Fact]
    public void DxgiDisplayResource_BackgroundWorkerReleaseAndFrontBufferLoss_MarshalsD3DImageTeardownToDispatcher()
    {
        WpfTestHost.Run(() =>
        {
            var recycledProbe = new DisposableProbe();
            IDisposable? recycled = null;
            var res1 = new DxgiDisplayResource(
                recycledProbe,
                pixelWidth: 12,
                pixelHeight: 9,
                openD3D9Surface: () => IntPtr.Zero,
                canUseD3DImage: () => true,
                fallbackFactory: () => CreateSolidBitmap(12, 9),
                recycleSurface: s => Volatile.Write(ref recycled, s));
            res1.AttachD3DImageForTest(new D3DImage());

            Exception? workerError1 = null;
            var worker1 = new Thread(() =>
            {
                try
                {
                    res1.NotifyFrontBufferLostForTest();
                    res1.ReleaseEngine();
                }
                catch (Exception ex)
                {
                    workerError1 = ex;
                }
            }) { IsBackground = true };
            worker1.Start();
            Assert.True(worker1.Join(TimeSpan.FromSeconds(5)));
            Assert.Null(workerError1);

            WpfTestHost.PumpUntil(() => Volatile.Read(ref recycled) != null);
            Assert.True(res1.IsDisposed);
            Assert.Same(recycledProbe, Volatile.Read(ref recycled));
            Assert.False(recycledProbe.IsDisposed);

            var forcedProbe = new DisposableProbe();
            var res2 = new DxgiDisplayResource(
                forcedProbe,
                pixelWidth: 12,
                pixelHeight: 9,
                openD3D9Surface: () => IntPtr.Zero,
                canUseD3DImage: () => true,
                fallbackFactory: () => CreateSolidBitmap(12, 9));
            res2.AttachD3DImageForTest(new D3DImage());

            Exception? workerError2 = null;
            var worker2 = new Thread(() =>
            {
                try
                {
                    res2.ForceDispose();
                }
                catch (Exception ex)
                {
                    workerError2 = ex;
                }
            }) { IsBackground = true };
            worker2.Start();
            Assert.True(worker2.Join(TimeSpan.FromSeconds(5)));
            Assert.Null(workerError2);

            Assert.True(res2.IsDisposed);
            Assert.True(forcedProbe.IsDisposed);
        });
    }

    [Fact]
    public void DxgiDisplayResource_OnAnotherStaThread_UsesTheBitmap()
    {
        WpfTestHost.Run(() =>
        {
            Assert.NotNull(Application.Current);
            var opened = 0;
            using var resource = new DxgiDisplayResource(
                new DisposableProbe(),
                pixelWidth: 12,
                pixelHeight: 9,
                openD3D9Surface: () => { Interlocked.Increment(ref opened); return IntPtr.Zero; },
                canUseD3DImage: () => true,
                fallbackFactory: () => CreateSolidBitmap(12, 9));
            object? shown = null;
            var other = new Thread(() => shown = resource.GetDisplayImage()) { IsBackground = true };
            other.SetApartmentState(ApartmentState.STA);
            other.Start();
            Assert.True(other.Join(TimeSpan.FromSeconds(5)));
            Assert.Equal(0, opened);
            Assert.NotNull(shown);
            Assert.Same(resource.FallbackImage, shown);
        });
    }

    [Fact]
    public void DxgiDisplayResource_RefCountedDisplayLease_DelaysReleaseUntilDisplayUnbinds()
    {
        var probe = new DisposableProbe();
        var resource = new DxgiDisplayResource(
            probe,
            pixelWidth: 8,
            pixelHeight: 6,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => false,
            fallbackFactory: () => CreateSolidBitmap(8, 6));

        resource.RetainDisplay();
        resource.ReleaseEngine();
        Assert.False(resource.IsDisposed);
        Assert.False(probe.IsDisposed);

        resource.ReleaseDisplay();
        Assert.True(resource.IsDisposed);
        Assert.True(probe.IsDisposed);
        Assert.Equal(1, probe.DisposeCount);
    }

    [Fact]
    public void DxgiDisplayResource_ForceDispose_ImmediatelyReleasesBackingEvenWhenRetained()
    {
        var probe = new DisposableProbe();
        var resource = new DxgiDisplayResource(
            probe,
            pixelWidth: 8,
            pixelHeight: 6,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => false,
            fallbackFactory: () => CreateSolidBitmap(8, 6));

        resource.RetainDisplay();
        resource.ForceDispose();

        Assert.True(resource.IsDisposed);
        Assert.True(probe.IsDisposed);
        Assert.Equal(1, probe.DisposeCount);

        resource.ReleaseDisplay();
        Assert.Equal(1, probe.DisposeCount);
    }

    [Fact]
    public void DxgiDisplayResource_AfterForceDispose_TryGetFallbackReturnsNullWithoutFactoryAndTryRetainReturnsFalse()
    {
        var probe = new DisposableProbe();
        var readbackCalls = 0;
        var resource = new DxgiDisplayResource(
            probe,
            pixelWidth: 8,
            pixelHeight: 6,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => false,
            fallbackFactory: () =>
            {
                Interlocked.Increment(ref readbackCalls);
                return CreateSolidBitmap(8, 6);
            });

        resource.ForceDispose();

        Assert.True(resource.IsDisposed);
        Assert.True(probe.IsDisposed);
        Assert.False(resource.TryRetainDisplay());
        Assert.Null(resource.TryGetFallbackImage());
        Assert.Equal(0, Volatile.Read(ref readbackCalls));
        Assert.Throws<ObjectDisposedException>(() => _ = resource.FallbackImage);
        Assert.Equal(0, Volatile.Read(ref readbackCalls));
    }

    [Fact]
    public void DxgiDisplayResource_NormalRelease_RecyclesSurfaceWhileForceDisposeDisposes()
    {
        var normalProbe = new DisposableProbe();
        IDisposable? recycled = null;
        var normalResource = new DxgiDisplayResource(
            normalProbe,
            pixelWidth: 8,
            pixelHeight: 6,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => false,
            fallbackFactory: () => CreateSolidBitmap(8, 6),
            recycleSurface: s => recycled = s);

        normalResource.RetainDisplay();
        normalResource.ReleaseEngine();
        Assert.Null(recycled);
        Assert.False(normalProbe.IsDisposed);

        normalResource.ReleaseDisplay();
        Assert.True(normalResource.IsDisposed);
        Assert.Same(normalProbe, recycled);
        Assert.False(normalProbe.IsDisposed);

        var forcedProbe = new DisposableProbe();
        IDisposable? forcedRecycled = null;
        var forcedResource = new DxgiDisplayResource(
            forcedProbe,
            pixelWidth: 8,
            pixelHeight: 6,
            openD3D9Surface: () => IntPtr.Zero,
            canUseD3DImage: () => false,
            fallbackFactory: () => CreateSolidBitmap(8, 6),
            recycleSurface: s => forcedRecycled = s);

        forcedResource.RetainDisplay();
        forcedResource.ForceDispose();
        Assert.True(forcedResource.IsDisposed);
        Assert.Null(forcedRecycled);
        Assert.True(forcedProbe.IsDisposed);
    }

    [Fact]
    public void PreviewDisplayCoordinator_DisposesResourcesOnLruEvictionPhotoSwitchResizeAndDispose()
    {
        static PreviewFrame MakeFrame(DisposableProbe probe, int width, int height)
        {
            var res = new DxgiDisplayResource(
                probe, width, height, () => IntPtr.Zero, () => false, () => CreateSolidBitmap(width, height));
            var rendered = RenderedImage.FromDisplaySurface(
                res, null, new uint[768], 0, 0, 0f, null, backend: 3);
            return new PreviewFrame(rendered, rendered);
        }

        var cache = new PreviewRevisionCache<string, PreviewFrame>(
            64L * 1024 * 1024,
            f => (long)f.Result.PixelWidth * f.Result.PixelHeight * 4,
            maximumEntries: 2);
        using var coordinator = new RenderEngine.PreviewDisplayCoordinator<string>(
            cache, maxEntries: 2, maxBytes: 64L * 1024 * 1024);

        var p1 = new DisposableProbe();
        var p2 = new DisposableProbe();
        var p3 = new DisposableProbe();
        coordinator.Set("photo1-a", MakeFrame(p1, 16, 16));
        coordinator.Set("photo1-b", MakeFrame(p2, 16, 16));
        Assert.False(p1.IsDisposed);
        Assert.False(p2.IsDisposed);

        coordinator.Set("photo1-c", MakeFrame(p3, 16, 16));
        Assert.True(p1.IsDisposed);
        Assert.False(p2.IsDisposed);
        Assert.False(p3.IsDisposed);

        coordinator.EvictGpuCaches(clearAll: true);
        Assert.True(p2.IsDisposed);
        Assert.True(p3.IsDisposed);

        var pInt1 = new DisposableProbe();
        var pInt2 = new DisposableProbe();
        var rInt1 = new DxgiDisplayResource(pInt1, 8, 8, () => IntPtr.Zero, () => false, () => CreateSolidBitmap(8, 8));
        var rInt2 = new DxgiDisplayResource(pInt2, 8, 8, () => IntPtr.Zero, () => false, () => CreateSolidBitmap(8, 8));
        coordinator.ReplaceInteractive(rInt1);
        Assert.False(pInt1.IsDisposed);
        coordinator.ReplaceInteractive(rInt2);
        Assert.True(pInt1.IsDisposed);
        Assert.False(pInt2.IsDisposed);

        var pFinal = new DisposableProbe();
        coordinator.Set("photo2-a", MakeFrame(pFinal, 16, 16));
        coordinator.Dispose();
        Assert.True(pInt2.IsDisposed);
        Assert.True(pFinal.IsDisposed);
    }

    [Theory]
    [InlineData(6000u, 4000u, 1500, 1500, 1000)]
    [InlineData(4000u, 6000u, 1500, 1000, 1500)]
    [InlineData(800u, 600u, 2000, 800, 600)]
    [InlineData(4000u, 3000u, 0, 4000, 3000)]
    public void ComputePreviewTargetSize_MatchesCoreRoundHalfUpNoUpscale(
        uint nativeW, uint nativeH, int edge, int expectedW, int expectedH)
    {
        var (actualW, actualH) = RenderEngine.ComputePreviewTargetSize(nativeW, nativeH, edge);
        Assert.Equal(expectedW, actualW);
        Assert.Equal(expectedH, actualH);
    }

    [Fact]
    public void HdrDisplay_TryRenderSharedSurface_CleanlyReturnsFalseWhenNativeUnavailableOrInvalid()
    {
        var image = new HDRFloatImage(2, 2, 24, new float[12], 1.0f, 0);
        var ok = HDRDisplay.TryRenderSharedSurface(image, 0, 0, out var surface);
        Assert.False(ok);
        Assert.Null(surface);
    }
}
