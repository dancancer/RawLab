using System.Text;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class LocalMaskLayerOperationsTests
{
    private static LocalMaskRasterParams MakeRaster(int width = 16, int height = 16, int dataCount = 12) =>
        new(width, height, new string('A', dataCount), "test");

    private static LocalMaskLayer MakeLayer(
        string id,
        string name,
        bool enabled = true,
        bool inverted = false,
        double amount = 80,
        double exposureEv = 1.25,
        LocalMaskComponent[]? components = null)
    {
        var comps = components ??
        [
            new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: $"{id}-c1", op: LocalMaskOp.Add),
            new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: $"{id}-c2", op: LocalMaskOp.Subtract)
        ];
        return new LocalMaskLayer(
            id: id,
            name: name,
            enabled: enabled,
            inverted: inverted,
            amount: amount,
            components: comps,
            adjustments: new LocalMaskAdjustments(ExposureEv: exposureEv, Saturation: 0.2));
    }

    [Fact]
    public void DuplicatedNameClampsBaseAndPreservesSuffixForAsciiCjkAndEmoji()
    {
        Assert.Equal("主体 副本", LocalMaskLayerOperations.DuplicatedName("主体", "副本"));
        Assert.Equal("Subject copy", LocalMaskLayerOperations.DuplicatedName("Subject", "copy"));
        Assert.Equal("副本", LocalMaskLayerOperations.DuplicatedName("", "副本"));
        Assert.Equal("主体 副本", LocalMaskLayerOperations.DuplicatedName("\t主体\n", "副本"));

        var longAscii = new string('a', LocalMaskLimits.MaxNameUtf8Bytes);
        var asciiResult = LocalMaskLayerOperations.DuplicatedName(longAscii, "copy");
        Assert.EndsWith(" copy", asciiResult);
        Assert.True(Encoding.UTF8.GetByteCount(asciiResult) <= LocalMaskLimits.MaxNameUtf8Bytes);
        Assert.True(LocalMaskValidation.IsValidUtf8Label(asciiResult, LocalMaskLimits.MaxNameUtf8Bytes));

        var longCjk = new string('光', 50);
        var cjkResult = LocalMaskLayerOperations.DuplicatedName(longCjk, "副本");
        Assert.EndsWith(" 副本", cjkResult);
        Assert.True(Encoding.UTF8.GetByteCount(cjkResult) <= LocalMaskLimits.MaxNameUtf8Bytes);
        Assert.DoesNotContain('\uFFFD', cjkResult);

        var longEmoji = string.Concat(Enumerable.Repeat("🌅", 40));
        var emojiResult = LocalMaskLayerOperations.DuplicatedName(longEmoji, "副本");
        Assert.EndsWith(" 副本", emojiResult);
        Assert.True(Encoding.UTF8.GetByteCount(emojiResult) <= LocalMaskLimits.MaxNameUtf8Bytes);
        Assert.DoesNotContain('\uFFFD', emojiResult);
        Assert.True(LocalMaskValidation.IsValidUtf8Label(emojiResult, LocalMaskLimits.MaxNameUtf8Bytes));
    }

    [Fact]
    public void DuplicateLayerInsertsAfterOriginalWithFreshIdsAndPreservesState()
    {
        var first = MakeLayer("l1", "主体", enabled: false, inverted: true, amount: 65, exposureEv: -1.5);
        var second = MakeLayer("l2", "天空");
        var stack = new LocalMaskStackSettings([first, second]);

        var counter = 0;
        var ok = stack.TryDuplicateLayer("l1", invert: false, copySuffix: "副本", out var duplicated, out _, makeId: () => $"new-{++counter}");
        Assert.True(ok);
        Assert.NotNull(duplicated);
        Assert.Equal(1, duplicated!.Index);
        Assert.Equal(3, duplicated.Stack.Layers.Count);
        Assert.Equal(first, duplicated.Stack.Layers[0]);
        Assert.Equal(duplicated.Layer, duplicated.Stack.Layers[1]);
        Assert.Equal(second, duplicated.Stack.Layers[2]);

        var copy = duplicated.Layer;
        Assert.Equal("new-1", copy.Id);
        Assert.Equal("主体 副本", copy.Name);
        Assert.Equal(first.Enabled, copy.Enabled);
        Assert.Equal(first.Inverted, copy.Inverted);
        Assert.Equal(first.Amount, copy.Amount);
        Assert.Equal(first.Adjustments, copy.Adjustments);
        Assert.Equal(["new-2", "new-3"], copy.Components.Select(c => c.Id).ToArray());
        Assert.True(duplicated.Stack.IsValid);

        // 原名为空时使用界面上显示的默认名。
        var unnamed = new LocalMaskStackSettings([MakeLayer("u1", "")]);
        Assert.True(unnamed.TryDuplicateLayer("u1", invert: false, copySuffix: "副本", out var namedCopy, out _, fallbackName: i => $"图层 {i + 1}"));
        Assert.Equal("图层 1 副本", namedCopy!.Layer.Name);
    }

    [Fact]
    public void DuplicateAndInvertFlipsInvertedZeroesAdjustmentsAndResetsAmount()
    {
        var original = MakeLayer("l1", "Subject", enabled: true, inverted: false, amount: 42, exposureEv: 2.0);
        var stack = new LocalMaskStackSettings([original]);

        Assert.True(stack.TryDuplicateLayer("l1", invert: true, copySuffix: "copy", out var duplicated, out _));
        Assert.Equal(1, duplicated!.Index);
        Assert.Equal("Subject copy", duplicated.Layer.Name);
        Assert.True(duplicated.Layer.Inverted);
        Assert.Equal(100.0, duplicated.Layer.Amount);
        Assert.Equal(new LocalMaskAdjustments(), duplicated.Layer.Adjustments);
        Assert.NotEqual(original.Id, duplicated.Layer.Id);
        Assert.Empty(duplicated.Layer.Components.Select(c => c.Id).Intersect(original.Components.Select(c => c.Id)));

        // 对已经反转的图层再次复制并反转，应翻回非反转。
        Assert.True(duplicated.Stack.TryDuplicateLayer(duplicated.Layer.Id, invert: true, copySuffix: "copy", out var flippedBack, out _));
        Assert.Equal(2, flippedBack!.Index);
        Assert.False(flippedBack.Layer.Inverted);
        Assert.Equal(100.0, flippedBack.Layer.Amount);
        Assert.Equal(new LocalMaskAdjustments(), flippedBack.Layer.Adjustments);
    }

    [Fact]
    public void DuplicateRespectsLayerLimitAndRasterAndBrushBudgets()
    {
        var fullLayers = Enumerable.Range(0, LocalMaskLimits.MaxLayers).Select(i => MakeLayer($"l{i}", $"L{i}"));
        var fullStack = new LocalMaskStackSettings(fullLayers);
        Assert.False(fullStack.TryDuplicateLayer("l0", invert: false, copySuffix: "副本", out _, out var limitFailure));
        Assert.Equal(LocalMaskDuplicateFailure.LayerLimitReached, limitFailure);
        Assert.False(fullStack.TryDuplicateLayer("missing", invert: false, copySuffix: "副本", out _, out var missingFailure));
        Assert.Equal(LocalMaskDuplicateFailure.LayerNotFound, missingFailure);

        // 图像蒙版像素总量上限：2 × 2048×2048 = 8,388,608，再复制必须拒绝。
        var bigRaster = MakeRaster(2048, 2048, 64);
        var rasterFull = new LocalMaskStackSettings([
            new LocalMaskLayer(id: "ra", name: "A", components: [new(LocalMaskComponentKind.Raster, id: "ca", raster: bigRaster)]),
            new LocalMaskLayer(id: "rb", name: "B", components: [new(LocalMaskComponentKind.Raster, id: "cb", raster: bigRaster)])
        ]);
        Assert.True(rasterFull.IsValid);
        Assert.False(rasterFull.TryDuplicateLayer("ra", invert: false, copySuffix: "副本", out _, out var pixelFailure));
        Assert.Equal(LocalMaskDuplicateFailure.StackBudgetExceeded, pixelFailure);
        Assert.False(rasterFull.TryDuplicateLayer("ra", invert: true, copySuffix: "副本", out _, out var pixelInvertFailure));
        Assert.Equal(LocalMaskDuplicateFailure.StackBudgetExceeded, pixelInvertFailure);

        // 图像蒙版数据长度上限：2 × 250KB 合法，3 份超过 655,360 字节。
        var heavyRaster = MakeRaster(64, 64, 250_000);
        var heavyStack = new LocalMaskStackSettings([
            new LocalMaskLayer(id: "ha", name: "HA", components: [new(LocalMaskComponentKind.Raster, id: "hca", raster: heavyRaster)]),
            new LocalMaskLayer(id: "hb", name: "HB", components: [new(LocalMaskComponentKind.Raster, id: "hcb", raster: heavyRaster)])
        ]);
        Assert.True(heavyStack.IsValid);
        Assert.False(heavyStack.TryDuplicateLayer("ha", invert: false, copySuffix: "副本", out _, out var bytesFailure));
        Assert.Equal(LocalMaskDuplicateFailure.StackBudgetExceeded, bytesFailure);

        // 画笔点数总量上限：单层 33 × 512 = 16,896 点合法，复制后 33,792 > 32,768 必须拒绝。
        var stroke = new LocalMaskBrushStroke(Enumerable.Repeat(new LocalMaskPoint(0.5, 0.5), 512));
        var heavyBrush = new LocalMaskComponent(LocalMaskComponentKind.Brush, id: "bc", brush: new(Enumerable.Repeat(stroke, 33)));
        var brushStack = new LocalMaskStackSettings([new LocalMaskLayer(id: "b1", name: "Brush", components: [heavyBrush])]);
        Assert.True(brushStack.IsValid);
        Assert.False(brushStack.TryDuplicateLayer("b1", invert: false, copySuffix: "副本", out _, out var brushFailure));
        Assert.Equal(LocalMaskDuplicateFailure.StackBudgetExceeded, brushFailure);
    }

    [Fact]
    public void IsolatingLayerKeepsOnlyTargetEnablesDisabledAndPreservesGlobalAdjustments()
    {
        var l1 = MakeLayer("l1", "主体", enabled: true, exposureEv: 1.0);
        var l2 = MakeLayer("l2", "背景", enabled: false, inverted: true, exposureEv: -2.0);
        var settings = new Adjustments();
        settings.Set(Parameter.Exposure, 0.5);
        settings.Set(Parameter.Contrast, 1.2);
        settings.LocalMasks = new LocalMaskStackSettings([l1, l2]);

        var isolated = settings.IsolatingMaskLayer("l2");
        Assert.Equal(0.5, isolated[Parameter.Exposure]);
        Assert.Equal(1.2, isolated[Parameter.Contrast]);
        var only = Assert.Single(isolated.LocalMasks.Layers);
        Assert.Equal("l2", only.Id);
        Assert.True(only.Enabled);
        Assert.True(only.Inverted);
        Assert.Equal(-2.0, only.Adjustments.ExposureEv);
        // 原设置不被修改。
        Assert.Equal(2, settings.LocalMasks.Layers.Count);
        Assert.False(settings.LocalMasks.Layers[1].Enabled);

        // 不存在的图层和 HDR 模式保持原样。
        Assert.Null(settings.LocalMasks.IsolatingLayer("unknown"));
        Assert.Same(settings, settings.IsolatingMaskLayer("unknown"));
        var hdrSettings = settings.Clone();
        hdrSettings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
        Assert.Same(hdrSettings, hdrSettings.IsolatingMaskLayer("l1"));
    }
}
