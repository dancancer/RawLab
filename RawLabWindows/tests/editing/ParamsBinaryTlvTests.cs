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

    [Fact]
    public void SdrV4RawDetailEmitsTlv0x000BAndCanonicalJsonCorrectly()
    {
        static uint ReadU32(byte[] frame, ParamsBinaryTlv.Tag tag) =>
            BinaryPrimitives.ReadUInt32LittleEndian(FindRecordPayload(frame, tag));

        var v4On = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = true };
        var v4Off = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = false };
        var v3On = new Adjustments { Processing = ProcessingIdentity.V3 };

        var sV4On = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4On, isRaster: false);
        var sV4Off = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Off, isRaster: false);
        var sV3On = ParamsBinaryTlv.SdrSnapshot.FromSdr(v3On, isRaster: false);
        var sRasterOff = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Off, isRaster: true);

        // Full snapshots: v4+off emits SchemaVersion=23 + RawDetail=0; v4+on, v3, raster omit RawDetail.
        var fullV4Off = sV4Off.EncodeFullSnapshot();
        Assert.Equal(23u, ReadU32(fullV4Off, ParamsBinaryTlv.Tag.SchemaVersion));
        Assert.Equal(4u, ReadU32(fullV4Off, ParamsBinaryTlv.Tag.ProcessingVersion));
        Assert.Equal(0u, ReadU32(fullV4Off, ParamsBinaryTlv.Tag.RawDetail));

        var fullV4On = sV4On.EncodeFullSnapshot();
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.RawDetail, ReadTags(fullV4On));
        Assert.True(ReadU32(fullV4On, ParamsBinaryTlv.Tag.SchemaVersion) < 23u);
        Assert.Equal(4u, ReadU32(fullV4On, ParamsBinaryTlv.Tag.ProcessingVersion));

        var fullV3On = sV3On.EncodeFullSnapshot();
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.RawDetail, ReadTags(fullV3On));
        Assert.Equal(3u, ReadU32(fullV3On, ParamsBinaryTlv.Tag.ProcessingVersion));

        var fullRasterOff = sRasterOff.EncodeFullSnapshot();
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.RawDetail, ReadTags(fullRasterOff));

        // Incremental patches: v4+on -> v4+off (0), v4+off -> v4+on (1), v4+off -> v3 (ProcessingVersion=3 + RawDetail=1).
        var patchOnToOff = sV4Off.EncodeIncrementalPatch(sV4On);
        Assert.Equal(0u, ReadU32(patchOnToOff, ParamsBinaryTlv.Tag.RawDetail));

        var patchOffToOn = sV4On.EncodeIncrementalPatch(sV4Off);
        Assert.Equal(1u, ReadU32(patchOffToOn, ParamsBinaryTlv.Tag.RawDetail));

        var patchOffToV3 = sV3On.EncodeIncrementalPatch(sV4Off);
        Assert.Equal(3u, ReadU32(patchOffToV3, ParamsBinaryTlv.Tag.ProcessingVersion));
        Assert.Equal(1u, ReadU32(patchOffToV3, ParamsBinaryTlv.Tag.RawDetail));

        // HDR frame rejects SDR-only Tag.RawDetail.
        var hdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddU32(ParamsBinaryTlv.Tag.RawDetail, 0u));

        // HdrCamDevRawDetail (0x080F) is HDR-only and camera_development-scoped.
        Assert.Equal((ushort)0x080F, (ushort)ParamsBinaryTlv.Tag.HdrCamDevRawDetail);
        Assert.True(ParamsBinaryTlv.IsHdrOnlyTag(ParamsBinaryTlv.Tag.HdrCamDevRawDetail));
        Assert.True(ParamsBinaryTlv.IsCamDevFieldTag(ParamsBinaryTlv.Tag.HdrCamDevRawDetail));
        var sdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Sdr);
        Assert.Throws<InvalidOperationException>(() => sdrFb.AddU32(ParamsBinaryTlv.Tag.HdrCamDevRawDetail, 0u));
        var camDevFalseFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        camDevFalseFb.AddBool(ParamsBinaryTlv.Tag.HdrCamDevPresent, false);
        Assert.Throws<InvalidOperationException>(() => camDevFalseFb.AddU32(ParamsBinaryTlv.Tag.HdrCamDevRawDetail, 0u));

        // Canonical JSON: root-level "raw_detail":"off" + schema_version=23 only for non-raster v4+off.
        using (var docOff = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.EncodeState(v4Off, isRaster: false)))
        {
            Assert.Equal(23, docOff.RootElement.GetProperty("schema_version").GetInt32());
            Assert.Equal("off", docOff.RootElement.GetProperty("raw_detail").GetString());
            Assert.False(docOff.RootElement.GetProperty("processing").TryGetProperty("raw_detail", out _));
            Assert.Equal(4, docOff.RootElement.GetProperty("processing").GetProperty("version").GetInt32());
        }
        using (var docOn = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.EncodeState(v4On, isRaster: false)))
        {
            Assert.True(docOn.RootElement.GetProperty("schema_version").GetInt32() < 23);
            Assert.False(docOn.RootElement.TryGetProperty("raw_detail", out _));
        }
        using (var docRaster = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.EncodeState(v4Off, isRaster: true)))
        {
            Assert.False(docRaster.RootElement.TryGetProperty("raw_detail", out _));
        }

        // HDR camera development and processing-only helpers support v1..v4 (clamping >4 to 4) and emit raw_detail="off" only on v4.
        using (var hdrCam = System.Text.Json.JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(4, new HDRCameraDevelopmentSettings(), useAi: false)))
        {
            Assert.Equal(4, hdrCam.RootElement.GetProperty("camera_development").GetProperty("processing_version").GetInt32());
            Assert.False(hdrCam.RootElement.GetProperty("camera_development").TryGetProperty("raw_detail", out _));
        }
        using (var hdrCamOff = System.Text.Json.JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(4, new HDRCameraDevelopmentSettings(), useAi: false, rawDetail: false)))
        {
            Assert.Equal(4, hdrCamOff.RootElement.GetProperty("camera_development").GetProperty("processing_version").GetInt32());
            Assert.Equal("off", hdrCamOff.RootElement.GetProperty("camera_development").GetProperty("raw_detail").GetString());
        }
        using (var hdrCamClamp = System.Text.Json.JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(5, new HDRCameraDevelopmentSettings(), useAi: false)))
        {
            Assert.Equal(4, hdrCamClamp.RootElement.GetProperty("camera_development").GetProperty("processing_version").GetInt32());
        }
        using (var hdrCamV3Off = System.Text.Json.JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(3, new HDRCameraDevelopmentSettings(), useAi: false, rawDetail: false)))
        {
            Assert.Equal(3, hdrCamV3Off.RootElement.GetProperty("camera_development").GetProperty("processing_version").GetInt32());
            Assert.False(hdrCamV3Off.RootElement.GetProperty("camera_development").TryGetProperty("raw_detail", out _));
        }
        using (var procOnly = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.ProcessingStateJson(4)))
        {
            Assert.Equal(4, procOnly.RootElement.GetProperty("processing").GetProperty("version").GetInt32());
        }
        using (var procOnlyClamp = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.ProcessingStateJson(5)))
        {
            Assert.Equal(4, procOnlyClamp.RootElement.GetProperty("processing").GetProperty("version").GetInt32());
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
