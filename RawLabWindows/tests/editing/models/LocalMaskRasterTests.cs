using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class LocalMaskRasterTests
{
    // zlib(b"\x00\x40\x80\xff\x10\x20")，3x2。
    private const string Data = "eJxjcGj4L6AAAAaDAfA=";

    private static LocalMaskRasterParams Raster(string data = Data, int width = 3, int height = 2, string? source = "apple-vision/subject/1") =>
        new(width, height, data, source);

    private static LocalMaskComponent Component(LocalMaskRasterParams raster, string id = "c1") =>
        new(LocalMaskComponentKind.Raster, id: id, raster: raster);

    private static LocalMaskStackSettings Stack(params LocalMaskComponent[] components) =>
        new([new LocalMaskLayer(id: "m", name: "S", components: components)]);

    private static LocalMaskStackSettings RoundTrip(LocalMaskStackSettings stack) =>
        JsonSerializer.Deserialize<LocalMaskStackSettings>(JsonSerializer.Serialize(stack))!;

    [Fact]
    public void ReadsTheContractObjectAndWritesItBackWithoutLoss()
    {
        const string wire = """
            {"layers":[{"id":"m","name":"S","enabled":true,"inverted":false,"amount":100,"components":[
            {"id":"c1","kind":"raster","op":"add","enabled":true,"inverted":false,"opacity":100,"raster":{
            "width":3,"height":2,"encoding":"zlib-r8","data":"eJxjcGj4L6AAAAaDAfA=","source":"apple-vision/subject/1"}}],"adjustments":{}}]}
            """;
        var decoded = JsonSerializer.Deserialize<LocalMaskStackSettings>(wire)!;
        Assert.Equal(Raster(), Assert.Single(Assert.Single(decoded.Layers).Components).Raster);

        var node = JsonNode.Parse(JsonSerializer.Serialize(decoded))!["layers"]![0]!["components"]![0]!.AsObject();
        Assert.Equal("raster", node["kind"]!.GetValue<string>());
        Assert.True(JsonNode.DeepEquals(
            JsonNode.Parse(wire)!["layers"]![0]!["components"]![0]!["raster"], node["raster"]));
        Assert.Equal(decoded, RoundTrip(decoded));

        var anonymous = RoundTrip(Stack(Component(Raster(source: null))));
        Assert.Null(anonymous.Layers[0].Components[0].Raster!.Source);
        Assert.DoesNotContain("source", JsonSerializer.Serialize(anonymous));
        Assert.DoesNotContain("\"feather\":12.5", JsonSerializer.Serialize(anonymous));

        var soft = Stack(Component(new LocalMaskRasterParams(3, 2, Data, "s/1", 12.5)));
        Assert.Equal(12.5, RoundTrip(soft).Layers[0].Components[0].Raster!.Feather);
        Assert.Equal(soft, RoundTrip(soft));
        Assert.NotEqual(soft, Stack(Component(Raster(source: "s/1"))));
        Assert.False(new LocalMaskRasterParams(3, 2, Data, null, -1).IsValid || new LocalMaskRasterParams(3, 2, Data, null, 100.5).IsValid);

        var part = Stack(Component(new LocalMaskRasterParams(3, 2, Data, null, 12.5, new(0.1, 1.0 / 3, 0.123456789012345, 1))));
        Assert.Equal(part, RoundTrip(part));
        Assert.NotEqual(part, Stack(Component(new LocalMaskRasterParams(3, 2, Data, null, 12.5))));
        Assert.Contains("\"rect\":[0.1,0.3333333333333333,0.123456789012345,1]", JsonSerializer.Serialize(part));
        Assert.DoesNotContain("rect", JsonSerializer.Serialize(Stack(Component(new LocalMaskRasterParams(3, 2, Data, rect: new(0, 0, 1, 1))))));
        Assert.Equal(part, new Adjustments { LocalMasks = part }.Capture().Restore().LocalMasks);

        var plus = string.Concat(Enumerable.Repeat("A+/9", 1000));
        Assert.Contains(plus, JsonSerializer.Serialize(Stack(Component(Raster(plus)))));
    }

    [Fact]
    public void ComponentEditsKeepTheRasterAndEqualityTracksItsData()
    {
        var original = Component(Raster());
        var edited = original.With(op: LocalMaskOp.Subtract, enabled: false, inverted: true, opacity: 40.0);
        Assert.Same(original.Raster, edited.Raster);
        Assert.True(edited.IsValid);
        Assert.Equal(Stack(edited), RoundTrip(Stack(edited)));
        Assert.NotEqual(original, Component(Raster("eJxjcGj4L6AAAAaDAfB=")));
        Assert.Equal(original.GetHashCode(), Component(Raster()).GetHashCode());

        var settings = new Adjustments { LocalMasks = Stack(edited) };
        Assert.Equal(settings.LocalMasks, settings.Capture().Restore().LocalMasks);
    }

    [Fact]
    public void Schema28IsUsedOnlyWhenARasterComponentIsPresent()
    {
        static int Schema(Adjustments settings, bool isRaster) =>
            JsonNode.Parse(CanonicalEditRecipe.Encode(settings, isRaster))!["schema_version"]!.GetValue<int>();
        var masked = new Adjustments { ExposureMode = 1, LocalMasks = Stack(Component(Raster()).With(enabled: false)) };
        foreach (var isRaster in new[] { false, true })
        {
            Assert.Equal(28, Schema(masked, isRaster));
            Assert.Equal(28u, ParamsBinaryTlv.SdrSnapshot.FromSdr(masked, isRaster).SchemaVersion);
        }

        var brush = new Adjustments { ExposureMode = 1, LocalMasks = Stack(new LocalMaskComponent(LocalMaskComponentKind.Brush, id: "c1")) };
        Assert.Equal(22, Schema(brush, false));
        Assert.Equal(22u, ParamsBinaryTlv.SdrSnapshot.FromSdr(brush, isRaster: false).SchemaVersion);
        Assert.DoesNotContain("raster", JsonSerializer.Serialize(brush.LocalMasks));
    }

    [Fact]
    public void Rfb1PayloadMatchesTheHandWrittenContractBytes()
    {
        static byte[] Encoded(LocalMaskRasterRect? rect)
        {
            var comp = new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c1", op: LocalMaskOp.Intersect,
                enabled: true, inverted: true, opacity: 50.0, raster: new LocalMaskRasterParams(1536, 1024, "AQ+/Zg==", "s/1", 12.5, rect));
            var settings = new Adjustments { LocalMasks = Stack(comp) };
            return Payload(ParamsBinaryTlv.SdrSnapshot.FromSdr(settings, isRaster: false).EncodeFullSnapshot(), 0x0A00);
        }
        var expected = Convert.FromHexString(string.Concat("""
            01000000  01000000
            01000000 6D  01000000 53  01  0000C842  01000000
            02000000 6331  06000000  02000000  03  00004842
            00060000  00040000  00004841  00000000 00000000 0000803F 0000803F
            03000000 732F31
            08000000 41512B2F5A673D3D
            """.Where(c => !char.IsWhiteSpace(c))) + new string('0', 17 * 8));
        Assert.Equal(Convert.ToHexString(expected), Convert.ToHexString(Encoded(null)));
        Convert.FromHexString("0000803E0000003F0000403F0000803F").CopyTo(expected, 58);
        Assert.Equal(Convert.ToHexString(expected), Convert.ToHexString(Encoded(new(0.25, 0.5, 0.75, 1))));
    }

    private static byte[] Payload(byte[] frame, ushort wanted)
    {
        for (var offset = 16; offset < frame.Length;)
        {
            var length = BitConverter.ToInt32(frame, offset + 4);
            if (BitConverter.ToUInt16(frame, offset) == wanted) return frame.AsSpan(offset + 8, length).ToArray();
            offset += 8 + length;
        }
        throw new InvalidOperationException("Record not found");
    }

    [Fact]
    public void AcceptsTheContractLimitsAndRejectsOneStepBeyondThem()
    {
        var largest = new string('A', 262_144);
        Assert.True(Raster(largest, 2048, 2048).IsValid);
        Assert.True(Raster(source: new string('s', 64)).IsValid);
        LocalMaskRasterParams[] invalid =
        [
            Raster(new string('A', 262_148)), Raster(width: 2049), Raster(height: 0), Raster(""), Raster("AAA"),
            Raster("AA A"), Raster("A==="), Raster("AA=A"), Raster("AA-_"), Raster(source: new string('s', 65)), Raster(source: "主体")
        ];
        Assert.All(invalid, r => Assert.Throws<InvalidDataException>(r.Validate));
        Assert.False(new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c1").IsValid);
        foreach (var edge in new[] { double.NaN, double.PositiveInfinity })
            Assert.False(new LocalMaskRasterParams(3, 2, Data, rect: new(0, 0, edge, 1)).IsValid);

        var rest = new string('A', 655_360 - 2 * 262_144);
        var a = Component(Raster(largest), "a");
        var b = Component(Raster(largest), "b");
        var fullStack = Stack(a, b, Component(Raster(rest), "c"));
        Assert.True(fullStack.IsValid);
        Assert.False(Stack(a, b, Component(Raster(rest + "AAAA"), "c")).IsValid);
        var frame = ParamsBinaryTlv.SdrSnapshot.FromSdr(new Adjustments { LocalMasks = fullStack }, isRaster: false).EncodeFullSnapshot();
        Assert.InRange(frame.Length, 655_360, ParamsBinaryTlv.MaxFrameBytes);

        var pixels = Raster(width: 2048, height: 2048);
        Assert.True(Stack(Component(pixels, "a"), Component(pixels, "b")).IsValid);
        Assert.False(Stack(Component(pixels, "a"), Component(pixels, "b"), Component(Raster(width: 1, height: 1), "c")).IsValid);
    }

    [Theory]
    [InlineData("encoding", "\"raw\"")]
    [InlineData("future", "1")]
    [InlineData("width", "1.5")]
    [InlineData("width", "\"3\"")]
    [InlineData("data", "null")]
    [InlineData("rect", "null")]
    [InlineData("rect", "[0,0,1]")]
    [InlineData("rect", "[0,0,1,1,1]")]
    [InlineData("rect", "[\"0\",0,1,1]")]
    [InlineData("rect", "[0.5,0,0.5,1]")]
    [InlineData("rect", "[0,0.5,1,0.5]")]
    [InlineData("rect", "[0.6,0,0.4,1]")]
    [InlineData("rect", "[0,0.6,1,0.4]")]
    [InlineData("rect", "[-0.1,0,1,1]")]
    [InlineData("rect", "[0,0,1,1.5]")]
    [InlineData("rect", "[0,0,1e-6,1]")]
    [InlineData("rect", "[0.5,0,0.5000000001,1]")]
    public void RejectsRasterObjectsOutsideTheContract(string key, string json)
    {
        var node = JsonNode.Parse(JsonSerializer.Serialize(Stack(Component(Raster()))))!;
        node["layers"]![0]!["components"]![0]!["raster"]![key] = JsonNode.Parse(json);
        Assert.Throws<InvalidDataException>(() => JsonSerializer.Deserialize<LocalMaskStackSettings>(node.ToJsonString()));
    }
}
