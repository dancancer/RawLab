using System;
using System.Collections.Generic;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RawLab.Windows;

internal sealed record ScopesRenderedImages(
    BitmapSource? LumaWaveform,
    BitmapSource? RgbParade,
    BitmapSource? Vectorscope);

internal static class ScopesTraceRenderer
{
    internal static ScopesRenderedImages RenderAll(ScopesSnapshot snapshot) =>
        new(
            MakeLumaWaveformBitmap(snapshot),
            MakeRgbParadeBitmap(snapshot),
            MakeVectorscopeBitmap(snapshot));

    internal static BitmapSource? MakeLumaWaveformBitmap(ScopesSnapshot snapshot)
    {
        var cols = snapshot.WaveformCols;
        var rows = snapshot.WaveformRows;
        if (cols <= 0 || rows <= 0 || snapshot.LumaWaveform.Length < cols * rows)
        {
            return null;
        }

        var bgra = new byte[checked(cols * rows * 4)];
        for (var outRow = 0; outRow < rows; outRow++)
        {
            var srcRow = rows - 1 - outRow;
            var srcBase = srcRow * cols;
            var dstBase = outRow * cols * 4;
            for (var col = 0; col < cols; col++)
            {
                var v = snapshot.LumaWaveform[srcBase + col];
                if (v <= 0f)
                {
                    continue;
                }
                var lifted = MathF.Pow(Math.Clamp(v, 0f, 1f), 0.45f);
                var r = Math.Clamp((int)MathF.Round(40f + 185f * lifted), 0, 255);
                var g = Math.Clamp((int)MathF.Round(155f + 100f * lifted), 0, 255);
                var b = Math.Clamp((int)MathF.Round(70f + 145f * lifted), 0, 255);
                var a = Math.Clamp((int)MathF.Round(90f + 165f * lifted), 0, 255);
                WritePremultipliedBgra(bgra, dstBase + col * 4, r, g, b, a);
            }
        }
        return CreateFrozenBitmap(bgra, cols, rows);
    }

    internal static BitmapSource? MakeRgbParadeBitmap(ScopesSnapshot snapshot)
    {
        var cols = snapshot.ParadeCols;
        var rows = snapshot.ParadeRows;
        var totalCols = cols * 3;
        if (cols <= 0 || rows <= 0 ||
            snapshot.ParadeR.Length < cols * rows ||
            snapshot.ParadeG.Length < cols * rows ||
            snapshot.ParadeB.Length < cols * rows)
        {
            return null;
        }

        var bgra = new byte[checked(totalCols * rows * 4)];
        for (var outRow = 0; outRow < rows; outRow++)
        {
            var srcRow = rows - 1 - outRow;
            var srcBase = srcRow * cols;
            var dstRowBase = outRow * totalCols * 4;
            for (var col = 0; col < cols; col++)
            {
                var vr = snapshot.ParadeR[srcBase + col];
                if (vr > 0f)
                {
                    var lifted = MathF.Pow(Math.Clamp(vr, 0f, 1f), 0.45f);
                    var r = Math.Clamp((int)MathF.Round(185f + 70f * lifted), 0, 255);
                    var g = Math.Clamp((int)MathF.Round(58f + 140f * lifted), 0, 255);
                    var b = Math.Clamp((int)MathF.Round(55f + 135f * lifted), 0, 255);
                    var a = Math.Clamp((int)MathF.Round(95f + 160f * lifted), 0, 255);
                    WritePremultipliedBgra(bgra, dstRowBase + col * 4, r, g, b, a);
                }

                var vg = snapshot.ParadeG[srcBase + col];
                if (vg > 0f)
                {
                    var lifted = MathF.Pow(Math.Clamp(vg, 0f, 1f), 0.45f);
                    var r = Math.Clamp((int)MathF.Round(55f + 145f * lifted), 0, 255);
                    var g = Math.Clamp((int)MathF.Round(175f + 80f * lifted), 0, 255);
                    var b = Math.Clamp((int)MathF.Round(78f + 130f * lifted), 0, 255);
                    var a = Math.Clamp((int)MathF.Round(95f + 160f * lifted), 0, 255);
                    WritePremultipliedBgra(bgra, dstRowBase + (cols + col) * 4, r, g, b, a);
                }

                var vb = snapshot.ParadeB[srcBase + col];
                if (vb > 0f)
                {
                    var lifted = MathF.Pow(Math.Clamp(vb, 0f, 1f), 0.45f);
                    var r = Math.Clamp((int)MathF.Round(60f + 135f * lifted), 0, 255);
                    var g = Math.Clamp((int)MathF.Round(125f + 105f * lifted), 0, 255);
                    var b = Math.Clamp((int)MathF.Round(205f + 50f * lifted), 0, 255);
                    var a = Math.Clamp((int)MathF.Round(95f + 160f * lifted), 0, 255);
                    WritePremultipliedBgra(bgra, dstRowBase + (cols * 2 + col) * 4, r, g, b, a);
                }
            }
        }
        return CreateFrozenBitmap(bgra, totalCols, rows);
    }

    internal static BitmapSource? MakeVectorscopeBitmap(ScopesSnapshot snapshot)
    {
        var size = snapshot.VectorscopeSize;
        if (size <= 0 || snapshot.Vectorscope.Length < size * size)
        {
            return null;
        }

        var bgra = new byte[checked(size * size * 4)];
        const float invScale = 1.0f / 0.8f;
        const float yBase = 0.72f;
        for (var y = 0; y < size; y++)
        {
            var ny = (y + 0.5f) / size;
            var cr = (0.5f - ny) * invScale;
            var rowBase = y * size;
            for (var x = 0; x < size; x++)
            {
                var v = snapshot.Vectorscope[rowBase + x];
                if (v <= 0f)
                {
                    continue;
                }
                var nx = (x + 0.5f) / size;
                var cb = (nx - 0.5f) * invScale;
                var lifted = MathF.Pow(Math.Clamp(v, 0f, 1f), 0.42f);

                var rChroma = Math.Clamp(yBase + 1.5748f * cr, 0f, 1f);
                var gChroma = Math.Clamp(yBase - 0.1873f * cb - 0.4681f * cr, 0f, 1f);
                var bChroma = Math.Clamp(yBase + 1.8556f * cb, 0f, 1f);
                var whiteMix = 0.15f + 0.55f * lifted;
                var r = rChroma * (1f - whiteMix * 0.35f) + whiteMix * 0.35f;
                var g = gChroma * (1f - whiteMix * 0.35f) + whiteMix * 0.35f;
                var b = bChroma * (1f - whiteMix * 0.35f) + whiteMix * 0.35f;

                var ri = Math.Clamp((int)MathF.Round(r * 255f), 0, 255);
                var gi = Math.Clamp((int)MathF.Round(g * 255f), 0, 255);
                var bi = Math.Clamp((int)MathF.Round(b * 255f), 0, 255);
                var ai = Math.Clamp((int)MathF.Round(115f + 140f * lifted), 0, 255);
                WritePremultipliedBgra(bgra, (rowBase + x) * 4, ri, gi, bi, ai);
            }
        }
        return CreateFrozenBitmap(bgra, size, size);
    }

    private static void WritePremultipliedBgra(byte[] dst, int offset, int r, int g, int b, int a)
    {
        dst[offset] = (byte)((b * a + 127) / 255);
        dst[offset + 1] = (byte)((g * a + 127) / 255);
        dst[offset + 2] = (byte)((r * a + 127) / 255);
        dst[offset + 3] = (byte)a;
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
