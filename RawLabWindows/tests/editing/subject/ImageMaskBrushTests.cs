using System.Text.Json;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class ImageMaskBrushTests
{
    private sealed record Brush(string Op, int[][] Strokes, double Opacity = 100, bool Enabled = true, bool Inverted = false);
    private sealed record Step(bool Erase, int Points, Brush[]? Brushes, bool Full = false);
    private sealed record Case(string Id, Step[] Steps, Brush[]? Brushes, bool Inverted = false);
    private sealed record Fixture(Case[] Cases);

    /// <summary>只盖住照片的一部分，漏抄范围的地方会被发现。</summary>
    internal static readonly LocalMaskRasterRect Part = new(0.25, 0.25, 0.75, 0.5);
    internal static readonly LocalMaskRasterParams Raster = new(3, 2, "eJxjcGj4L6AAAAaDAfA=", "apple-vision/subject/1", rect: Part);
    private static readonly LocalMaskComponent ImageMask = new(LocalMaskComponentKind.Raster, id: "image", raster: Raster);

    private static LocalMaskComponent Component(Brush brush, int index) => new(
        LocalMaskComponentKind.Brush, id: $"b{index}", op: Enum.Parse<LocalMaskOp>(brush.Op, ignoreCase: true),
        enabled: brush.Enabled, inverted: brush.Inverted, opacity: brush.Opacity,
        brush: new(brush.Strokes.SelectMany(entry => Enumerable.Repeat(
            new LocalMaskBrushStroke(Enumerable.Repeat(new LocalMaskPoint(0.5, 0.5), Math.Abs(entry[1])), erase: entry[1] < 0), entry[0]))));

    private static string Summary(IEnumerable<LocalMaskComponent> brushes) => string.Join("; ", brushes.Select(b =>
        $"{b.Op} {b.Enabled} {b.Inverted} {b.Opacity} [{string.Join(",", b.Brush!.Strokes.Select(s => s.Erase ? -s.Points.Count : s.Points.Count))}]"));

    private static LocalMaskBrushStroke Stroke(int points, bool erase = false) => new(
        Enumerable.Range(0, points).Select(i => new LocalMaskPoint(i % 2 == 0 ? 0.2 : 0.6, 0.2 + i / 6000.0)), radius: 0.01, erase: erase);

    /// <summary>同一份数据 Mac 也在跑：每一笔写进哪个画笔组件，两端必须相同。</summary>
    [Fact]
    public void StrokesFollowTheSharedRules()
    {
        var json = File.ReadAllText(Path.Combine(TestInputs.Repo(), "Shared", "fixtures", "image-mask-strokes-v1.json"));
        var fixture = JsonSerializer.Deserialize<Fixture>(json, new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.NotEmpty(fixture.Cases);
        foreach (var test in fixture.Cases)
        {
            var stack = new LocalMaskStackSettings([new LocalMaskLayer(id: "m", name: "S", inverted: test.Inverted,
                components: [ImageMask, .. (test.Brushes ?? []).Select(Component)])]);
            foreach (var (step, index) in test.Steps.Select((step, index) => (step, index)))
            {
                var label = $"{test.Id}, step {index}: ";
                var painted = LocalMaskBrushTarget.Paint(stack, 0, Stroke(step.Points, step.Erase));
                Assert.Equal(label + step.Full, label + LocalMaskBrushTarget.IsFull(stack, 0, step.Erase));
                Assert.Equal(label + step.Full, label + (painted == null));
                if (painted == null) continue;
                Assert.Equal(label + Summary(step.Brushes!.Select(Component)), label + Summary(painted.Layers[0].Components.Skip(1)));
                // 识别出来的数据一个字节都不变。
                Assert.Equal(ImageMask, painted.Layers[0].Components[0]);
                stack = painted;
            }
        }
    }

    [Fact]
    public void PointsOfEveryLayerShareOneBudget()
    {
        var full = Component(new("add", [[63, 512], [1, 510]]), 0);
        LocalMaskStackSettings Stack(int extra) => new([
            new LocalMaskLayer(id: "m", components: [ImageMask]),
            new LocalMaskLayer(id: "n", components: [full, Component(new("add", [[1, extra]]), 1)])]);

        Assert.True(LocalMaskBrushTarget.IsFull(Stack(1), 0, erase: false));
        Assert.Null(LocalMaskBrushTarget.Paint(Stack(1), 0, Stroke(1)));
        var points = new LocalMaskStackSettings([new LocalMaskLayer(id: "m", components: [ImageMask]), new LocalMaskLayer(id: "n", components: [full])]);
        Assert.Equal(2, Assert.Single(LocalMaskBrushTarget.Paint(points, 0, Stroke(40))!.Layers[0].Components[1].Brush!.Strokes).Points.Count);
    }

    [Fact]
    public void StrokesKeepTheBrushSettingsAndTheOtherLayers()
    {
        var other = new LocalMaskLayer(id: "n", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)]);
        var stack = new LocalMaskStackSettings([other, new LocalMaskLayer(id: "m", components: [ImageMask])]);
        var painted = LocalMaskBrushTarget.Paint(stack, 1, new([new(0.1, 0.2)], 0.03, 20, 70, 60, autoMask: true, erase: true))!;

        Assert.Equal(other, painted.Layers[0]);
        var brush = painted.Layers[1].Components[1];
        Assert.Equal(LocalMaskOp.Subtract, brush.Op);
        Assert.Equal(new LocalMaskBrushStroke([new(0.1, 0.2)], 0.03, 20, 70, 60, autoMask: true), Assert.Single(brush.Brush!.Strokes));
    }

    [Fact]
    public void FeatherOfAnImageMaskCanBeEdited()
    {
        var soft = ImageMask.With(raster: Raster with { Feather = 30 });
        Assert.Equal(new LocalMaskRasterParams(3, 2, Raster.Data, Raster.Source, 30, Part), soft.Raster);
        Assert.True(soft.IsValid);
        Assert.False(ImageMask.With(raster: Raster with { Feather = 101 }).IsValid);
        Assert.Equal(ImageMask, ImageMask.With(opacity: 100));
    }
}
