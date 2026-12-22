namespace RawLab.Windows;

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
