using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal static class HdrDisplayInterop
{
    internal const string Library = "rawlab-hdr-display.dll";

    [DllImport(Library, EntryPoint = "rawlab_hdr_create", CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr Create(IntPtr parent);

    [DllImport(Library, EntryPoint = "rawlab_hdr_destroy", CallingConvention = CallingConvention.Cdecl)]
    internal static extern void Destroy(IntPtr window);

    [DllImport(Library, EntryPoint = "rawlab_hdr_capabilities", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int Capabilities(IntPtr window, [Out] float[] values);

    [DllImport(Library, EntryPoint = "rawlab_hdr_adapter_luid", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int AdapterLuid(IntPtr window, out uint luidLow, out int luidHigh);

    [DllImport(Library, EntryPoint = "rawlab_hdr_upload", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int Upload(IntPtr window, int index, float[] rgb, uint width, uint height);

    [DllImport(Library, EntryPoint = "rawlab_hdr_upload_shared", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int UploadShared(IntPtr window, int index, IntPtr sharedHandle, uint width, uint height, uint luidLow, int luidHigh);

    [DllImport(Library, EntryPoint = "rawlab_hdr_present", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int Present(IntPtr window, float[] parameters, HDRSurface.NativeRect[] holes, int count);

    [DllImport(Library, EntryPoint = "rawlab_hdr_hide", CallingConvention = CallingConvention.Cdecl)]
    internal static extern void Hide(IntPtr window);

    [DllImport(Library, EntryPoint = "rawlab_dxgi_create_shared_surface", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int DxgiCreateSharedSurface(
        uint width, uint height, uint pixelFormat,
        uint targetLuidLow, int targetLuidHigh,
        out IntPtr outSurface, out IntPtr outSharedHandle,
        out uint outStrideBytes, out uint outLuidLow, out int outLuidHigh);

    [DllImport(Library, EntryPoint = "rawlab_dxgi_open_d3d9_surface", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int DxgiOpenD3D9Surface(IntPtr surfacePtr, out IntPtr outD3d9Surface);

    [DllImport(Library, EntryPoint = "rawlab_dxgi_readback_bgra8", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int DxgiReadbackBgra8(IntPtr surfacePtr, IntPtr dstBytes, uint dstStrideBytes, uint dstSizeBytes);

    [DllImport(Library, EntryPoint = "rawlab_dxgi_release_surface", CallingConvention = CallingConvention.Cdecl)]
    internal static extern void DxgiReleaseSurface(IntPtr surfacePtr);
}

internal sealed class DxgiSharedSurfaceHandle : IDisposable
{
    private IntPtr nativeSurface;

    private DxgiSharedSurfaceHandle(
        IntPtr nativeSurface, IntPtr sharedHandle,
        int width, int height, uint pixelFormat, uint strideBytes,
        uint luidLow, int luidHigh)
    {
        this.nativeSurface = nativeSurface;
        SharedHandle = sharedHandle;
        Width = width;
        Height = height;
        PixelFormat = pixelFormat;
        StrideBytes = strideBytes;
        LuidLow = luidLow;
        LuidHigh = luidHigh;
    }

    ~DxgiSharedSurfaceHandle() => ReleaseNative();

    public IntPtr SharedHandle { get; }
    public int Width { get; }
    public int Height { get; }
    public uint PixelFormat { get; }
    public uint StrideBytes { get; }
    public uint LuidLow { get; }
    public int LuidHigh { get; }
    public bool IsDisposed => Volatile.Read(ref nativeSurface) == IntPtr.Zero;

    public Native.GpuSurfaceDesc ToGpuSurfaceDesc() => new()
    {
        Version = Native.GpuSurfaceDescVersion,
        StructSize = (uint)Marshal.SizeOf<Native.GpuSurfaceDesc>(),
        SurfaceKind = (uint)Native.GpuSurfaceKind.D3d11SharedHandle,
        PixelFormat = PixelFormat,
        Width = (uint)Width,
        Height = (uint)Height,
        StrideBytes = StrideBytes,
        Flags = 0,
        NativeHandle = SharedHandle,
        ResourceOffset = 0,
        UsageFlags = 0,
        AdapterLuidLow = LuidLow,
        AdapterLuidHigh = LuidHigh
    };

    public static DxgiSharedSurfaceHandle? TryCreate(
        int width, int height, uint pixelFormat,
        uint targetLuidLow = 0, int targetLuidHigh = 0)
    {
        if (width <= 0 || height <= 0) return null;
        try
        {
            if (HdrDisplayInterop.DxgiCreateSharedSurface(
                (uint)width, (uint)height, pixelFormat,
                targetLuidLow, targetLuidHigh,
                out var nativeSurface, out var sharedHandle,
                out var strideBytes, out var luidLow, out var luidHigh) == 0 ||
                nativeSurface == IntPtr.Zero || sharedHandle == IntPtr.Zero)
            {
                if (nativeSurface != IntPtr.Zero)
                    HdrDisplayInterop.DxgiReleaseSurface(nativeSurface);
                return null;
            }
            return new DxgiSharedSurfaceHandle(
                nativeSurface, sharedHandle, width, height, pixelFormat, strideBytes, luidLow, luidHigh);
        }
        catch (DllNotFoundException) { return null; }
        catch (EntryPointNotFoundException) { return null; }
        catch (BadImageFormatException) { return null; }
    }

    public IntPtr TryOpenD3D9Surface()
    {
        var ptr = Volatile.Read(ref nativeSurface);
        if (ptr == IntPtr.Zero) return IntPtr.Zero;
        try
        {
            return HdrDisplayInterop.DxgiOpenD3D9Surface(ptr, out var surf9) != 0 ? surf9 : IntPtr.Zero;
        }
        catch (DllNotFoundException) { return IntPtr.Zero; }
        catch (EntryPointNotFoundException) { return IntPtr.Zero; }
        catch (BadImageFormatException) { return IntPtr.Zero; }
    }

    public bool TryReadbackBgra8(byte[] destination, int strideBytes)
    {
        if (PixelFormat != Native.PixelFormatBgra8 || destination == null || strideBytes < Width * 4) return false;
        var ptr = Volatile.Read(ref nativeSurface);
        if (ptr == IntPtr.Zero) return false;
        long requiredBytes = (long)(Height - 1) * strideBytes + (long)Width * 4;
        if (destination.Length < requiredBytes) return false;

        var handle = GCHandle.Alloc(destination, GCHandleType.Pinned);
        try
        {
            return HdrDisplayInterop.DxgiReadbackBgra8(
                ptr, handle.AddrOfPinnedObject(), (uint)strideBytes, (uint)destination.Length) != 0;
        }
        catch (DllNotFoundException) { return false; }
        catch (EntryPointNotFoundException) { return false; }
        catch (BadImageFormatException) { return false; }
        finally
        {
            handle.Free();
        }
    }

    public BitmapSource? CreateReadbackBitmap(double dpiX = 96, double dpiY = 96)
    {
        if (PixelFormat != Native.PixelFormatBgra8 || Width <= 0 || Height <= 0) return null;
        int stride = checked(Width * 4);
        var pixels = new byte[checked(stride * Height)];
        if (!TryReadbackBgra8(pixels, stride)) return null;
        var bitmap = BitmapSource.Create(Width, Height, dpiX, dpiY, PixelFormats.Bgra32, null, pixels, stride);
        bitmap.Freeze();
        return bitmap;
    }

    public void Dispose()
    {
        ReleaseNative();
        GC.SuppressFinalize(this);
    }

    private void ReleaseNative()
    {
        var ptr = Interlocked.Exchange(ref nativeSurface, IntPtr.Zero);
        if (ptr == IntPtr.Zero) return;
        try { HdrDisplayInterop.DxgiReleaseSurface(ptr); }
        catch (DllNotFoundException) { }
        catch (EntryPointNotFoundException) { }
        catch (BadImageFormatException) { }
    }
}

internal sealed class DxgiSharedSurfacePool : IDisposable
{
    internal const int MaxPooledSurfaces = 2;

    private readonly record struct SurfaceKey(int Width, int Height, uint PixelFormat, uint LuidLow, int LuidHigh);
    private readonly record struct Entry(SurfaceKey Key, DxgiSharedSurfaceHandle Surface);

    private readonly object gate = new();
    private readonly List<Entry> entries = new(MaxPooledSurfaces);
    private bool disposed;

    internal int Count
    {
        get
        {
            lock (gate) return entries.Count;
        }
    }

    public DxgiSharedSurfaceHandle? Rent(int width, int height, uint pixelFormat, uint targetLuidLow, int targetLuidHigh)
    {
        lock (gate)
        {
            if (disposed) return null;
            for (var i = entries.Count - 1; i >= 0; i--)
            {
                var key = entries[i].Key;
                if (key.Width == width && key.Height == height && key.PixelFormat == pixelFormat &&
                    ((targetLuidLow == 0 && targetLuidHigh == 0) || (key.LuidLow == targetLuidLow && key.LuidHigh == targetLuidHigh)))
                {
                    var surface = entries[i].Surface;
                    entries.RemoveAt(i);
                    if (!surface.IsDisposed) return surface;
                }
            }
        }
        return DxgiSharedSurfaceHandle.TryCreate(width, height, pixelFormat, targetLuidLow, targetLuidHigh);
    }

    public void Return(DxgiSharedSurfaceHandle? surface)
    {
        if (surface == null || surface.IsDisposed) return;
        DxgiSharedSurfaceHandle? evicted = null;
        var shouldDispose = false;
        lock (gate)
        {
            if (disposed)
            {
                shouldDispose = true;
            }
            else
            {
                if (entries.Count >= MaxPooledSurfaces)
                {
                    evicted = entries[0].Surface;
                    entries.RemoveAt(0);
                }
                entries.Add(new Entry(
                    new SurfaceKey(surface.Width, surface.Height, surface.PixelFormat, surface.LuidLow, surface.LuidHigh),
                    surface));
            }
        }
        evicted?.Dispose();
        if (shouldDispose) surface.Dispose();
    }

    public void Clear()
    {
        List<Entry> toDispose;
        lock (gate)
        {
            if (entries.Count == 0) return;
            toDispose = new List<Entry>(entries);
            entries.Clear();
        }
        foreach (var entry in toDispose) entry.Surface.Dispose();
    }

    public void Dispose()
    {
        List<Entry> toDispose;
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            toDispose = new List<Entry>(entries);
            entries.Clear();
        }
        foreach (var entry in toDispose) entry.Surface.Dispose();
    }
}

internal sealed class DxgiDisplayResource : IDisposable
{
    private static readonly ConditionalWeakTable<ImageSource, DxgiDisplayResource> Registry = new();

    private readonly IDisposable? surface;
    private readonly Func<IntPtr>? openD3D9Surface;
    private readonly Func<bool>? canUseD3DImage;
    private readonly Func<BitmapSource> fallbackFactory;
    private readonly Action<IDisposable>? recycleSurface;
    private readonly object gate = new();

    private BitmapSource? materializedFallback;
    private int activeReadbacks;
    private bool surfaceDisposePending;
    private bool surfaceDisposeAllowRecycle = true;
    private bool surfaceReleased;
    private D3DImage? d3dImage;
    private bool d3dInitAttempted;
    private bool forceFallback;
    private bool engineActive = true;
    private int displayRefCount;
    private int disposedFlag;

    public DxgiDisplayResource(
        DxgiSharedSurfaceHandle surface,
        Func<BitmapSource> fallbackFactory,
        Action<DxgiSharedSurfaceHandle>? recycleSurface = null)
        : this(
            surface,
            surface.Width,
            surface.Height,
            surface.TryOpenD3D9Surface,
            null,
            fallbackFactory,
            recycleSurface == null ? null : s => recycleSurface((DxgiSharedSurfaceHandle)s))
    {
    }

    internal DxgiDisplayResource(
        IDisposable? surface,
        int pixelWidth,
        int pixelHeight,
        Func<IntPtr>? openD3D9Surface,
        Func<bool>? canUseD3DImage,
        Func<BitmapSource> fallbackFactory,
        Action<IDisposable>? recycleSurface = null)
    {
        this.surface = surface;
        PixelWidth = pixelWidth;
        PixelHeight = pixelHeight;
        this.openD3D9Surface = openD3D9Surface;
        this.canUseD3DImage = canUseD3DImage;
        this.recycleSurface = recycleSurface;
        this.fallbackFactory = fallbackFactory;
    }

    public int PixelWidth { get; }
    public int PixelHeight { get; }
    public bool IsDisposed => Volatile.Read(ref disposedFlag) != 0;
    public bool FallbackMaterialized
    {
        get
        {
            lock (gate) return materializedFallback != null;
        }
    }
    public bool UsingD3DImage
    {
        get
        {
            lock (gate) return d3dImage != null && !forceFallback && Volatile.Read(ref disposedFlag) == 0;
        }
    }
    public BitmapSource FallbackImage =>
        TryGetFallbackImage() ?? throw new ObjectDisposedException(nameof(DxgiDisplayResource));

    public BitmapSource? TryGetFallbackImage()
    {
        lock (gate)
        {
            if (materializedFallback != null) return materializedFallback;
            if (disposedFlag != 0 || surfaceReleased || surfaceDisposePending) return null;
            activeReadbacks++;
        }

        BitmapSource? created = null;
        try
        {
            created = fallbackFactory();
        }
        finally
        {
            bool releaseNow = false;
            bool allowRecycleNow = false;
            lock (gate)
            {
                if (created != null && materializedFallback == null)
                    materializedFallback = created;
                activeReadbacks--;
                if (activeReadbacks == 0 && surfaceDisposePending && !surfaceReleased)
                {
                    surfaceDisposePending = false;
                    surfaceReleased = true;
                    releaseNow = true;
                    allowRecycleNow = surfaceDisposeAllowRecycle;
                }
            }
            if (releaseNow)
                ReleaseOrRecycleSurfaceCore(allowRecycleNow);
        }

        lock (gate) return materializedFallback;
    }

    public event EventHandler? DisplayFallbackRequested;

    public static DxgiDisplayResource? Lookup(ImageSource? source) =>
        source != null && Registry.TryGetValue(source, out var resource) ? resource : null;

    public ImageSource GetDisplayImage()
    {
        if (IsDisposed || forceFallback) return FallbackImage;
        if (TryEnsureD3DImage(out var image) && image != null) return image;
        return FallbackImage;
    }

    public bool TryRetainDisplay()
    {
        lock (gate)
        {
            if (disposedFlag != 0 || surfaceReleased || surfaceDisposePending) return false;
            displayRefCount++;
            return true;
        }
    }

    public void RetainDisplay() => _ = TryRetainDisplay();

    public void ReleaseDisplay()
    {
        bool shouldDispose = false;
        lock (gate)
        {
            if (displayRefCount > 0) displayRefCount--;
            if (!engineActive && displayRefCount == 0 && disposedFlag == 0)
                shouldDispose = true;
        }
        if (shouldDispose) DisposeCore(allowRecycle: true);
    }

    public void ReleaseEngine()
    {
        bool shouldDispose = false;
        lock (gate)
        {
            engineActive = false;
            if (displayRefCount == 0 && disposedFlag == 0)
                shouldDispose = true;
        }
        if (shouldDispose) DisposeCore(allowRecycle: true);
    }

    public void ForceDispose() => DisposeCore(allowRecycle: false);

    public void Dispose() => ReleaseEngine();

    internal void NotifyFrontBufferLostForTest() => HandleFrontBufferLost(isAvailable: false);

    private bool TryEnsureD3DImage(out D3DImage? result)
    {
        result = null;
        lock (gate)
        {
            if (disposedFlag != 0 || forceFallback) return false;
            if (d3dImage != null)
            {
                if (d3dImage.CheckAccess() && d3dImage.IsFrontBufferAvailable)
                {
                    result = d3dImage;
                    return true;
                }
                if (!d3dImage.CheckAccess())
                {
                    result = d3dImage;
                    return true;
                }
                forceFallback = true;
                return false;
            }
            if (d3dInitAttempted) return false;
            d3dInitAttempted = true;
        }

        if (Thread.CurrentThread.GetApartmentState() != ApartmentState.STA ||
            PixelWidth <= 0 || PixelHeight <= 0 ||
            openD3D9Surface == null ||
            (canUseD3DImage != null && !canUseD3DImage()))
        {
            lock (gate) forceFallback = true;
            return false;
        }

        IntPtr d3d9Surface = openD3D9Surface();
        if (d3d9Surface == IntPtr.Zero)
        {
            lock (gate) forceFallback = true;
            return false;
        }

        D3DImage? created = null;
        try
        {
            created = new D3DImage();
            if (!created.IsFrontBufferAvailable)
            {
                lock (gate) forceFallback = true;
                return false;
            }

            created.Lock();
            try
            {
                created.SetBackBuffer(D3DResourceType.IDirect3DSurface9, d3d9Surface, enableSoftwareFallback: false);
                created.AddDirtyRect(new Int32Rect(0, 0, PixelWidth, PixelHeight));
            }
            finally
            {
                created.Unlock();
            }

            if (!created.IsFrontBufferAvailable)
            {
                ClearD3DImageBackBuffer(created);
                lock (gate) forceFallback = true;
                return false;
            }

            created.IsFrontBufferAvailableChanged += OnFrontBufferAvailableChanged;
            lock (gate)
            {
                if (disposedFlag != 0 || forceFallback)
                {
                    created.IsFrontBufferAvailableChanged -= OnFrontBufferAvailableChanged;
                    ClearD3DImageBackBuffer(created);
                    return false;
                }
                d3dImage = created;
                Registry.AddOrUpdate(created, this);
                result = created;
                return true;
            }
        }
        catch
        {
            if (created != null)
            {
                created.IsFrontBufferAvailableChanged -= OnFrontBufferAvailableChanged;
                ClearD3DImageBackBuffer(created);
            }
            lock (gate) forceFallback = true;
            return false;
        }
    }

    private void OnFrontBufferAvailableChanged(object? sender, DependencyPropertyChangedEventArgs e)
    {
        if (e.NewValue is bool available && !available)
            HandleFrontBufferLost(isAvailable: false);
    }

    private void HandleFrontBufferLost(bool isAvailable)
    {
        if (isAvailable) return;
        D3DImage? existing;
        lock (gate)
        {
            forceFallback = true;
            existing = d3dImage;
        }
        if (existing != null)
        {
            existing.IsFrontBufferAvailableChanged -= OnFrontBufferAvailableChanged;
            ClearD3DImageBackBuffer(existing);
        }
        DisplayFallbackRequested?.Invoke(this, EventArgs.Empty);
    }

    private void DisposeCore(bool allowRecycle)
    {
        if (Interlocked.Exchange(ref disposedFlag, 1) != 0) return;

        D3DImage? existing;
        lock (gate)
        {
            existing = d3dImage;
            d3dImage = null;
        }

        if (existing != null)
        {
            existing.IsFrontBufferAvailableChanged -= OnFrontBufferAvailableChanged;
            if (existing.CheckAccess())
            {
                ClearD3DImageBackBuffer(existing);
            }
            else if (!existing.Dispatcher.HasShutdownStarted && !existing.Dispatcher.HasShutdownFinished)
            {
                if (allowRecycle && recycleSurface != null && surface != null)
                {
                    existing.Dispatcher.BeginInvoke(new Action(() =>
                    {
                        ClearD3DImageBackBuffer(existing);
                        ReleaseOrRecycleSurface(allowRecycle: true);
                    }));
                    return;
                }
                existing.Dispatcher.BeginInvoke(new Action(() => ClearD3DImageBackBuffer(existing)));
            }
            else
            {
                allowRecycle = false;
            }
        }

        ReleaseOrRecycleSurface(allowRecycle);
    }

    private void ReleaseOrRecycleSurface(bool allowRecycle)
    {
        bool releaseNow = false;
        lock (gate)
        {
            if (surfaceReleased) return;
            if (activeReadbacks > 0)
            {
                surfaceDisposeAllowRecycle = surfaceDisposePending
                    ? (surfaceDisposeAllowRecycle && allowRecycle)
                    : allowRecycle;
                surfaceDisposePending = true;
                return;
            }
            surfaceReleased = true;
            releaseNow = true;
        }
        if (releaseNow)
            ReleaseOrRecycleSurfaceCore(allowRecycle);
    }

    private void ReleaseOrRecycleSurfaceCore(bool allowRecycle)
    {
        if (surface == null) return;
        if (allowRecycle && recycleSurface != null)
        {
            recycleSurface(surface);
            return;
        }
        surface.Dispose();
    }

    private static void ClearD3DImageBackBuffer(D3DImage image)
    {
        try
        {
            if (!image.CheckAccess()) return;
            image.Lock();
            try { image.SetBackBuffer(D3DResourceType.IDirect3DSurface9, IntPtr.Zero); }
            finally { image.Unlock(); }
        }
        catch (Exception ex) when (ex is InvalidOperationException or COMException)
        {
        }
    }
}

public sealed class HDRSurface : HwndHost
{
    private IntPtr window;
    private bool nativeWindow;
    private int generation = -1;
    private HDRFloatImage? uploaded, uploadedReference;
    private DxgiSharedSurfaceHandle? uploadedShared, uploadedReferenceShared;
    private uint adapterLuidLow;
    private int adapterLuidHigh;
    private bool hasAdapterLuid;
    internal bool Available { get; private set; }
    internal float Headroom { get; private set; } = 1;
    private readonly float[] capabilities = new float[3];
    private float[]? lastParameters;
    private NativeRect[]? lastHoles;
    public HDRSurface() { IsHitTestVisible = false; Focusable = false; }
    protected override HandleRef BuildWindowCore(HandleRef parent)
    {
        try { window = HdrDisplayInterop.Create(parent.Handle); nativeWindow = window != IntPtr.Zero; }
        catch (DllNotFoundException) { }
        catch (EntryPointNotFoundException) { }
        catch (BadImageFormatException) { }
        if (window == IntPtr.Zero) window = CreateWindowEx(0, "STATIC", "", 0x40000000, 0, 0, 1, 1, parent.Handle, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        return new(this, window);
    }
    protected override void DestroyWindowCore(HandleRef handle)
    {
        DisposeSharedUploads();
        if (nativeWindow) HdrDisplayInterop.Destroy(handle.Handle); else DestroyWindow(handle.Handle);
        window = IntPtr.Zero; uploaded = uploadedReference = null;
        hasAdapterLuid = false;
    }
    internal void RefreshCapabilities()
    {
        if (window == IntPtr.Zero || !nativeWindow) return;
        try {
            var oldWhite = capabilities[1];
            Available = HdrDisplayInterop.Capabilities(window, capabilities) != 0;
            Headroom = Available && float.IsFinite(capabilities[0]) ? Math.Clamp(capabilities[0], 1, 65504) : 1;
            hasAdapterLuid = Available && HdrDisplayInterop.AdapterLuid(window, out adapterLuidLow, out adapterLuidHigh) != 0;
            var next = (int)capabilities[2];
            if (next != generation || oldWhite != capabilities[1])
            {
                generation = next;
                uploaded = uploadedReference = null;
                DisposeSharedUploads();
            }
        } catch (DllNotFoundException) { Available = false; hasAdapterLuid = false; }
        catch (EntryPointNotFoundException) { Available = false; hasAdapterLuid = false; }
        catch (BadImageFormatException) { Available = false; hasAdapterLuid = false; }
    }
    internal bool ShowFrame(HDRFloatImage? frame, HDRFloatImage? reference, PhotoCanvas canvas, bool sdr,
        bool falseColor, IEnumerable<FrameworkElement> overlays)
    {
        if (window == IntPtr.Zero || !nativeWindow || frame == null || sdr || canvas.GeometryEditing || canvas.ShowClipping || canvas.InspectionOverlayActive || !canvas.IsVisible || !Available) { HideFrame(); return false; }
        reference ??= frame;
        if (!ReferenceEquals(uploaded, frame)) {
            if (!TryUploadFrame(0, frame, ref uploadedShared)) { HideFrame(); return false; }
            uploaded = frame; lastParameters = null;
        }
        if (!ReferenceEquals(uploadedReference, reference)) {
            bool sharedReused = false;
            if (ReferenceEquals(reference, frame) && uploadedShared != null)
            {
                try
                {
                    if (HdrDisplayInterop.UploadShared(
                        window, 1, uploadedShared.SharedHandle,
                        (uint)reference.Width, (uint)reference.Height,
                        uploadedShared.LuidLow, uploadedShared.LuidHigh) != 0)
                    {
                        uploadedReferenceShared?.Dispose();
                        uploadedReferenceShared = null;
                        sharedReused = true;
                    }
                }
                catch (DllNotFoundException) { }
                catch (EntryPointNotFoundException) { }
                catch (BadImageFormatException) { }
            }
            if (!sharedReused && !TryUploadFrame(1, reference, ref uploadedReferenceShared)) { HideFrame(); return false; }
            uploadedReference = reference; lastParameters = null;
        }
        var dpi = VisualTreeHelper.GetDpi(canvas); var rect = canvas.ImageBounds;
        if (rect.IsEmpty || rect.Width <= 0 || rect.Height <= 0) { HideFrame(); return false; }
        var parameters = new float[] { (float)(rect.X*dpi.DpiScaleX), (float)(rect.Y*dpi.DpiScaleY),
            (float)(rect.Width*dpi.DpiScaleX), (float)(rect.Height*dpi.DpiScaleY),
            (float)(canvas.ActualWidth*dpi.DpiScaleX), (float)(canvas.ActualHeight*dpi.DpiScaleY), Headroom, capabilities[1],
            canvas.ShowingBefore ? 2 : canvas.ComparisonEnabled ? 1 : 0, (float)((rect.X+rect.Width*canvas.Divider)*dpi.DpiScaleX),
            falseColor ? 1 : 0, 0, frame.ContentHeadroom, reference.ContentHeadroom, 0, 0 };
        var holes = overlays.Where(element => element.IsVisible && element.ActualWidth > 0 && element.ActualHeight > 0)
            .Select(element => {
                var point = element.TranslatePoint(new Point(), canvas);
                return new NativeRect { Left=(int)Math.Floor(point.X*dpi.DpiScaleX)-1, Top=(int)Math.Floor(point.Y*dpi.DpiScaleY)-1,
                    Right=(int)Math.Ceiling((point.X+element.ActualWidth)*dpi.DpiScaleX)+1, Bottom=(int)Math.Ceiling((point.Y+element.ActualHeight)*dpi.DpiScaleY)+1 };
            })
            .Concat(canvas.ActiveMarkerBounds().Select(r => new NativeRect {
                Left = (int)Math.Floor(r.Left * dpi.DpiScaleX) - 1,
                Top = (int)Math.Floor(r.Top * dpi.DpiScaleY) - 1,
                Right = (int)Math.Ceiling(r.Right * dpi.DpiScaleX) + 1,
                Bottom = (int)Math.Ceiling(r.Bottom * dpi.DpiScaleY) + 1
            }))
            .Take(32).ToArray();
        if (lastParameters?.SequenceEqual(parameters) == true && lastHoles?.SequenceEqual(holes) == true) return true;
        if (HdrDisplayInterop.Present(window, parameters, holes, holes.Length) == 0) { HideFrame(); Available = false; return false; }
        lastParameters = parameters; lastHoles = holes; return true;
    }
    internal void HideFrame() {
        if (window == IntPtr.Zero || !nativeWindow) return;
        try { HdrDisplayInterop.Hide(window); } catch (DllNotFoundException) { } catch (EntryPointNotFoundException) { }
        lastParameters = null;
    }
    private bool TryUploadFrame(int index, HDRFloatImage frame, ref DxgiSharedSurfaceHandle? sharedSlot)
    {
        sharedSlot?.Dispose();
        sharedSlot = null;
        if (hasAdapterLuid && HDRDisplay.TryRenderSharedSurface(frame, adapterLuidLow, adapterLuidHigh, out var shared) && shared != null)
        {
            try
            {
                if (HdrDisplayInterop.UploadShared(
                    window, index, shared.SharedHandle,
                    (uint)frame.Width, (uint)frame.Height,
                    shared.LuidLow, shared.LuidHigh) != 0)
                {
                    sharedSlot = shared;
                    return true;
                }
            }
            catch (DllNotFoundException) { }
            catch (EntryPointNotFoundException) { }
            catch (BadImageFormatException) { }
            shared.Dispose();
        }
        return HdrDisplayInterop.Upload(window, index, frame.RGB, (uint)frame.Width, (uint)frame.Height) != 0;
    }
    private void DisposeSharedUploads()
    {
        uploadedShared?.Dispose();
        uploadedShared = null;
        uploadedReferenceShared?.Dispose();
        uploadedReferenceShared = null;
    }
    [StructLayout(LayoutKind.Sequential)] internal struct NativeRect { internal int Left, Top, Right, Bottom; }
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern IntPtr CreateWindowEx(int ex,string cls,string title,int style,int x,int y,int width,int height,IntPtr parent,IntPtr menu,IntPtr instance,IntPtr parameter);
    [DllImport("user32.dll")] private static extern bool DestroyWindow(IntPtr window);
}
