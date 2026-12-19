using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Text;
using System.Text.Json;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class CameraInputProfileProtocolTests
{
    private static readonly string ValidSha = new('b', 64);

    private sealed record ParsedRecord(ushort Tag, byte ValueType, byte Flags, byte[] Payload);

    private static List<ParsedRecord> ParseRecords(byte[] frame)
    {
        Assert.True(frame.Length >= ParamsBinaryTlv.FrameHeaderBytes);
        Assert.Equal((byte)'R', frame[0]);
        Assert.Equal((byte)'F', frame[1]);
        Assert.Equal((byte)'B', frame[2]);
        Assert.Equal((byte)'1', frame[3]);
        var count = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(8, 4));
        var payloadBytes = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(12, 4));
        Assert.Equal((uint)(frame.Length - ParamsBinaryTlv.FrameHeaderBytes), payloadBytes);
        var result = new List<ParsedRecord>((int)count);
        var offset = ParamsBinaryTlv.FrameHeaderBytes;
        for (uint i = 0; i < count; i++)
        {
            var tag = BinaryPrimitives.ReadUInt16LittleEndian(frame.AsSpan(offset, 2));
            var valueType = frame[offset + 2];
            var flags = frame[offset + 3];
            var len = BinaryPrimitives.ReadInt32LittleEndian(frame.AsSpan(offset + 4, 4));
            offset += 8;
            var data = frame.AsSpan(offset, len).ToArray();
            offset += len;
            result.Add(new ParsedRecord(tag, valueType, flags, data));
        }
        Assert.Equal(frame.Length, offset);
        return result;
    }

    private static uint U32(ParsedRecord rec) => BinaryPrimitives.ReadUInt32LittleEndian(rec.Payload);

    [Fact]
    public void CanonicalEditRecipeEmitsSchemaV25NormalizesX3fModeAndPreservesNonWp4()
    {
        var baseline = new Adjustments { Processing = ProcessingIdentity.V4, X3fMode = X3fMode.Normal };
        var baselineJson = CanonicalEditRecipe.EncodeState(baseline, isRaster: false);
        using (var doc = JsonDocument.Parse(baselineJson))
        {
            Assert.NotEqual(25, doc.RootElement.GetProperty("schema_version").GetInt32());
            Assert.Equal("normal-v1", doc.RootElement.GetProperty("x3f_mode").GetString());
            Assert.False(doc.RootElement.GetProperty("edits").TryGetProperty("input_profile", out _));
        }

        var dcp = new CameraInputProfileSettings
        {
            Source = CameraInputProfileSources.DcpFile,
            Sha256 = ValidSha,
            ProfileName = "My DCP",
            UniqueCameraModel = "Test Camera",
            HueSatMap = true,
            LookTable = false,
            ToneCurve = true,
        };
        var withDcp = baseline.Clone();
        withDcp.InputProfile = dcp;
        var dcpPath = $"/profiles/{ValidSha}.dcp";
        var dcpJson = CanonicalEditRecipe.EncodeState(withDcp, isRaster: false, inputProfilePath: dcpPath);
        using (var doc = JsonDocument.Parse(dcpJson))
        {
            Assert.Equal(25, doc.RootElement.GetProperty("schema_version").GetInt32());
            Assert.Equal("legacy", doc.RootElement.GetProperty("x3f_mode").GetString());
            var ip = doc.RootElement.GetProperty("edits").GetProperty("input_profile");
            Assert.Equal("dcp_file", ip.GetProperty("source").GetString());
            Assert.Equal(dcpPath, ip.GetProperty("path").GetString());
            Assert.Equal(ValidSha, ip.GetProperty("sha256").GetString());
            Assert.True(ip.GetProperty("hue_sat_map").GetBoolean());
            Assert.False(ip.GetProperty("look_table").GetBoolean());
            Assert.True(ip.GetProperty("tone_curve").GetBoolean());
        }

        var dng = new CameraInputProfileSettings
        {
            Source = CameraInputProfileSources.DngEmbedded,
            DngProfileIndex = 2,
            HueSatMap = false,
            LookTable = true,
            ToneCurve = false,
        };
        var withDng = baseline.Clone();
        withDng.InputProfile = dng;
        var dngJson = CanonicalEditRecipe.EncodeState(withDng, isRaster: false);
        using (var doc = JsonDocument.Parse(dngJson))
        {
            Assert.Equal(25, doc.RootElement.GetProperty("schema_version").GetInt32());
            Assert.Equal("legacy", doc.RootElement.GetProperty("x3f_mode").GetString());
            var ip = doc.RootElement.GetProperty("edits").GetProperty("input_profile");
            Assert.Equal("dng_embedded", ip.GetProperty("source").GetString());
            Assert.Equal(2, ip.GetProperty("dng_profile_index").GetInt32());
            Assert.False(ip.TryGetProperty("path", out _));
        }
    }

    [Fact]
    public void ParamsBinaryTlvFullSnapshotAndIncrementalTransitions()
    {
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.InputProfileSource));
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.InputProfilePath));
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.InputProfileDngIndex));
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.InputProfileFlags));

        var baseSettings = new Adjustments { Processing = ProcessingIdentity.V4, X3fMode = X3fMode.Normal };
        var sBase = ParamsBinaryTlv.SdrSnapshot.FromSdr(baseSettings, isRaster: false);

        var dcp = new CameraInputProfileSettings
        {
            Source = CameraInputProfileSources.DcpFile,
            Sha256 = ValidSha,
            ProfileName = "My DCP",
            HueSatMap = true,
            LookTable = true,
            ToneCurve = false,
        };
        var dcpSettings = baseSettings.Clone();
        dcpSettings.InputProfile = dcp;
        var dcpPath = $"/profiles/{ValidSha}.dcp";
        var sDcp = ParamsBinaryTlv.SdrSnapshot.FromSdr(dcpSettings, isRaster: false, inputProfilePath: dcpPath);

        // Full snapshot includes SchemaVersion=25, X3fMode=0, and tags 0x000E..0x0014
        var fullByTag = new Dictionary<ushort, ParsedRecord>();
        foreach (var rec in ParseRecords(sDcp.EncodeFullSnapshot()))
            fullByTag[rec.Tag] = rec;
        Assert.Equal(25u, U32(fullByTag[(ushort)ParamsBinaryTlv.Tag.SchemaVersion]));
        Assert.Equal(0u, U32(fullByTag[(ushort)ParamsBinaryTlv.Tag.X3fMode]));
        Assert.Equal(1u, U32(fullByTag[(ushort)ParamsBinaryTlv.Tag.InputProfileSource]));
        Assert.Equal(dcpPath, Encoding.UTF8.GetString(fullByTag[(ushort)ParamsBinaryTlv.Tag.InputProfilePath].Payload));
        Assert.Equal(ValidSha, Encoding.UTF8.GetString(fullByTag[(ushort)ParamsBinaryTlv.Tag.InputProfileSha256].Payload));
        Assert.Equal(3u, U32(fullByTag[(ushort)ParamsBinaryTlv.Tag.InputProfileFlags]));

        // 0 -> 1
        var p0to1 = new Dictionary<ushort, ParsedRecord>();
        foreach (var rec in ParseRecords(sDcp.EncodeIncrementalPatch(sBase)))
            p0to1[rec.Tag] = rec;
        Assert.Equal(25u, U32(p0to1[(ushort)ParamsBinaryTlv.Tag.SchemaVersion]));
        Assert.Equal(0u, U32(p0to1[(ushort)ParamsBinaryTlv.Tag.X3fMode]));
        Assert.Equal(1u, U32(p0to1[(ushort)ParamsBinaryTlv.Tag.InputProfileSource]));
        Assert.Equal(dcpPath, Encoding.UTF8.GetString(p0to1[(ushort)ParamsBinaryTlv.Tag.InputProfilePath].Payload));

        // Flag-only toggle emits only InputProfileFlags
        var dcpCurve = dcpSettings.Clone();
        dcpCurve.InputProfile = dcp with { ToneCurve = true };
        var sDcpCurve = ParamsBinaryTlv.SdrSnapshot.FromSdr(dcpCurve, isRaster: false, inputProfilePath: dcpPath);
        var pFlag = ParseRecords(sDcpCurve.EncodeIncrementalPatch(sDcp));
        Assert.Single(pFlag);
        Assert.Equal((ushort)ParamsBinaryTlv.Tag.InputProfileFlags, pFlag[0].Tag);
        Assert.Equal(7u, U32(pFlag[0]));

        // 1 -> 2 clears InputProfilePath via null flag and emits InputProfileDngIndex
        var dngSettings = baseSettings.Clone();
        dngSettings.InputProfile = new CameraInputProfileSettings
        {
            Source = CameraInputProfileSources.DngEmbedded,
            DngProfileIndex = 4,
            HueSatMap = true,
            LookTable = true,
            ToneCurve = true,
        };
        var sDng = ParamsBinaryTlv.SdrSnapshot.FromSdr(dngSettings, isRaster: false);
        var p1to2 = new Dictionary<ushort, ParsedRecord>();
        foreach (var rec in ParseRecords(sDng.EncodeIncrementalPatch(sDcpCurve)))
            p1to2[rec.Tag] = rec;
        Assert.Equal(2u, U32(p1to2[(ushort)ParamsBinaryTlv.Tag.InputProfileSource]));
        Assert.Equal(4u, U32(p1to2[(ushort)ParamsBinaryTlv.Tag.InputProfileDngIndex]));
        Assert.Equal(ParamsBinaryTlv.FlagIsNull, p1to2[(ushort)ParamsBinaryTlv.Tag.InputProfilePath].Flags & ParamsBinaryTlv.FlagIsNull);

        // 2 -> 1 sets Source=1, Path, Sha256
        var p2to1 = new Dictionary<ushort, ParsedRecord>();
        foreach (var rec in ParseRecords(sDcpCurve.EncodeIncrementalPatch(sDng)))
            p2to1[rec.Tag] = rec;
        Assert.Equal(1u, U32(p2to1[(ushort)ParamsBinaryTlv.Tag.InputProfileSource]));
        Assert.Equal(dcpPath, Encoding.UTF8.GetString(p2to1[(ushort)ParamsBinaryTlv.Tag.InputProfilePath].Payload));
        Assert.Equal(ValidSha, Encoding.UTF8.GetString(p2to1[(ushort)ParamsBinaryTlv.Tag.InputProfileSha256].Payload));

        // !=0 -> 0 resets InputProfileSource=0 and restores SchemaVersion & X3fMode
        var p1to0 = new Dictionary<ushort, ParsedRecord>();
        foreach (var rec in ParseRecords(sBase.EncodeIncrementalPatch(sDcp)))
            p1to0[rec.Tag] = rec;
        Assert.Equal(0u, U32(p1to0[(ushort)ParamsBinaryTlv.Tag.InputProfileSource]));
        Assert.Equal(1u, U32(p1to0[(ushort)ParamsBinaryTlv.Tag.X3fMode]));
        Assert.False(p1to0.ContainsKey((ushort)ParamsBinaryTlv.Tag.InputProfilePath));
    }
}
