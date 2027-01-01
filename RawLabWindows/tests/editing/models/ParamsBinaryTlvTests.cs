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
        Assert.Equal(0, BinaryPrimitives.ReadUInt16LittleEndian(fullFrame.AsSpan(6, 2)));
        var fullCount = BinaryPrimitives.ReadUInt32LittleEndian(fullFrame.AsSpan(8, 4));
        var payloadBytes = BinaryPrimitives.ReadUInt32LittleEndian(fullFrame.AsSpan(12, 4));
        Assert.Equal((uint)(fullFrame.Length - ParamsBinaryTlv.FrameHeaderBytes), payloadBytes);
        Assert.True(fullCount > 40);

        var dragged = baseSettings.Clone();
        dragged.Set(Parameter.Exposure, 1.25);
        dragged.Hsl = dragged.Hsl.WithValue(0, 0, 14.0);
        var s1 = ParamsBinaryTlv.SdrSnapshot.FromSdr(dragged, isRaster: false);
        var patchFrame = s1.EncodeIncrementalPatch(s0);

        Assert.Equal(1, BinaryPrimitives.ReadUInt16LittleEndian(patchFrame.AsSpan(6, 2)));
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
        Assert.Equal(4, BinaryPrimitives.ReadUInt16LittleEndian(hdrFull.AsSpan(6, 2)));

        var editedHsl = new HslSettings();
        for (int i = 0; i < 8; i++)
            editedHsl = editedHsl.WithValue(0, i, 5.0 + i);
        var h1 = ParamsBinaryTlv.HdrSnapshot.FromHdr(baseHdr.WithColor(new HDRColorSettings { Hsl = editedHsl }));
        var hdrPatch = h1.EncodeIncrementalPatch(h0);

        Assert.Equal(5, BinaryPrimitives.ReadUInt16LittleEndian(hdrPatch.AsSpan(6, 2)));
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

        var v4On = new Adjustments { Processing = ProcessingIdentity.V4, ExposureMode = 1, RawDetail = true };
        var v4Off = new Adjustments { Processing = ProcessingIdentity.V4, ExposureMode = 1, RawDetail = false };
        var v3On = new Adjustments { Processing = ProcessingIdentity.V3, ExposureMode = 1 };

        var sV4On = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4On, isRaster: false);
        var sV4Off = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Off, isRaster: false);
        var sV3On = ParamsBinaryTlv.SdrSnapshot.FromSdr(v3On, isRaster: false);
        var sRasterOff = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Off, isRaster: true);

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

        var patchOnToOff = sV4Off.EncodeIncrementalPatch(sV4On);
        Assert.Equal(0u, ReadU32(patchOnToOff, ParamsBinaryTlv.Tag.RawDetail));

        var patchOffToOn = sV4On.EncodeIncrementalPatch(sV4Off);
        Assert.Equal(1u, ReadU32(patchOffToOn, ParamsBinaryTlv.Tag.RawDetail));

        var patchOffToV3 = sV3On.EncodeIncrementalPatch(sV4Off);
        Assert.Equal(3u, ReadU32(patchOffToV3, ParamsBinaryTlv.Tag.ProcessingVersion));
        Assert.Equal(1u, ReadU32(patchOffToV3, ParamsBinaryTlv.Tag.RawDetail));

        var hdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddU32(ParamsBinaryTlv.Tag.RawDetail, 0u));

        Assert.Equal((ushort)0x080F, (ushort)ParamsBinaryTlv.Tag.HdrCamDevRawDetail);
        Assert.True(ParamsBinaryTlv.IsHdrOnlyTag(ParamsBinaryTlv.Tag.HdrCamDevRawDetail));
        Assert.True(ParamsBinaryTlv.IsCamDevFieldTag(ParamsBinaryTlv.Tag.HdrCamDevRawDetail));
        var sdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Sdr);
        Assert.Throws<InvalidOperationException>(() => sdrFb.AddU32(ParamsBinaryTlv.Tag.HdrCamDevRawDetail, 0u));
        var camDevFalseFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        camDevFalseFb.AddBool(ParamsBinaryTlv.Tag.HdrCamDevPresent, false);
        Assert.Throws<InvalidOperationException>(() => camDevFalseFb.AddU32(ParamsBinaryTlv.Tag.HdrCamDevRawDetail, 0u));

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
        using (var hdrCamV5 = System.Text.Json.JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(5, new HDRCameraDevelopmentSettings(), useAi: false)))
        {
            Assert.Equal(5, hdrCamV5.RootElement.GetProperty("camera_development").GetProperty("processing_version").GetInt32());
        }
        using (var hdrCamClamp = System.Text.Json.JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(6, new HDRCameraDevelopmentSettings(), useAi: false)))
        {
            Assert.Equal(5, hdrCamClamp.RootElement.GetProperty("camera_development").GetProperty("processing_version").GetInt32());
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
        using (var procOnlyV5 = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.ProcessingStateJson(5)))
        {
            Assert.Equal(5, procOnlyV5.RootElement.GetProperty("processing").GetProperty("version").GetInt32());
        }
        using (var procOnlyClamp = System.Text.Json.JsonDocument.Parse(CanonicalEditRecipe.ProcessingStateJson(6)))
        {
            Assert.Equal(5, procOnlyClamp.RootElement.GetProperty("processing").GetProperty("version").GetInt32());
        }
    }

    [Fact]
    public void SdrAndHdrCaptureSharpeningV2EmitTlvTagsAndIncrementalPatches()
    {
        static uint ReadU32(byte[] frame, ParamsBinaryTlv.Tag tag) =>
            BinaryPrimitives.ReadUInt32LittleEndian(FindRecordPayload(frame, tag));
        static float ReadF32(byte[] frame, ParamsBinaryTlv.Tag tag) =>
            BinaryPrimitives.ReadSingleLittleEndian(FindRecordPayload(frame, tag));

        var v4Legacy = new Adjustments { Processing = ProcessingIdentity.V4 };
        var v4Auto = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = CaptureSharpeningSettings.AutoDefault };
        var v4Manual = new Adjustments
        {
            Processing = ProcessingIdentity.V4,
            CaptureSharpening = new CaptureSharpeningSettings(
                Enabled: true,
                RadiusMode: CaptureSharpeningRadiusMode.Manual,
                Radius: 1.25,
                ThresholdMode: CaptureSharpeningThresholdMode.Manual,
                Threshold: 35.0,
                Iterations: 6,
                AntiRinging: false,
                CornerBoost: 0.25)
        };

        var sLegacy = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Legacy, isRaster: false);
        var sAuto = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Auto, isRaster: false);
        var sManual = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Manual, isRaster: false);
        var sRaster = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4Manual, isRaster: true);

        var fullAuto = sAuto.EncodeFullSnapshot();
        Assert.Equal(27u, ReadU32(fullAuto, ParamsBinaryTlv.Tag.SchemaVersion));
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.RawDetail, ReadTags(fullAuto));
        Assert.Equal(v4Auto.CaptureSharpening.EncodeFlags(), ReadU32(fullAuto, ParamsBinaryTlv.Tag.CaptureSharpeningFlags));
        Assert.Equal(0.80f, ReadF32(fullAuto, ParamsBinaryTlv.Tag.CaptureSharpeningRadius));
        Assert.Equal(50.0f, ReadF32(fullAuto, ParamsBinaryTlv.Tag.CaptureSharpeningThreshold));
        Assert.Equal(3u, ReadU32(fullAuto, ParamsBinaryTlv.Tag.CaptureSharpeningIterations));
        Assert.Equal(0.0f, ReadF32(fullAuto, ParamsBinaryTlv.Tag.CaptureSharpeningCornerBoost));

        var fullRaster = sRaster.EncodeFullSnapshot();
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.CaptureSharpeningFlags, ReadTags(fullRaster));

        Assert.True(sManual.CanPatchFrom(sAuto));
        var patchAutoToManual = sManual.EncodeIncrementalPatch(sAuto);
        var manualTags = ReadTags(patchAutoToManual);
        Assert.Contains((ushort)ParamsBinaryTlv.Tag.CaptureSharpeningFlags, manualTags);
        Assert.Contains((ushort)ParamsBinaryTlv.Tag.CaptureSharpeningRadius, manualTags);
        Assert.Contains((ushort)ParamsBinaryTlv.Tag.CaptureSharpeningThreshold, manualTags);
        Assert.Contains((ushort)ParamsBinaryTlv.Tag.CaptureSharpeningIterations, manualTags);
        Assert.Contains((ushort)ParamsBinaryTlv.Tag.CaptureSharpeningCornerBoost, manualTags);
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.RawDetail, manualTags);
        Assert.Equal(v4Manual.CaptureSharpening.EncodeFlags(), ReadU32(patchAutoToManual, ParamsBinaryTlv.Tag.CaptureSharpeningFlags));
        Assert.Equal(1.25f, ReadF32(patchAutoToManual, ParamsBinaryTlv.Tag.CaptureSharpeningRadius));
        Assert.Equal(35.0f, ReadF32(patchAutoToManual, ParamsBinaryTlv.Tag.CaptureSharpeningThreshold));
        Assert.Equal(6u, ReadU32(patchAutoToManual, ParamsBinaryTlv.Tag.CaptureSharpeningIterations));
        Assert.Equal(0.25f, ReadF32(patchAutoToManual, ParamsBinaryTlv.Tag.CaptureSharpeningCornerBoost));

        var v4ManualDrag = v4Manual.Clone();
        v4ManualDrag.CaptureSharpening = v4Manual.CaptureSharpening with { Radius = 1.35 };
        var sManualDrag = ParamsBinaryTlv.SdrSnapshot.FromSdr(v4ManualDrag, isRaster: false);
        var dragPatch = sManualDrag.EncodeIncrementalPatch(sManual);
        Assert.Equal(new[] { (ushort)ParamsBinaryTlv.Tag.CaptureSharpeningRadius }, ReadTags(dragPatch));
        Assert.Equal(1.35f, ReadF32(dragPatch, ParamsBinaryTlv.Tag.CaptureSharpeningRadius));

        Assert.False(sLegacy.CanPatchFrom(sAuto));

        var sdrTags = new[]
        {
            ParamsBinaryTlv.Tag.CaptureSharpeningFlags,
            ParamsBinaryTlv.Tag.CaptureSharpeningRadius,
            ParamsBinaryTlv.Tag.CaptureSharpeningThreshold,
            ParamsBinaryTlv.Tag.CaptureSharpeningIterations,
            ParamsBinaryTlv.Tag.CaptureSharpeningCornerBoost
        };
        var hdrTags = new[]
        {
            ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningFlags,
            ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningRadius,
            ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningThreshold,
            ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningIterations,
            ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningCornerBoost
        };
        for (int i = 0; i < 5; i++)
        {
            Assert.Equal((ushort)(0x0015 + i), (ushort)sdrTags[i]);
            Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(sdrTags[i]));
            Assert.Equal((ushort)(0x0810 + i), (ushort)hdrTags[i]);
            Assert.True(ParamsBinaryTlv.IsHdrOnlyTag(hdrTags[i]));
            Assert.True(ParamsBinaryTlv.IsCamDevFieldTag(hdrTags[i]));
        }

        var hdrOnlyFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        Assert.Throws<InvalidOperationException>(() => hdrOnlyFb.AddU32(ParamsBinaryTlv.Tag.CaptureSharpeningFlags, 1u));
        hdrOnlyFb.AddBool(ParamsBinaryTlv.Tag.HdrCamDevPresent, true);
        ParamsBinaryTlv.AppendHdrCamDevCaptureSharpening(hdrOnlyFb, rawDetail: true, v4Manual.CaptureSharpening);
        var hdrCamFrame = hdrOnlyFb.Build();
        Assert.Equal(v4Manual.CaptureSharpening.EncodeFlags(), ReadU32(hdrCamFrame, ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningFlags));
        Assert.Equal(1.25f, ReadF32(hdrCamFrame, ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningRadius));
        Assert.Equal(35.0f, ReadF32(hdrCamFrame, ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningThreshold));
        Assert.Equal(6u, ReadU32(hdrCamFrame, ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningIterations));
        Assert.Equal(0.25f, ReadF32(hdrCamFrame, ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningCornerBoost));

        var sdrOnlyFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Sdr);
        Assert.Throws<InvalidOperationException>(() => sdrOnlyFb.AddU32(ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningFlags, 1u));

        var camDevFalseFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.IncrementalPatch, ParamsBinaryTlv.FrameMode.Hdr);
        camDevFalseFb.AddBool(ParamsBinaryTlv.Tag.HdrCamDevPresent, false);
        Assert.Throws<InvalidOperationException>(() => camDevFalseFb.AddU32(ParamsBinaryTlv.Tag.HdrCamDevCaptureSharpeningFlags, 1u));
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
