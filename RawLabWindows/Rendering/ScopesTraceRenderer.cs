using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed record ScopesRenderedImages(
    BitmapSource? LumaWaveform,
    BitmapSource? RgbParade,
    BitmapSource? Vectorscope);

internal static class ScopesTraceRenderer
{
    private const int MaxScopeDimension = 512;

    internal static ScopesRenderedImages RenderAll(ScopesSnapshot snapshot) =>
        new(
            MakeLumaWaveformBitmap(snapshot),
            MakeRgbParadeBitmap(snapshot),
            MakeVectorscopeBitmap(snapshot));

    internal static BitmapSource? MakeLumaWaveformBitmap(ScopesSnapshot snapshot)
    {
        var cols = snapshot.WaveformCols;
        var rows = snapshot.WaveformRows;
        if (cols <= 0 || rows <= 0 || cols > MaxScopeDimension || rows > MaxScopeDimension ||
            snapshot.LumaWaveform.Length < cols * rows)
        {
            return null;
        }

        var pbgra = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.LumaWaveform,
            Native.ScopeTracePixelFormat.Pbgra8,
            cols,
            rows,
            snapshot.LumaWaveform);
        return CreateFrozenBitmap(pbgra, cols, rows);
    }

    internal static BitmapSource? MakeRgbParadeBitmap(ScopesSnapshot snapshot)
    {
        var cols = snapshot.ParadeCols;
        var rows = snapshot.ParadeRows;
        if (cols <= 0 || rows <= 0 || cols > MaxScopeDimension || rows > MaxScopeDimension ||
            snapshot.ParadeR.Length < cols * rows ||
            snapshot.ParadeG.Length < cols * rows ||
            snapshot.ParadeB.Length < cols * rows)
        {
            return null;
        }

        var pbgra = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.RgbParade,
            Native.ScopeTracePixelFormat.Pbgra8,
            cols,
            rows,
            snapshot.ParadeR,
            snapshot.ParadeG,
            snapshot.ParadeB);
        return CreateFrozenBitmap(pbgra, cols * 3, rows);
    }

    internal static BitmapSource? MakeVectorscopeBitmap(ScopesSnapshot snapshot)
    {
        var size = snapshot.VectorscopeSize;
        if (size <= 0 || size > MaxScopeDimension || snapshot.Vectorscope.Length < size * size)
        {
            return null;
        }

        var pbgra = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.Vectorscope,
            Native.ScopeTracePixelFormat.Pbgra8,
            size,
            size,
            snapshot.Vectorscope);
        return CreateFrozenBitmap(pbgra, size, size);
    }

    private static BitmapSource CreateFrozenBitmap(byte[] pbgra, int width, int height)
    {
        var bmp = BitmapSource.Create(
            width,
            height,
            96,
            96,
            System.Windows.Media.PixelFormats.Pbgra32,
            null,
            pbgra,
            width * 4);
        bmp.Freeze();
        return bmp;
    }
}
