using System.Buffers.Binary;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;
using F = RawLab.Windows.AdjustmentField;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
public sealed class LocalMaskAndSpotHealTests
{
    private static void RunSta(Action action)
    {
        Exception? failure = null;
        var thread = new Thread(() =>
        {
            try
            {
                Loc.Initialize("en");
                action();
            }
            catch (Exception error)
            {
                failure = error;
            }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();
        if (failure != null) System.Runtime.ExceptionServices.ExceptionDispatchInfo.Capture(failure).Throw();
    }

    private static LocalMaskStackSettings BuildRichMaskStack()
    {
        var comps = new LocalMaskComponent[]
        {
            new(LocalMaskComponentKind.LinearGradient, id: "c-lin", op: LocalMaskOp.Add, enabled: true, inverted: false, opacity: 100.0,
                linear: new LocalMaskLinearParams(new LocalMaskPoint(0.1, 0.2), new LocalMaskPoint(0.8, 0.9), 42.0)),
            new(LocalMaskComponentKind.RadialGradient, id: "c-rad", op: LocalMaskOp.Subtract, enabled: true, inverted: true, opacity: 80.0,
                radial: new LocalMaskRadialParams(new LocalMaskPoint(0.5, 0.4), 0.3, 0.2, 25.0, 60.0, 45.0)),
            new(LocalMaskComponentKind.Brush, id: "c-br", op: LocalMaskOp.Intersect, enabled: true, inverted: false, opacity: 90.0,
                brush: new LocalMaskBrushParams([
                    new LocalMaskBrushStroke([new LocalMaskPoint(0.25, 0.25), new LocalMaskPoint(0.45, 0.55)],
                        radius: 0.04, feather: 35.0, flow: 85.0, density: 95.0, autoMask: true, erase: true)
                ])),
            new(LocalMaskComponentKind.LuminanceRange, id: "c-lum", op: LocalMaskOp.Add, enabled: true, inverted: false, opacity: 100.0,
                luminanceRange: new LocalMaskLuminanceRangeParams(0.15, 0.75, 0.05, 0.12)),
            new(LocalMaskComponentKind.ColorRange, id: "c-col", op: LocalMaskOp.Add, enabled: true, inverted: false, opacity: 100.0,
                colorRange: new LocalMaskColorRangeParams(210.5, 0.65, 0.45, 55.0, 40.0, 35.0, 30.0)),
            new(LocalMaskComponentKind.LowSatProtect, id: "c-lsp", op: LocalMaskOp.Subtract, enabled: true, inverted: false, opacity: 100.0,
                lowSatProtect: new LocalMaskLowSatProtectParams(0.18, 0.12, 65.0))
        };

        var adj = new LocalMaskAdjustments(
            ExposureEv: 1.25,
            Contrast: 0.35,
            Highlights: -0.4,
            Shadows: 0.3,
            BlackPoint: -0.15,
            WhitePoint: 0.2,
            Temperature: 15.0,
            Tint: -8.0,
            Saturation: 0.22,
            HueShift: -12.0,
            Texture: 0.4,
            Clarity: 0.25,
            Dehaze: 0.18,
            Sharpening: 0.5,
            Denoise: 0.2,
            ToneCurve: new ToneCurveShape(ToneCurveMode.Custom, [new(0, 0), new(0.5, 0.58), new(1, 1)]));

        return new LocalMaskStackSettings([
            new LocalMaskLayer(
                id: "layer-1",
                name: "Sky & Subject",
                enabled: true,
                inverted: false,
                amount: 88.0,
                components: comps,
                adjustments: adj)
        ]);
    }

    private static SpotHealSettings BuildRichSpotHeal() => new([
        new SpotHealItem(
            id: "spot-1",
            mode: SpotHealMode.Heal,
            shape: SpotHealShape.Circle,
            sourceMode: SpotHealSourceMode.Auto,
            enabled: true,
            radius: 0.025,
            feather: 45.0,
            opacity: 100.0,
            target: new SpotHealPoint(0.4, 0.35)),
        new SpotHealItem(
            id: "spot-2",
            mode: SpotHealMode.Clone,
            shape: SpotHealShape.Stroke,
            sourceMode: SpotHealSourceMode.Manual,
            enabled: true,
            radius: 0.018,
            feather: 60.0,
            opacity: 85.0,
            target: new SpotHealPoint(0.6, 0.5),
            source: new SpotHealPoint(0.75, 0.55),
            points: [new SpotHealPoint(0.6, 0.5), new SpotHealPoint(0.63, 0.52), new SpotHealPoint(0.66, 0.54)])
    ]);

    [Fact]
    [Trait("Category", "Model")]
    public void V22ModelsValidateBoundsAndNormalizeDefaults()
    {
        var emptyMasks = new LocalMaskStackSettings();
        var emptyHeal = new SpotHealSettings();
        Assert.True(emptyMasks.IsDefault);
        Assert.True(emptyHeal.IsDefault);
        Assert.Null(emptyMasks.NormalizedOrNull());
        Assert.Null(emptyHeal.NormalizedOrNull());

        var richMasks = BuildRichMaskStack();
        var richHeal = BuildRichSpotHeal();
        richMasks.Validate();
        richHeal.Validate();

        var roundTripMasks = JsonSerializer.Deserialize<LocalMaskStackSettings>(JsonSerializer.Serialize(richMasks));
        var roundTripHeal = JsonSerializer.Deserialize<SpotHealSettings>(JsonSerializer.Serialize(richHeal));
        Assert.Equal(richMasks, roundTripMasks);
        Assert.Equal(richHeal, roundTripHeal);

        Assert.Throws<InvalidDataException>(() => new LocalMaskAdjustments(ExposureEv: 4.1).Validate());
        Assert.Throws<InvalidDataException>(() => new LocalMaskAdjustments(HueShift: 180.5).Validate());
        Assert.Throws<InvalidDataException>(() => new LocalMaskColorRangeParams(SrcHue: 360.0).Validate());
        Assert.Throws<InvalidDataException>(() => new LocalMaskLuminanceRangeParams(Low: 0.8, High: 0.4).Validate());
        Assert.Throws<InvalidDataException>(() => new LocalMaskLayer(name: new string('a', 129)).Validate());
        Assert.Throws<InvalidDataException>(() => new SpotHealItem(sourceMode: SpotHealSourceMode.Manual, source: new SpotHealPoint(1.5, 0.5)).Validate());
        Assert.Throws<InvalidDataException>(() => JsonSerializer.Deserialize<SpotHealSettings>("""{"items":[{"mode":"heal","shape":"circle","source_mode":"manual","enabled":true,"radius":0.02,"feather":50,"opacity":100,"target":{"x":0.5,"y":0.5}}]}"""));
        Assert.Throws<InvalidDataException>(() => new SpotHealItem(shape: SpotHealShape.Stroke, points: [new(0.5, 0.5)]).Validate());
        Assert.Throws<InvalidDataException>(() => new SpotHealItem(radius: 0.3).Validate());

        var tooManyLayers = Enumerable.Range(0, LocalMaskLimits.MaxLayers + 1)
            .Select(i => new LocalMaskLayer(id: $"l-{i}"))
            .ToArray();
        Assert.Throws<InvalidDataException>(() => new LocalMaskStackSettings(tooManyLayers).Validate());
    }

    [Fact]
    [Trait("Category", "Model")]
    public void CanonicalEditRecipeEmitsSchemaVersion22IffLocalMasksOrSpotHealNonEmpty()
    {
        var baseSettings = new Adjustments { ExposureMode = 1, Calibration = new CameraCalibrationSettings(ShadowTint: 12) };
        var v20Root = JsonNode.Parse(CanonicalEditRecipe.Encode(baseSettings, isRaster: false))!.AsObject();
        Assert.Equal(20, v20Root["schema_version"]!.GetValue<int>());
        Assert.Null(v20Root["edits"]!["local_masks"]);
        Assert.Null(v20Root["edits"]!["spot_heal"]);

        var withMasks = baseSettings.Clone();
        withMasks.LocalMasks = BuildRichMaskStack();
        var v22MasksRoot = JsonNode.Parse(CanonicalEditRecipe.Encode(withMasks, isRaster: false))!.AsObject();
        Assert.Equal(22, v22MasksRoot["schema_version"]!.GetValue<int>());
        Assert.NotNull(v22MasksRoot["edits"]!["local_masks"]);
        Assert.Null(v22MasksRoot["edits"]!["spot_heal"]);

        var withHeal = new Adjustments { SpotHeal = BuildRichSpotHeal() };
        var v22HealRoot = JsonNode.Parse(CanonicalEditRecipe.Encode(withHeal, isRaster: true))!.AsObject();
        Assert.Equal(22, v22HealRoot["schema_version"]!.GetValue<int>());
        Assert.Null(v22HealRoot["edits"]!["local_masks"]);
        Assert.NotNull(v22HealRoot["edits"]!["spot_heal"]);

        withMasks.Hsl = withMasks.Hsl.WithValue(0, 0, 25);
        withMasks.SpotHeal = BuildRichSpotHeal();
        var stage4 = JsonNode.Parse(CanonicalEditRecipe.EncodeStage4ProbeState(withMasks, isRaster: false))!.AsObject();
        Assert.Null(stage4["edits"]!["local_masks"]);
        Assert.NotNull(stage4["edits"]!["spot_heal"]);
        Assert.Equal(22, stage4["schema_version"]!.GetValue<int>());

        withMasks.SpotHeal = new SpotHealSettings();
        var stage4NoHeal = JsonNode.Parse(CanonicalEditRecipe.EncodeStage4ProbeState(withMasks, isRaster: false))!.AsObject();
        Assert.Null(stage4NoHeal["edits"]!["local_masks"]);
        Assert.Null(stage4NoHeal["edits"]!["spot_heal"]);
        Assert.True(stage4NoHeal["schema_version"]!.GetValue<int>() <= 20);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void ParamsBinaryTlvEncodesLocalMasksAndSpotHealAndRejectsInHdr()
    {
        Assert.False(ParamsBinaryTlv.IsHdrOnlyTag(ParamsBinaryTlv.Tag.LocalMasks));
        Assert.False(ParamsBinaryTlv.IsHdrOnlyTag(ParamsBinaryTlv.Tag.SpotHeal));
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.LocalMasks));
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.SpotHeal));

        var neutral = new Adjustments();
        var s0 = ParamsBinaryTlv.SdrSnapshot.FromSdr(neutral, isRaster: false);
        Assert.Equal(7u, s0.SchemaVersion);
        var full0 = s0.EncodeFullSnapshot();
        var tags0 = ReadTagIds(full0);
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.LocalMasks, tags0);
        Assert.DoesNotContain((ushort)ParamsBinaryTlv.Tag.SpotHeal, tags0);

        var edited = neutral.Clone();
        edited.LocalMasks = BuildRichMaskStack();
        edited.SpotHeal = BuildRichSpotHeal();
        var s1 = ParamsBinaryTlv.SdrSnapshot.FromSdr(edited, isRaster: false);
        Assert.Equal(22u, s1.SchemaVersion);

        var full1 = s1.EncodeFullSnapshot();
        var records1 = ReadRecords(full1);
        Assert.Contains(records1, r => r.Tag == (ushort)ParamsBinaryTlv.Tag.LocalMasks && r.Payload.Length > 0 && BinaryPrimitives.ReadUInt32LittleEndian(r.Payload.AsSpan(0, 4)) == 1u && BinaryPrimitives.ReadUInt32LittleEndian(r.Payload.AsSpan(4, 4)) == 1u);
        Assert.Contains(records1, r => r.Tag == (ushort)ParamsBinaryTlv.Tag.SpotHeal && r.Payload.Length > 0 && BinaryPrimitives.ReadUInt32LittleEndian(r.Payload.AsSpan(0, 4)) == 1u && BinaryPrimitives.ReadUInt32LittleEndian(r.Payload.AsSpan(4, 4)) == 2u);

        var patchAdd = s1.EncodeIncrementalPatch(s0);
        Assert.Equal(
            new[] { (ushort)ParamsBinaryTlv.Tag.SchemaVersion, (ushort)ParamsBinaryTlv.Tag.LocalMasks, (ushort)ParamsBinaryTlv.Tag.SpotHeal },
            ReadTagIds(patchAdd));

        var patchClear = s0.EncodeIncrementalPatch(s1);
        var clearRecords = ReadRecords(patchClear);
        Assert.Contains(clearRecords, r => r.Tag == (ushort)ParamsBinaryTlv.Tag.LocalMasks && (r.Flags & ParamsBinaryTlv.FlagIsNull) != 0);
        Assert.Contains(clearRecords, r => r.Tag == (ushort)ParamsBinaryTlv.Tag.SpotHeal && (r.Flags & ParamsBinaryTlv.FlagIsNull) != 0);

        var hdrFb = new ParamsBinaryTlv.FrameBuilder(ParamsBinaryTlv.FrameOp.FullSnapshot, ParamsBinaryTlv.FrameMode.Hdr);
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddLocalMasks(BuildRichMaskStack()));
        Assert.Throws<InvalidOperationException>(() => hdrFb.AddSpotHeal(BuildRichSpotHeal()));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void AdjustmentTransferKeepsLocalMasksAndSpotHealUncheckedByDefaultAndRejectsHdr()
    {
        Assert.False(AdjustmentScope.Standard.IncludeMasks);
        Assert.False(AdjustmentScope.Standard.IncludeHeal);
        Assert.False(AdjustmentScope.All.IncludeMasks);
        Assert.False(AdjustmentScope.All.IncludeHeal);
        Assert.False(AdjustmentScope.Modified.IncludeMasks);
        Assert.False(AdjustmentScope.Modified.IncludeHeal);
        Assert.False(AdjustmentScope.Custom([F.Exposure]).IncludeMasks);
        Assert.False(AdjustmentScope.Custom([F.Exposure]).IncludeHeal);

        var id = new OriginalIdentity("sdr.arw", 1, 2, 3);
        var ctx = new AdjustmentTransferContext("source", true);
        var srcSettings = new Adjustments { LocalMasks = BuildRichMaskStack(), SpotHeal = BuildRichSpotHeal() };
        srcSettings.Set(Parameter.Exposure, 0.75);
        var srcEdit = new SavedEdit(id, srcSettings.Capture(), null);

        var stdPayload = AdjustmentTransfer.Capture(AdjustmentScope.Standard, srcEdit, ctx);
        Assert.Null(stdPayload.LocalMasks);
        Assert.Null(stdPayload.SpotHeal);
        var stdRoot = JsonNode.Parse(stdPayload.ToJson())!.AsObject();
        Assert.False(stdRoot.ContainsKey("local_masks"));
        Assert.False(stdRoot.ContainsKey("spot_heal"));

        var masksOnlyScope = AdjustmentScope.Custom([], includeMasks: true, includeHeal: false);
        var masksPayload = AdjustmentTransfer.Capture(masksOnlyScope, srcEdit, ctx);
        Assert.NotNull(masksPayload.LocalMasks);
        Assert.Null(masksPayload.SpotHeal);
        var reparsed = AdjustmentPayload.Parse(masksPayload.ToJson());
        Assert.Equal(masksPayload.LocalMasks, reparsed.LocalMasks);

        var sdrTarget = new SavedEdit(id, new Adjustments().Capture(), null);
        var applied = AdjustmentTransfer.Prepare(reparsed, sdrTarget, ctx);
        Assert.Equal(reparsed.LocalMasks, applied.Settings.LocalMasks);
        Assert.InRange(Math.Abs(applied.Settings.LocalMasks!.Layers[0].Adjustments.Contrast - 0.35), 0.0, 1e-6);
        Assert.Equal(srcSettings.LocalMasks.Layers[0].Adjustments.ExposureEv, applied.Settings.LocalMasks.Layers[0].Adjustments.ExposureEv);

        var hdrTargetSettings = new Adjustments();
        hdrTargetSettings.SetHDRMode(true, sourceIsHDR: true, cameraRaw: false);
        var hdrTarget = new SavedEdit(new OriginalIdentity("hdr.jpg", 1, 2, 3), hdrTargetSettings.Capture(), null);
        var err = Assert.Throws<AdjustmentTransferException>(() => AdjustmentTransfer.Prepare(reparsed, hdrTarget, new AdjustmentTransferContext("target", false)));
        Assert.Equal(AdjustmentFailure.Incompatible, err.Failure);

        var maskSummary = new AdjustmentSummary(masksPayload);
        Assert.True(maskSummary.IncludesMasks);
        Assert.False(maskSummary.IncludesHeal);
        Assert.Equal(1, maskSummary.Count);

        var healOnlyPayload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([], includeMasks: false, includeHeal: true), srcEdit, ctx);
        var healOnlySummary = new AdjustmentSummary(healOnlyPayload);
        Assert.False(healOnlySummary.IncludesMasks);
        Assert.True(healOnlySummary.IncludesHeal);
        Assert.Equal(1, healOnlySummary.Count);

        var healPayload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([], includeMasks: true, includeHeal: true), srcEdit, ctx);
        var summary = new AdjustmentSummary(healPayload);
        Assert.True(summary.IncludesMasks);
        Assert.True(summary.IncludesHeal);
        Assert.Equal(2, summary.Count);

        RunSta(() =>
        {
            var editor = new AdjustmentScopeEditor("test", hdr: false);
            Assert.NotNull(editor.MasksCheckBox);
            Assert.NotNull(editor.HealCheckBox);
            var scopeCombo = WpfTestHost.Descendants<ComboBox>(editor).First();
            foreach (var idx in new[] { 0, 1, 2, 3 })
            {
                scopeCombo.SelectedIndex = idx;
                Assert.False(editor.MasksCheckBox!.IsChecked == true);
                Assert.False(editor.HealCheckBox!.IsChecked == true);
                Assert.False(editor.SelectedScope.IncludeMasks);
                Assert.False(editor.SelectedScope.IncludeHeal);
            }

            var hdrEditor = new AdjustmentScopeEditor("test-hdr", hdr: true);
            Assert.Null(hdrEditor.MasksCheckBox);
            Assert.Null(hdrEditor.HealCheckBox);
        });
    }

    [Fact]
    [Trait("Category", "Model")]
    public void EditPersistenceRoundTripsV22AndPreservesUnknownFields()
    {
        var dir = Path.Combine(Path.GetTempPath(), "rawlab-win-v22-persist-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var photo = Path.Combine(dir, "photo.arw");
            File.WriteAllBytes(photo, [1, 2, 3]);
            var store = new EditStore(dir);
            var settings = new Adjustments { LocalMasks = BuildRichMaskStack(), SpotHeal = BuildRichSpotHeal() };
            store.Save(photo, settings.Capture(), null);

            var editsPath = Path.Combine(dir, "edits.json");
            var registryNode = JsonNode.Parse(File.ReadAllText(editsPath))!.AsObject();
            registryNode["FutureRegistryMeta"] = "keep-root";
            registryNode["Revisions"] = new JsonObject { ["legacy"] = 1 };
            var key = OriginalIdentity.Read(photo).Path;
            var recObj = registryNode["Records"]![key]!.AsObject();
            recObj["FutureRecordProp"] = 42;
            var snapObj = recObj["Settings"]!.AsObject();
            snapObj["FutureSnapshotProp"] = "keep-snapshot";
            snapObj["SchemaVersion"] = 22;
            snapObj["schemaVersion"] = 22;
            File.WriteAllText(editsPath, registryNode.ToJsonString());

            var reopened = new EditStore(dir);
            var loaded = reopened.Find(photo);
            Assert.NotNull(loaded);
            Assert.Equal(settings.LocalMasks, loaded!.Settings.LocalMasks);
            Assert.Equal(settings.SpotHeal, loaded.Settings.SpotHeal);

            settings.Set(Parameter.Exposure, 0.5);
            reopened.Save(photo, settings.Capture(), null);

            var diskAfter = JsonNode.Parse(File.ReadAllText(editsPath))!.AsObject();
            Assert.Equal("keep-root", diskAfter["FutureRegistryMeta"]!.GetValue<string>());
            Assert.False(diskAfter.ContainsKey("Revisions"));
            Assert.Equal(42, diskAfter["Records"]![key]!["FutureRecordProp"]!.GetValue<int>());
            Assert.Equal("keep-snapshot", diskAfter["Records"]![key]!["Settings"]!["FutureSnapshotProp"]!.GetValue<string>());

            settings.LocalMasks = new LocalMaskStackSettings();
            settings.SpotHeal = new SpotHealSettings();
            reopened.Save(photo, settings.Capture(), null);

            var diskCleared = JsonNode.Parse(File.ReadAllText(editsPath))!.AsObject();
            var clearedSettings = diskCleared["Records"]![key]!["Settings"]!.AsObject();
            Assert.False(clearedSettings.ContainsKey("SchemaVersion"));
            Assert.False(clearedSettings.ContainsKey("schemaVersion"));
            Assert.Equal("keep-snapshot", clearedSettings["FutureSnapshotProp"]!.GetValue<string>());
        }
        finally
        {
            if (Directory.Exists(dir)) Directory.Delete(dir, recursive: true);
        }
    }

    private static LocalMaskLayer PaintedLayer(
        LocalMaskAdjustments adjustments, bool enabled = true, bool inverted = false, double amount = 100.0,
        bool componentEnabled = true, double opacity = 100.0, double strokeY = 0.5) =>
        new(id: "m", name: "Painted", enabled: enabled, inverted: inverted, amount: amount, adjustments: adjustments, components: [
            new LocalMaskComponent(LocalMaskComponentKind.Brush, id: "b", enabled: componentEnabled, opacity: opacity,
                brush: new LocalMaskBrushParams([
                    new LocalMaskBrushStroke([new LocalMaskPoint(0.2, strokeY), new LocalMaskPoint(0.8, strokeY)], radius: 0.2)
                ]))
        ]);

    private static readonly LocalMaskAdjustments Brighter = new(ExposureEv: 1.5);

    // 图层设置、是否会改变照片。
    private static readonly (string Name, Func<double, LocalMaskLayer> Layer, bool ChangesPhoto)[] LayerEffects =
    [
        ("no adjustment", y => PaintedLayer(new(), strokeY: y), false),
        ("identity curve", y => PaintedLayer(new(ToneCurve: ToneCurveShape.Identity), strokeY: y), false),
        ("layer off", y => PaintedLayer(Brighter, enabled: false, strokeY: y), false),
        ("amount 0", y => PaintedLayer(Brighter, amount: 0.0, strokeY: y), false),
        ("component off", y => PaintedLayer(Brighter, componentEnabled: false, strokeY: y), false),
        ("component opacity 0", y => PaintedLayer(Brighter, opacity: 0.0, strokeY: y), false),
        ("adjusted", y => PaintedLayer(Brighter, strokeY: y), true),
        ("adjusted by curve", y => PaintedLayer(
            new(ToneCurve: new(ToneCurveMode.Custom, [new(0, 0), new(0.5, 0.8), new(1, 1)])), strokeY: y), true),
        ("curve with moved ends", y => PaintedLayer(
            new(ToneCurve: new(ToneCurveMode.Custom, [new(0, 0.3), new(1, 1)])), strokeY: y), true),
        ("inverted without component", y => PaintedLayer(Brighter, inverted: true, componentEnabled: false, strokeY: y), true),
    ];

    [Fact]
    [Trait("Category", "Model")]
    public void MasksRenderTheSamePhotoWhenOnlyIdleLayersDiffer()
    {
        var active = PaintedLayer(Brighter, strokeY: 0.1);
        foreach (var (name, layer, changesPhoto) in LayerEffects)
        {
            var stack = new LocalMaskStackSettings([active, layer(0.3)]);
            Assert.True(changesPhoto != stack.RendersSamePixels(new([active])), name);
            Assert.True(changesPhoto != stack.RendersSamePixels(new([active, layer(0.7)])), name);
            Assert.True(changesPhoto != stack.RendersSamePixels(new([layer(0.3), active])), name);
        }
        foreach (var adjustments in new LocalMaskAdjustments[]
        {
            new(Contrast: 0.1), new(Highlights: 0.1), new(Shadows: 0.1), new(BlackPoint: 0.1), new(WhitePoint: 0.1),
            new(Temperature: 1), new(Tint: 1), new(Saturation: 0.1), new(HueShift: 1), new(Texture: 0.1), new(Clarity: 0.1),
            new(Dehaze: 0.1), new(Sharpening: 0.1), new(Denoise: 0.1)
        })
            Assert.False(new LocalMaskStackSettings([PaintedLayer(adjustments)]).RendersSamePixels(new()), adjustments.ToString());

        // 核心解不开任何一层的图像蒙版时整张照片都不渲染，关掉的图层也一样。
        LocalMaskStackSettings Image(string data) => new([
            new LocalMaskLayer(id: "m", enabled: false, components: [
                new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "r", raster: new LocalMaskRasterParams(3, 2, data))
            ])
        ]);
        Assert.True(Image("eJxjcGj4L6AAAAaDAfA=").RendersSamePixels(Image("eJxjcGj4L6AAAAaDAfA=")));
        Assert.False(Image("eJxjcGj4L6AAAAaDAfA=").RendersSamePixels(Image("AAAA")));
        Assert.False(Image("AAAA").RendersSamePixels(new()));
        // 起作用的图层只差蒙版盖住的范围，照片也不同。
        static LocalMaskStackSettings Part(double x1) => new([new LocalMaskLayer(id: "p", adjustments: new(ExposureEv: 1), components: [
            new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "r", raster: new LocalMaskRasterParams(3, 2, "AAAA", rect: new(0, 0, x1, 1)))])]);
        Assert.True(Part(0.5).RendersSamePixels(Part(0.5)));
        Assert.False(Part(0.5).RendersSamePixels(Part(0.6)));

        AdjustmentSnapshot Snapshot(LocalMaskStackSettings masks, double exposure) =>
            new Adjustments { LocalMasks = masks }.Capture() with { DisplayChromaDenoise = exposure > 0 ? 1 : 0 };
        var idle = new LocalMaskStackSettings([PaintedLayer(new())]);
        Assert.True(Snapshot(new(), 0).RendersSamePixels(Snapshot(idle, 0)));
        Assert.False(Snapshot(new(), 0).SameAs(Snapshot(idle, 0)));
        Assert.False(Snapshot(new(), 0).RendersSamePixels(Snapshot(idle, 1)));
        Assert.False(Snapshot(new(), 0).RendersSamePixels(Snapshot(new([active]), 0)));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void LocalMaskCanvasMathAndStage4ProbeMathWorkCleanly()
    {
        var longMaskStroke = Enumerable.Range(0, 1000)
            .Select(i => new LocalMaskPoint(i / 1000.0, i / 1000.0))
            .ToArray();
        var decMask = LocalMaskCanvasMath.DecimateMaskStrokePoints(longMaskStroke);
        Assert.Equal(LocalMaskLimits.MaxBrushPointsPerStroke, decMask.Count);
        Assert.Equal(longMaskStroke[0], decMask[0]);
        Assert.Equal(longMaskStroke[^1], decMask[^1]);

        var longSpotStroke = Enumerable.Range(0, 600)
            .Select(i => new SpotHealPoint(i / 600.0, 0.5))
            .ToArray();
        var decSpot = LocalMaskCanvasMath.DecimateSpotStrokePoints(longSpotStroke);
        Assert.Equal(SpotHealLimits.MaxStrokePointsPerItem, decSpot.Count);
        Assert.Equal(longSpotStroke[0], decSpot[0]);
        Assert.Equal(longSpotStroke[^1], decSpot[^1]);

        var blue = RenderEngine.ConvertLinearStage4Rgb(0f, 0f, 1f);
        Assert.Equal(HslTargetAvailability.Available, blue.Availability);
        Assert.InRange(blue.HueDeg, 239.9, 240.1);
        Assert.InRange(blue.Saturation, 0.999, 1.0);
        Assert.InRange(blue.Brightness, 0.999, 1.0);
        Assert.InRange(blue.Rec709Luminance, 0.0721, 0.0723);

        var midGray = RenderEngine.ConvertLinearStage4Rgb(0.5f, 0.5f, 0.5f);
        Assert.InRange(midGray.Brightness, 0.499, 0.501);
        Assert.InRange(midGray.Rec709Luminance, 0.499, 0.501);

        Assert.Equal(1600, MainWindow.ResolveMaskOverlayEdge(0));
        Assert.Equal(1600, MainWindow.ResolveMaskOverlayEdge(-1));
        Assert.Equal(256, MainWindow.ResolveMaskOverlayEdge(128));
        Assert.Equal(1024, MainWindow.ResolveMaskOverlayEdge(1024));
        Assert.Equal(1600, MainWindow.ResolveMaskOverlayEdge(2400));

        static (double X, double Y)? ClampedAffineMapper(double x, double y) =>
            x is < 0.0 or > 1.0 || y is < 0.0 or > 1.0
                ? null
                : (0.1 + 0.8 * x + 0.1 * y, 0.2 - 0.1 * x + 0.7 * y);

        var extrapolated = LocalMaskCanvasMath.MapWithJacobianExtrapolation(1.3, -0.2, ClampedAffineMapper);
        Assert.NotNull(extrapolated);
        Assert.InRange(extrapolated!.Value.X, 1.1199, 1.1201);
        Assert.InRange(extrapolated.Value.Y, -0.0701, -0.0699);

        var probes = new CanvasProbeCoordinator();
        Assert.True(probes.Activate(CanvasProbeMode.MaskLuminanceRange).Changed);
        Assert.True(probes.IsMaskLuminanceRange);
        Assert.True(probes.BlocksBeforeHold);
        Assert.True(probes.ExitsOnInputCancel);
        Assert.True(probes.Activate(CanvasProbeMode.MaskColorRange).Changed);
        Assert.False(probes.IsMaskLuminanceRange);
        Assert.True(probes.IsMaskColorRange);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void EncodeStage4ProbeStateStripsLookAndStage5PlusWhilePreservingStage1To4AndSpotHeal()
    {
        var settings = new Adjustments();
        settings.ApplyMasterRecipe(MasterRecipe.All[0]);
        settings.ResolveWhiteBalance((5400, -12));
        settings.Set(Parameter.Exposure, 1.15);
        settings.Set(Parameter.Contrast, 1.45);
        settings.Set(Parameter.Saturation, 1.35);
        settings.Set(Parameter.Highlights, -0.35);
        settings.Set(Parameter.Shadows, 0.40);
        settings.Set(Parameter.ToneCurve, 0.25);
        settings.Curve = new ToneCurveSettings(ToneCurveMode.Custom, [new(0, 0), new(0.5, 0.65), new(1, 1)]);
        settings.ToneControls = new ToneControlsSettings(BlackPoint: 20, WhitePoint: -15, Vibrance: 30);
        settings.Atmosphere = new AtmosphereSettings(Clarity: 25, Dehaze: 40, Texture: 15);
        settings.Calibration = new CameraCalibrationSettings(ShadowTint: 12);
        settings.Lens = new LensSettings(Distortion: true, DefringePurpleAmount: 10);
        settings.Geometry = new GeometrySettings(QuarterTurns: 1, StraightenDegrees: 3.5);
        settings.Denoise = new DenoiseSettings(Enabled: true, Luma: 35, Chroma: 55, Coarse: 40);
        settings.Hsl = new HslSettings([12.0, 0, 0, 0, 0, 0, 0, 0, 15.0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        settings.PointColor = new PointColorSettings([new PointColorSwatch(120, 0.5, 0.5, HueShift: 15)]);
        settings.SelectiveColor = new SelectiveColorSettings(SelectiveColorMethod.Absolute,
            new SelectiveColorBands { Reds = new SelectiveColorBand(Cyan: 10) });
        settings.BwMixer = new BwMixerSettings { Enabled = true, Mixer = new BwMixerWeights(Red: 60) };
        settings.ColorGrading = new ColorGradingSettings { Shadows = new ColorGradingWheel(180, 30, 0) };
        settings.Effects = new PhotoEffectsSettings(VignetteAmount: -25, GrainAmount: 20);
        settings.FilmOptics = new FilmOpticsSettings(HalationAmount: 30, BloomAmount: 20);
        settings.SpotHeal = BuildRichSpotHeal();
        settings.LocalMasks = BuildRichMaskStack();

        var json = CanonicalEditRecipe.EncodeStage4ProbeState(settings, isRaster: false, _lutPath: "ignored_look.cube");
        using var doc = JsonDocument.Parse(json);
        var edits = doc.RootElement.GetProperty("edits");

        Assert.False(edits.TryGetProperty("master_recipe", out _));
        var look = edits.GetProperty("look");
        Assert.Equal(JsonValueKind.Null, look.GetProperty("path").ValueKind);

        var tone = edits.GetProperty("tone");
        Assert.Equal(1.0, tone.GetProperty("contrast").GetDouble(), 6);
        Assert.Equal(1.0, tone.GetProperty("saturation").GetDouble(), 6);
        Assert.Equal(0.0, tone.GetProperty("s_curve").GetDouble(), 6);
        Assert.Equal(0.0, tone.GetProperty("black_point").GetDouble(), 6);
        Assert.Equal(0.0, tone.GetProperty("white_point").GetDouble(), 6);
        Assert.Equal("legacy", tone.GetProperty("curve").GetProperty("mode").GetString());

        var effects = edits.GetProperty("effects");
        Assert.Equal(0.0, effects.GetProperty("clarity").GetDouble(), 6);
        Assert.Equal(0.0, effects.GetProperty("dehaze").GetDouble(), 6);
        Assert.False(effects.TryGetProperty("texture", out _));
        Assert.Equal(0.0, effects.GetProperty("vignette_amount").GetDouble(), 6);
        Assert.False(effects.TryGetProperty("halation", out _));
        Assert.False(effects.TryGetProperty("bloom", out _));

        var color = edits.GetProperty("color");
        Assert.Equal(0.0, color.GetProperty("vibrance").GetDouble(), 6);
        Assert.False(color.TryGetProperty("point_color", out _));
        Assert.False(color.TryGetProperty("selective_color", out _));
        Assert.False(color.TryGetProperty("bw", out _));
        Assert.All(edits.GetProperty("hsl").GetProperty("hue").EnumerateArray(), e => Assert.Equal(0.0, e.GetDouble(), 6));
        Assert.False(edits.TryGetProperty("local_masks", out _));

        Assert.InRange(Math.Abs(edits.GetProperty("exposure").GetProperty("ev").GetDouble() - 1.15), 0.0, 1e-6);
        Assert.InRange(Math.Abs(tone.GetProperty("highlights").GetDouble() - (-0.35)), 0.0, 1e-6);
        Assert.InRange(Math.Abs(tone.GetProperty("shadows").GetDouble() - 0.40), 0.0, 1e-6);
        Assert.Equal(12.0, color.GetProperty("calibration").GetProperty("shadow_tint").GetDouble(), 6);
        Assert.Equal(0.0, edits.GetProperty("color_grading").GetProperty("shadows").GetProperty("saturation").GetDouble(), 6);
        Assert.True(edits.GetProperty("lens_correction").GetProperty("distortion").GetBoolean());
        Assert.Equal(10.0, edits.GetProperty("lens_correction").GetProperty("defringe_purple_amount").GetDouble(), 6);
        Assert.Equal(1, edits.GetProperty("geometry").GetProperty("quarter_turns").GetInt32());
        Assert.Equal(35.0, edits.GetProperty("denoise").GetProperty("wavelet").GetProperty("luma").GetDouble(), 6);
        Assert.Equal(2, edits.GetProperty("spot_heal").GetProperty("items").GetArrayLength());
    }

    [Fact]
    [Trait("Category", "Native")]
    public void IdleLayerRuleAgreesWithThePixelsTheCoreRenders() => RunSta(() =>
    {
        var photo = Path.Combine(Path.GetTempPath(), "rawlab-idle-mask-" + Guid.NewGuid().ToString("N") + ".png");
        try
        {
            var gray = Enumerable.Repeat((byte)96, 96 * 64 * 4).ToArray();
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(BitmapSource.Create(96, 64, 96, 96, PixelFormats.Bgr32, null, gray, 96 * 4)));
            using (var stream = File.Create(photo)) encoder.Save(stream);
            using var engine = new RenderEngine(0);
            byte[] Render(LocalMaskStackSettings masks)
            {
                var image = engine.Render(photo, new Adjustments { LocalMasks = masks }, null, 96)!.Image;
                var pixels = new byte[image.PixelWidth * image.PixelHeight * 4];
                new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0).CopyPixels(pixels, image.PixelWidth * 4, 0);
                return pixels;
            }
            var plain = Render(new());
            foreach (var (name, layer, changesPhoto) in LayerEffects)
                Assert.True(changesPhoto != Render(new([layer(0.5)])).SequenceEqual(plain), name);
        }
        finally
        {
            File.Delete(photo);
        }
    });

    [Fact]
    [Trait("Category", "Native")]
    public void MaskPanelSpotHealPanelAndAbiLayoutWorkWithNativeDll()
    {
        AbiLayoutChecks.Run();
        RunSta(() =>
        {
            var maskPanel = new MaskPanel();
            var masks = BuildRichMaskStack();
            LocalMaskStackSettings? latestStack = null;
            maskPanel.StackChanged += (next, commit) => { if (commit) latestStack = next; };
            maskPanel.Refresh(masks, "photo.arw", hdrEditing: false);
            Assert.Equal(0, maskPanel.SelectedLayerIndex);
            Assert.Equal(0, maskPanel.SelectedComponentIndex);

            maskPanel.SelectLayerAndComponent(0, 1);
            var compOpacityRow = WpfTestHost.Descendants<ParameterRow>(maskPanel)
                .Single(r => AutomationProperties.GetAutomationId(r) == "mask.component.opacity");
            Assert.Equal(Visibility.Visible, compOpacityRow.Visibility);
            Assert.Equal("80", compOpacityRow.Number.Text);
            compOpacityRow.Number.Text = "65";
            Assert.True(compOpacityRow.Commit());
            Assert.NotNull(latestStack);
            Assert.Equal(65.0, latestStack!.Layers[0].Components[1].Opacity);

            maskPanel.Refresh(latestStack, "photo.arw", hdrEditing: false);
            var layerTexts = WpfTestHost.Descendants<TextBlock>(maskPanel).Select(t => t.Text).ToArray();
            Assert.Contains(layerTexts, t => t.Contains(" •"));
            var modifiedCards = WpfTestHost.Descendants<Border>(maskPanel)
                .Where(b => AutomationProperties.GetItemStatus(b) == Loc.Text("已调整"))
                .ToArray();
            Assert.NotEmpty(modifiedCards);

            maskPanel.StepBrushRadius(true);
            Assert.True(maskPanel.ActiveBrushRadius > 0.05);
            maskPanel.StepBrushFeather(false);
            Assert.Equal(45.0, maskPanel.ActiveBrushFeather);
            maskPanel.Refresh(masks, "photo.arw", hdrEditing: true);

            var rotatedCrop = new GeometrySettings(CropX: 0.1, CropY: 0.1, CropWidth: 0.8, CropHeight: 0.8, QuarterTurns: 1);
            var extOut = LocalMaskCanvasMath.SourceNormToOutputNorm(1.2, -0.1, 1000, 800, rotatedCrop);
            Assert.True(double.IsFinite(extOut.OutX) && double.IsFinite(extOut.OutY));
            Assert.NotEqual((1.2, -0.1), extOut);

            var spotPanel = new SpotHealPanel();
            var heal = BuildRichSpotHeal();
            spotPanel.Refresh(heal, "photo.arw", hdrEditing: false);
            Assert.Equal(0, spotPanel.SelectedIndex);
            SpotHealSettings? updated = null;
            spotPanel.SettingsChanged += (next, commit) => { if (commit) updated = next; };
            spotPanel.StepRadius(true);
            Assert.NotNull(updated);
            Assert.True(updated!.Items[0].Radius > 0.025);
            spotPanel.Refresh(heal, "photo.arw", hdrEditing: true);
        });
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    public void MaskPanelShowsAndEditsRasterComponentsWithoutOfferingToCreateThem() => RunSta(() =>
    {
        var raster = new LocalMaskRasterParams(3, 2, "eJxjcGj4L6AAAAaDAfA=", "apple-vision/subject/1");
        var panel = new MaskPanel();
        LocalMaskStackSettings? latest = null;
        panel.StackChanged += (next, commit) => { if (commit) latest = next; };
        panel.Refresh(new LocalMaskStackSettings([
            new LocalMaskLayer(id: "m", name: "Subject", components: [
                new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c1", raster: raster)
            ])
        ]), "photo.arw", hdrEditing: false);
        Assert.Equal(LocalMaskComponentKind.Raster, panel.SelectedComponentKind);

        var ids = WpfTestHost.Descendants<Button>(panel).Select(AutomationProperties.GetAutomationId).ToArray();
        Assert.Contains("mask.create.brush", ids);
        Assert.DoesNotContain("mask.create.raster", ids);
        Assert.DoesNotContain("mask.addComponent.raster", ids);

        var opacity = WpfTestHost.Descendants<ParameterRow>(panel)
            .Single(r => AutomationProperties.GetAutomationId(r) == "mask.component.opacity");
        opacity.Number.Text = "65";
        Assert.True(opacity.Commit());
        var edited = Assert.Single(latest!.Layers[0].Components);
        Assert.Equal(65.0, edited.Opacity);
        Assert.Equal(raster, edited.Raster);
    });

    private static ushort[] ReadTagIds(byte[] frame) =>
        ReadRecords(frame).Select(r => r.Tag).ToArray();

    private static List<(ushort Tag, byte Type, byte Flags, byte[] Payload)> ReadRecords(byte[] frame)
    {
        var count = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(8, 4));
        var result = new List<(ushort, byte, byte, byte[])>((int)count);
        var offset = ParamsBinaryTlv.FrameHeaderBytes;
        for (var i = 0; i < count; i++)
        {
            var tag = BinaryPrimitives.ReadUInt16LittleEndian(frame.AsSpan(offset, 2));
            var type = frame[offset + 2];
            var flags = frame[offset + 3];
            var payloadLen = checked((int)BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(offset + 4, 4)));
            var payloadStart = offset + ParamsBinaryTlv.RecordHeaderBytes;
            result.Add((tag, type, flags, frame.AsSpan(payloadStart, payloadLen).ToArray()));
            offset = payloadStart + payloadLen;
        }
        Assert.Equal(frame.Length, offset);
        return result;
    }
}
