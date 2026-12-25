using System.Runtime.InteropServices;
using System.Text.Json;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
public sealed class SubjectMaskPictureTests
{
    private sealed record LensMark(bool Distortion, bool AutoCrop, string? Profile, double? FocalLength, double? CropFactor, string Mark);
    private sealed record LensMarks(LensMark[] Cases);

    [Fact]
    [Trait("Category", "Model")]
    public void ThePictureKeepsLensCorrectionAndDropsLooksCropAndDenoise()
    {
        var lens = new LensSettings(Distortion: true, Vignetting: true);
        var heal = new SpotHealSettings([new SpotHealItem(id: "spot", target: new(0.3, 0.3))]);
        var settings = new Adjustments
        {
            Lens = lens, SpotHeal = heal, X3fMode = X3fMode.Legacy,
            Geometry = new(QuarterTurns: 1, StraightenDegrees: 3.5),
            Denoise = new(Enabled: true, Luma: 35),
            AIDenoiseEnabled = true, DisplayChromaDenoise = 2, OpticalDiffusionJson = "{}",
            BwMixer = new() { Enabled = true, Mixer = new(Red: 60) },
            LocalMasks = new([new LocalMaskLayer(id: "m", components: [new(LocalMaskComponentKind.Raster, raster: ImageMaskBrushTests.Raster)])])
        };
        settings.Set(Parameter.Exposure, 0.7);
        settings.Set(Parameter.Contrast, 1.6);

        var picture = CanonicalEditRecipe.SubjectPictureSettings(settings, isRaster: false);
        Assert.Equal((lens, heal, X3fMode.Legacy, 0.7), (picture.Lens, picture.SpotHeal, picture.X3fMode, picture[Parameter.Exposure]));
        Assert.Equal((new GeometrySettings(), new DenoiseSettings(), false, 0, null), (picture.Geometry, picture.Denoise, picture.AIDenoiseEnabled, picture.DisplayChromaDenoise, picture.OpticalDiffusionJson));
        Assert.True(picture.LocalMasks.IsDefault && !picture.BwMixer.Enabled);
        Assert.Equal(1.0, picture[Parameter.Contrast]);
        Assert.True(settings.AIDenoiseEnabled && settings.Geometry.QuarterTurns == 1);
    }

    [Fact]
    [Trait("Category", "Native")]
    public void LensMarksAreTheSameOnEveryPlatform()
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        var json = File.ReadAllText(Path.Combine(TestInputs.Repo(), "Shared", "fixtures", "subject-lens-marks-v1.json"));
        var fixture = JsonSerializer.Deserialize<LensMarks>(json, new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.NotEmpty(fixture.Cases);
        foreach (var test in fixture.Cases)
        {
            var settings = new Adjustments
            {
                Lens = new LensSettings(Distortion: test.Distortion, AutoCrop: test.AutoCrop, Manual: test.Profile != null, ProfileId: test.Profile,
                    FocalLength: test.FocalLength, CropFactor: test.CropFactor)
            };
            Assert.Equal(test.Mark, SubjectMaskLensMark.Of(settings, "photo.arw"));
            // 镜头校正对这些照片不起作用，改了开关画面也不动。
            Assert.Equal(";lens=off", SubjectMaskLensMark.Of(settings, "photo.jpg"));
            settings.X3fMode = X3fMode.Normal;
            Assert.Equal(";lens=off", SubjectMaskLensMark.Of(settings, "photo.x3f"));
        }
    }

    [Fact]
    [Trait("Category", "Native")]
    public void TheCoreAcceptsTheCallAndAsksForTheModel()
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        Assert.Equal((104, 40), (Marshal.SizeOf<SubjectMaskNative.Request>(), Marshal.SizeOf<SubjectMaskNative.Result>()));
        Assert.Equal("subject-mask-directml-1024", SubjectMaskNative.CatalogKey(SubjectMaskLevel.Fine));
        if (!SubjectMaskNative.IsAvailable()) return;
        var picture = new SubjectMaskPicture(new byte[64 * 48 * 4], 64, 48, 64 * 4);
        var found = SubjectMaskNative.Detect(picture, SubjectMaskLevel.Fast, [null, null, null], "", default);
        Assert.True(found.Outcome is SubjectMaskOutcome.ModelMissing or SubjectMaskOutcome.Unsupported, $"{found}");
        using var cancelled = new CancellationTokenSource();
        cancelled.Cancel();
        found = SubjectMaskNative.Detect(picture, SubjectMaskLevel.Fast, [null, null, null], "", cancelled.Token);
        Assert.True(found.Outcome is SubjectMaskOutcome.Cancelled or SubjectMaskOutcome.Unsupported, $"{found}");
    }

    [Fact]
    [Trait("Category", "Native")]
    public void ThePictureIsTheWholePhotoAtTheDetectionSize()
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        using var engine = new RenderEngine(0);
        var settings = new Adjustments { Geometry = new(QuarterTurns: 1, CropX: 0.25, CropY: 0.25, CropWidth: 0.5, CropHeight: 0.25), Denoise = new(Enabled: true, Luma: 80) };
        var picture = engine.RenderSubjectPicture(TestInputs.Raw(), settings, default);
        Assert.Equal((SubjectMaskPicture.MaxLongEdge, picture.Width * 4, picture.RowBytes * picture.Height),
            (Math.Max(picture.Width, picture.Height), picture.RowBytes, picture.Pixels.Length));
        Assert.True(picture.Pixels.Where((_, i) => i % 4 != 3).Distinct().Count() > 32);
        Assert.True(picture.Pixels.AsSpan().SequenceEqual(engine.RenderSubjectPicture(TestInputs.Raw(), new Adjustments(), default).Pixels));
        using var cancelled = new CancellationTokenSource();
        cancelled.Cancel();
        Assert.ThrowsAny<OperationCanceledException>(() => engine.RenderSubjectPicture(TestInputs.Raw(), settings, cancelled.Token));
    }
}
