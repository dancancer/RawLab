using System.Buffers.Binary;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class ParamsBinaryTlvTests
{
    [Fact]
    public void SdrFullSnapshotAndIncrementalPatchEmitValidLittleEndianRfb1Frames()
    {
        var baseSettings = new Adjustments();
        var s0 = ParamsBinaryTlv.SdrSnapshot.FromSdr(baseSettings, isRaster: false);
        var fullFrame = s0.EncodeFullSnapshot();

        Assert.True(fullFrame.Length > ParamsBinaryTlv.FrameHeaderBytes);
        Assert.Equal((byte)'R', fullFrame[0]);
        Assert.Equal((byte)'F', fullFrame[1]);
        Assert.Equal((byte)'B', fullFrame[2]);
        Assert.Equal((byte)'1', fullFrame[3]);
        Assert.Equal(ParamsBinaryTlv.WireVersion, BinaryPrimitives.ReadUInt16LittleEndian(fullFrame.AsSpan(4, 2)));
        Assert.Equal(0, BinaryPrimitives.ReadUInt16LittleEndian(fullFrame.AsSpan(6, 2))); // FullSnapshot + Sdr
        var fullCount = BinaryPrimitives.ReadUInt32LittleEndian(fullFrame.AsSpan(8, 4));
        var payloadBytes = BinaryPrimitives.ReadUInt32LittleEndian(fullFrame.AsSpan(12, 4));
        Assert.Equal((uint)(fullFrame.Length - ParamsBinaryTlv.FrameHeaderBytes), payloadBytes);
        Assert.True(fullCount > 40);

        var dragged = baseSettings.Clone();
        dragged.Set(Parameter.Exposure, 1.25);
        dragged.Hsl = dragged.Hsl.WithValue(0, 0, 14.0);
        var s1 = ParamsBinaryTlv.SdrSnapshot.FromSdr(dragged, isRaster: false);
        var patchFrame = s1.EncodeIncrementalPatch(s0);

        Assert.Equal(1, BinaryPrimitives.ReadUInt16LittleEndian(patchFrame.AsSpan(6, 2))); // IncrementalPatch + Sdr
        var patchCount = BinaryPrimitives.ReadUInt32LittleEndian(patchFrame.AsSpan(8, 4));
        Assert.Equal(2u, patchCount);

        var tags = ReadTags(patchFrame);
        Assert.Equal(new[] { (ushort)ParamsBinaryTlv.Tag.ExposureEv, (ushort)ParamsBinaryTlv.Tag.HslHueRed }, tags);
    }

    [Fact]
    public void HdrIncrementalPatchSwitchesToHslAllWhenEightOrMoreHslSlidersChange()
    {
        var baseHdr = new HDRSettings { Tone = new HDRToneSettings(), Color = new HDRColorSettings() };
        var h0 = ParamsBinaryTlv.HdrSnapshot.FromHdr(baseHdr);
        var hdrFull = h0.EncodeFullSnapshot();
        Assert.Equal(4, BinaryPrimitives.ReadUInt16LittleEndian(hdrFull.AsSpan(6, 2))); // FullSnapshot + Hdr

        var editedHsl = new HslSettings();
        for (int i = 0; i < 8; i++)
            editedHsl = editedHsl.WithValue(0, i, 5.0 + i);
        var h1 = ParamsBinaryTlv.HdrSnapshot.FromHdr(baseHdr.WithColor(new HDRColorSettings { Hsl = editedHsl }));
        var hdrPatch = h1.EncodeIncrementalPatch(h0);

        Assert.Equal(5, BinaryPrimitives.ReadUInt16LittleEndian(hdrPatch.AsSpan(6, 2))); // IncrementalPatch + Hdr
        var tags = ReadTags(hdrPatch);
        Assert.Single(tags);
        Assert.Equal((ushort)ParamsBinaryTlv.Tag.HslAll, tags[0]);
    }

    [Fact]
    public void FrameBuilderEnforcesModeIsolationMutualExclusionAndDuplicateTags()
    {
        var sdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Sdr);
        Assert.Throws<InvalidOperationException>(() => sdrFb.AddF32(ParamsBinaryTlv.Tag.HdrPeakLimitEv, 1.0f));
        sdrFb.AddHslAll(new float[24]);
        Assert.Throws<InvalidOperationException>(() => sdrFb.AddF32(ParamsBinaryTlv.Tag.HslHueRed, 1.0f));
        Assert.Throws<InvalidOperationException>(() => sdrFb.AddHslAll(new float[24]));

        var hdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddU32(ParamsBinaryTlv.Tag.ProcessingVersion, 3));
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddF32(ParamsBinaryTlv.Tag.Sharpening, 0.2f));
        hdrFb.AddBool(ParamsBinaryTlv.Tag.HdrCamDevPresent, false);
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddF32(ParamsBinaryTlv.Tag.HdrCamDevTint, 5.0f));
    }

    [Fact]
    public void SdrToneCurvePreservesAll33PointsAcrossFullSnapshotAndIncrementalPatch()
    {
        var points = Enumerable.Range(0, 33)
            .Select(i =>
            {
                var x = i / 32.0;
                var y = Math.Clamp(x + 0.12 * Math.Sin(Math.PI * x), 0.0, 1.0);
                return new ToneCurvePoint(x, y);
            })
            .ToArray();
        var curve33 = new ToneCurveShape(ToneCurveMode.Custom, points);

        var baseSettings = new Adjustments();
        var s0 = ParamsBinaryTlv.SdrSnapshot.FromSdr(baseSettings, isRaster: false);

        var edited = baseSettings.Clone();
        edited.Curve = new ToneCurveSettings(
            ToneCurveMode.Custom,
            points,
            new ToneCurveChannels(curve33, new ToneCurveShape(), new ToneCurveShape()));
        var s1 = ParamsBinaryTlv.SdrSnapshot.FromSdr(edited, isRaster: false);

        foreach (var frame in new[] { s1.EncodeFullSnapshot(), s1.EncodeIncrementalPatch(s0) })
        {
            var payload = FindRecordPayload(frame, ParamsBinaryTlv.Tag.ToneCurveMaster);
            Assert.Equal(8 + 33 * 16, payload.Length);
            Assert.Equal(1u, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(0, 4)));
            Assert.Equal(33u, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(4, 4)));
            for (int i = 0; i < 33; i++)
            {
                var off = 8 + i * 16;
                Assert.Equal(points[i].X, BinaryPrimitives.ReadDoubleLittleEndian(payload.AsSpan(off, 8)));
                Assert.Equal(points[i].Y, BinaryPrimitives.ReadDoubleLittleEndian(payload.AsSpan(off + 8, 8)));
            }
            Assert.Equal(0.0, BinaryPrimitives.ReadDoubleLittleEndian(payload.AsSpan(8, 8)));
            Assert.Equal(1.0, BinaryPrimitives.ReadDoubleLittleEndian(payload.AsSpan(8 + 32 * 16, 8)));

            var redPayload = FindRecordPayload(frame, ParamsBinaryTlv.Tag.ToneCurveRed);
            Assert.Equal(33u, BinaryPrimitives.ReadUInt32LittleEndian(redPayload.AsSpan(4, 4)));
        }
    }

    private static byte[] FindRecordPayload(byte[] frame, ParamsBinaryTlv.Tag targetTag)
    {
        var count = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(8, 4));
        var offset = ParamsBinaryTlv.FrameHeaderBytes;
        for (int i = 0; i < count; i++)
        {
            var tag = BinaryPrimitives.ReadUInt16LittleEndian(frame.AsSpan(offset, 2));
            var len = checked((int)BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(offset + 4, 4)));
            var payloadStart = offset + ParamsBinaryTlv.RecordHeaderBytes;
            if (tag == (ushort)targetTag)
                return frame.AsSpan(payloadStart, len).ToArray();
            offset = payloadStart + len;
        }
        throw new InvalidOperationException($"Tag {targetTag} not found in RFB1 frame.");
    }

    private static ushort[] ReadTags(byte[] frame)
    {
        var count = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(8, 4));
        var offset = ParamsBinaryTlv.FrameHeaderBytes;
        var result = new ushort[count];
        for (int i = 0; i < count; i++)
        {
            result[i] = BinaryPrimitives.ReadUInt16LittleEndian(frame.AsSpan(offset, 2));
            var len = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(offset + 4, 4));
            offset += ParamsBinaryTlv.RecordHeaderBytes + checked((int)len);
        }
        Assert.Equal(frame.Length, offset);
        return result;
    }
}
