using RawLab.Windows;
using System.Runtime.ExceptionServices;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Windows;
using System.Windows.Input;
using System.Windows.Threading;
using F = RawLab.Windows.AdjustmentField;

internal static class ToneCurveChecks
{
    private static void Check(bool value, string message) { if (!value) throw new Exception(message); }
    private static void Reject(Action action) {
        try { action(); } catch (ArgumentException) { return; } catch (JsonException) { return; }
        throw new Exception("Invalid curve accepted");
    }
    internal static void Run()
    {
        var points = new[] { new ToneCurvePoint(0, 0), new ToneCurvePoint(1, 1) };
        var identity = new ToneCurveSettings(ToneCurveMode.Custom, points); points[1] = new(.5, .5);
        Check(identity == ToneCurveSettings.Identity && identity.IsIdentity && !identity.IsDefault, "Curve copies input points and keeps custom identity mode");
        var curve = identity.Inserting(.250000000000001, .125000000000001).Inserting(.75, .875);
        var channels = new ToneCurveSettings().Replacing(ToneCurveChannel.Red, curve.Master);
        Check(JsonSerializer.Deserialize<ToneCurveSettings>(JsonSerializer.Serialize(channels)) == channels,
            "Independent curve channels survive persistence");
        Check(channels.Scaled(.5).Channels.Red.Points[1].Y > channels.Channels.Red.Points[1].Y,
            "Independent channels follow refinement strength");
        var channelConfig = channels.NativeSetConfig();
        Check(Marshal.SizeOf<Native.ToneCurveSetConfig>() == 2184 && channelConfig.Master.Mode == 0 && channelConfig.Red.Count == 4,
            "Complete curve set ABI");
        var hdrChannels = new HDRSettings().WithTone(new HDRToneSettings { Curve = channels });
        Check(hdrChannels.ProcessingVersion == 8 && hdrChannels.RecordVersion == 9 &&
            JsonSerializer.Deserialize<HDRSettings>(JsonSerializer.Serialize(hdrChannels)) == hdrChannels, "HDR channels persist as record v9");
        var hdrChannelsJson = JsonNode.Parse(hdrChannels.ToCanonicalEditStateJson())!.AsObject();
        Check(hdrChannelsJson["processing"]!["version"]!.GetValue<int>() == 8 &&
              hdrChannelsJson["edits"]!["tone"]!["curve"]!["channels"]!["red"]!["points"]!.AsArray().Count == 4,
            "HDR channel canonical JSON");
        var hdrV2 = new HDRSettings {
            Color = new HDRColorSettings { Grading = new ColorGradingSettings { Blending = 75 } }
        }.WithTone(new HDRToneSettings {
            Curve = new ToneCurveSettings(ToneCurveMode.Custom, [new(0, 0.1), new(1, 0.9)],
                applyToLuminosity: true, parametric: new ToneCurveParametric(15, 0, 0, -10))
        });
        var hdrV2Json = JsonNode.Parse(hdrV2.ToCanonicalEditStateJson())!.AsObject();
        Check(hdrV2.ProcessingVersion == 9 && hdrV2.RecordVersion == 10 &&
            hdrV2Json["processing"]!["version"]!.GetValue<int>() == 9 &&
            hdrV2Json["edits"]!["tone"]!["s_curve"]!.GetValue<double>() == 0 &&
            hdrV2Json["edits"]!["tone"]!["curve"]!["apply_to_luminosity"]!.GetValue<bool>() &&
            hdrV2Json["edits"]!["tone"]!["curve"]!["parametric"]!["highlights"]!.GetValue<double>() == 15 &&
            hdrV2Json["edits"]!["color_grading"]!["blending"]!.GetValue<double>() == 75,
            "HDR v9 curve v2 canonical JSON");
        var hdrFreeX = new HDRSettings().WithTone(new HDRToneSettings {
            Curve = new ToneCurveSettings(channels: new ToneCurveChannels(new(), new(ToneCurveMode.Custom, [new(0.1, 0), new(0.9, 1)]), new()))
        });
        var hdrFreeXJson = JsonNode.Parse(hdrFreeX.ToCanonicalEditStateJson())!.AsObject();
        Check(hdrFreeX.ProcessingVersion == 10 && hdrFreeX.RecordVersion == 11 &&
            hdrFreeXJson["schema_version"]!.GetValue<int>() == 19 &&
            hdrFreeXJson["processing"]!["version"]!.GetValue<int>() == 10 &&
            JsonSerializer.Deserialize<HDRSettings>(JsonSerializer.Serialize(hdrFreeX)) == hdrFreeX,
            "HDR free endpoint X persists as processing v10 / record v11 and canonical schema 19");
        var tamperedFreeX = JsonSerializer.Serialize(hdrFreeX)
            .Replace("\"hdr_processing_version\":10", "\"hdr_processing_version\":9").Replace("\"record_version\":11", "\"record_version\":10");
        var tamperedRejected = false;
        try { JsonSerializer.Deserialize<HDRSettings>(tamperedFreeX); } catch (JsonException) { tamperedRejected = true; }
        Check(tamperedRejected, "HDR v9 record with free endpoint X is rejected");
        Loc.Initialize("en");
        var coordinate = new NumericRange(0, 1, .001, .01, .001, AllowOffGrid: true);
        Check(coordinate.Parse("0.250000000000001") == curve.Points[1].X && coordinate.Parse("1.000001") == null &&
            new NumericRange(0, 1, .001).Parse("0.2501") == null, "Precise curve input keeps Double coordinates without relaxing other controls");
        Check(curve.IsEndpoint(0) && curve.IsEndpoint(3) && curve.CanMoveX(0) && curve.CanMoveX(3) && curve.CanMoveY(0) && curve.CanMoveY(3) &&
            !curve.IsInterior(0) && !curve.IsInterior(3) && curve.Removing(0) == curve && curve.Removing(3) == curve,
            "Endpoints allow X and Y movement while disallowing deletion");
        var movedBlack = curve.Moving(0, .2, .1);
        var clampedBlack = curve.Moving(0, .5, .5);
        var movedWhite = curve.Moving(3, .8, .9);
        var clampedWhite = curve.Moving(3, .2, .2);
        Check(movedBlack.Points[0] == new ToneCurvePoint(.2, .1) &&
            clampedBlack.Points[0].X < curve.Points[1].X && clampedBlack.Points[0].Y == curve.Points[1].Y &&
            movedWhite.Points[3] == new ToneCurvePoint(.8, .9) &&
            clampedWhite.Points[3].X > curve.Points[2].X && clampedWhite.Points[3].Y == curve.Points[2].Y,
            "Endpoints move along X and Y within monotonic neighbor bounds");
        var moved = curve.Moving(1, 1, 1);
        Check(moved.Points[1].X < moved.Points[2].X && moved.Points[1].Y == .875, "Moving cannot cross adjacent points");
        var state = new Adjustments { Curve = curve }; state.Set(Parameter.ToneCurve, .65);
        var snapshot = state.Capture();
        Check(snapshot.Values.Length == 10 && JsonSerializer.Deserialize<AdjustmentSnapshot>(JsonSerializer.Serialize(snapshot))!.Restore().Curve == curve,
            "Curve preserves Double coordinates without changing legacy parameter indexes");
        Check(state.Request("curve.jpg", null, 32, null).ToneCurve == 0 && state[Parameter.ToneCurve] == .65, "Custom adapter masks but retains inactive legacy value");
        var old = JsonSerializer.SerializeToNode(snapshot)!.AsObject(); old.Remove("Curve");
        Check(old.Deserialize<AdjustmentSnapshot>()!.Restore().Curve.IsDefault, "Legacy records use legacy mode");
        Check(!snapshot.SameAs(snapshot with { Curve = null }) && snapshot.SameAs(snapshot.Copy()), "Snapshots compare curve points by value");
        var config = curve.NativeConfig();
        Check(Marshal.SizeOf<Native.ToneCurveConfig>() == 544 && config.Count == 4 && config.Points[2] == curve.Points[1].X,
            "Additive curve config retains binary64 points and stable ABI");
        foreach (var bad in new[] { """{"mode":"custom","points":[[0,0],[1,1,2]]}""",
            """{"mode":"custom","points":[[-0.1,0],[1,1]]}""",
            """{"mode":"custom","points":[[0,0],[1.1,1]]}""",
            """{"mode":"custom","points":[[0,0],[0.5,0.6],[0.6,0.5],[1,1]]}""",
            """{"mode":"custom","points":[[0,0],[1,1]],"future":0}""" })
            Reject(() => JsonSerializer.Deserialize<ToneCurveSettings>(bad));
        var unpinned = new ToneCurveSettings(ToneCurveMode.Custom, [new(0.12, 0.08), new(0.5, 0.55), new(0.88, 0.92)],
            applyToLuminosity: true, parametric: new ToneCurveParametric(-10, 15, -5, 20, 0.2, 0.5, 0.8));
        Check(JsonSerializer.Deserialize<ToneCurveSettings>(JsonSerializer.Serialize(unpinned)) == unpinned,
            "Unpinned X/Y and parametric curve round-trip");
        var diagInset = new ToneCurveSettings(ToneCurveMode.Custom, [new(0.1, 0.1), new(0.9, 0.9)]);
        var insertedOutside = diagInset.Inserting(0.05, 0.05).Inserting(0.95, 0.95);
        var freeXHalf = new ToneCurveSettings(ToneCurveMode.Custom, unpinned.Points).Scaled(0.5);
        var crossing = new ToneCurveSettings(ToneCurveMode.Custom, [new(0.4, 0.2), new(0.7, 0.9)]).Scaled(2.0);
        Check(!curve.HasV2Extensions &&
            !diagInset.IsIdentity && diagInset.Progress > 0 &&
            insertedOutside.Points[0] == new ToneCurvePoint(0.05, 0.05) && insertedOutside.Points[^1] == new ToneCurvePoint(0.95, 0.95) &&
            Math.Abs(freeXHalf.Points[0].X - 0.06) < 1e-12 && Math.Abs(freeXHalf.Points[2].X - 0.94) < 1e-12 &&
            crossing.Points[0].X < crossing.Points[1].X &&
            new ToneCurveSettings(ToneCurveMode.Custom, [new(0, 0.2), new(1, 0.8)]).HasV2Extensions &&
            new ToneCurveSettings(ToneCurveMode.Custom, [new(0.1, 0), new(1, 1)]).HasV2Extensions &&
            new ToneCurveSettings(channels: new ToneCurveChannels(
                new ToneCurveShape(ToneCurveMode.Custom, [new(0, 0.1), new(1, 1)]),
                new(), new())).HasV2Extensions &&
            new ToneCurveSettings(channels: new ToneCurveChannels(
                new ToneCurveShape(ToneCurveMode.Custom, [new(0.1, 0), new(0.9, 1)]),
                new(), new())).HasV2Extensions,
            "HasV2Extensions, IsIdentity, Inserting, and Scaled handle unpinned X/Y endpoints on master and channel curves");
        try {
            AdjustmentPayload.Parse("""{"payload_version":1,"scope_version":1,"source":{"identifier":"a","is_raw":true,"processing_version":3},"values":{"light.curve":{"mode":"custom","points":[[0,0],[1,1]],"apply_to_luminosity":true}}}""");
            throw new Exception("Nested apply_to_luminosity accepted inside light.curve");
        } catch (AdjustmentTransferException) { }
        var context = new AdjustmentTransferContext("curve", false);
        var original = new OriginalIdentity("curve.jpg", 1, 2, 3);
        SavedEdit Edit(Adjustments value) => new(original, value.Capture(), null);
        var hdrSource = new Adjustments { HDR = hdrChannels };
        var hdrPayload = AdjustmentTransfer.Capture(AdjustmentScope.Modified, Edit(hdrSource), context);
        var hdrTarget = new Adjustments { HDR = new HDRSettings() };
        Check(hdrPayload.Source.HdrProcessingVersion == 8 &&
            AdjustmentTransfer.Prepare(AdjustmentPayload.Parse(hdrPayload.ToJson()), Edit(hdrTarget), context).Settings.HDR!.ToneSettings.Curve == channels,
            "HDR v8 channel transfer preserves independent curves");
        foreach (var scope in new[] { AdjustmentScope.All, AdjustmentScope.Modified, AdjustmentScope.Custom([F.Curve]) }) {
            var freeXPayload = AdjustmentTransfer.Capture(scope, Edit(new Adjustments { HDR = hdrFreeX }), context);
            Check(freeXPayload.Source.HdrProcessingVersion == 10 &&
                AdjustmentTransfer.Prepare(AdjustmentPayload.Parse(freeXPayload.ToJson()), Edit(hdrTarget), context).Settings.HDR!.ToneSettings.Curve == hdrFreeX.ToneSettings.Curve,
                $"HDR v10 free endpoint X transfer round-trips ({scope})");
        }
        var all = AdjustmentTransfer.Capture(AdjustmentScope.Modified, Edit(state), context);
        Check(all.Fields.SetEquals([F.SCurve, F.Curve]), "Modified scope includes inactive scalar and selected custom mode");
        var target = new Adjustments(); target.Set(Parameter.ToneCurve, -.25);
        var partial = AdjustmentTransfer.Capture(AdjustmentScope.Custom([F.Curve]), Edit(state), context);
        var pasted = AdjustmentTransfer.Prepare(AdjustmentPayload.Parse(partial.ToJson()), Edit(target), context).Settings.Restore();
        Check(pasted.Curve == curve && pasted[Parameter.ToneCurve] == -.25, "Curve-only paste leaves legacy scalar untouched");
        var scalar = AdjustmentTransfer.Capture(AdjustmentScope.Custom([F.SCurve]), Edit(state), context);
        Check(AdjustmentTransfer.Prepare(scalar, Edit(pasted), context).Settings.Restore().Curve == curve, "Legacy scalar-only paste keeps custom mode");
        var legacyRecipe = MasterRecipe.All[0] with { SettingsVersion = 3,
            LutFileName = MasterRecipe.All[0].LegacyLutFileName,
            Tone = null, Atmosphere = null, Grading = null, Curve = null,
            Calibration = null, SelectiveColor = null, FilmOptics = null, Grain = null };
        state.ApplyMasterRecipe(legacyRecipe);
        foreach (var strength in new[] { 0.0, .5, 1, 2 }) {
            state.Set(Parameter.Strength, strength);
            Check(state.Curve == curve && state.Request("curve.jpg", null, 32, null).ToneCurve == 0, "Curve is independent of v3 recipe strength");
        }
        state = snapshot.Restore();
        foreach (var scope in new[] { new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.ToneCurve), new(EditorResetKind.Group, EditorAdjustmentGroup.Light) }) {
            var reset = EditorAdjustmentRules.PrepareReset(scope, Edit(state));
            Check(reset.Status == EditorResetStatus.Ready && reset.Candidate!.Settings.Restore().Curve.IsDefault, "Curve mode and points participate in tool/group reset");
        }
        var batch = BatchJob.Create("curve.jpg", snapshot, null, "neutral");
        state.Curve = ToneCurveSettings.Identity;
        Check(JsonSerializer.Deserialize<BatchJob>(JsonSerializer.Serialize(batch))!.Settings.Restore().Curve == curve, "Batch snapshot freezes curve independently of later editing");
        var fullReset = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All), Edit(state));
        Check(fullReset.Status == EditorResetStatus.Ready, "Full reset returns a candidate");
        state = fullReset.Candidate!.Settings.Restore();
        Check(state.Curve.IsDefault, "Full reset returns to legacy identity");
        var v2Config = unpinned.NativeSetV2Config();
        Check(Marshal.SizeOf<Native.ToneCurveParametricConfig>() == 40 &&
            Marshal.SizeOf<Native.ToneCurveSetV2Config>() == 2232 &&
            v2Config.Version == 2 && v2Config.StructSize == 2232 && v2Config.ApplyToLuminosity == 1 &&
            v2Config.Parametric.Version == 1 && v2Config.Parametric.StructSize == 40 &&
            v2Config.Parametric.Highlights == -10f && v2Config.Parametric.Lights == 15f,
            "Tone curve v2 native set config layout matches C ABI");
        Check(!string.IsNullOrWhiteSpace(AdjustmentTransferPresentation.Title(F.CurveApplyToLuminosity)) &&
            !string.IsNullOrWhiteSpace(AdjustmentTransferPresentation.Title(F.CurveParametric)),
            "Selective transfer presentation registers Track A curve fields");
        var v2TransferSource = new Adjustments { Curve = unpinned };
        var v2TransferPayload = AdjustmentTransfer.Capture(AdjustmentScope.Modified, Edit(v2TransferSource), context);
        Check(v2TransferPayload.Fields.Contains(F.CurveApplyToLuminosity) && v2TransferPayload.Fields.Contains(F.CurveParametric),
            "Modified scope captures Track A luminosity and parametric fields");
        var targetSamples = new[] { new ToneCurvePoint(0, 0), new ToneCurvePoint(0.5, 0.5), new ToneCurvePoint(1, 1) };
        var targetInteraction = new CurveTargetInteraction();
        var rev = new HslTargetRevision(1, 2);
        var token = targetInteraction.Begin(new ToneCurveSettings(), ToneCurveChannel.Rgb, rev, targetSamples);
        var nearGraySample = new HslTargetSample(rev, HslTargetAvailability.NearGray, [0.4, 0.4, 0.4], new double[8], false);
        var accepted = targetInteraction.Accept(nearGraySample, token, rev);
        Check(accepted != null && accepted.Mode == ToneCurveMode.Custom && accepted.Points.Count == 3,
            "Curve target interaction accepts NearGray and auto-switches legacy to custom");
        var dragged = targetInteraction.Move(20.0);
        Check(dragged != null && Math.Abs(dragged.Points[1].Y - 0.5) < 1e-9,
            "Curve target interaction applies vertical drag delta/200");
        var cancelled = targetInteraction.Cancel();
        Check(cancelled == new ToneCurveSettings(), "Curve target cancel reverts to original settings");
        RunLightroomParityVectorChecks();
        RunCanvasMouseChecks();
        Console.WriteLine("PASS: curve precision, persistence, immutable snapshots, native adapter, selective transfer, reset, batch, Lightroom vectors and WPF canvas");
    }

    private static void CheckNear(double actual, double expected, double tol, string message) =>
        Check(Math.Abs(actual - expected) <= tol, $"{message}: actual={actual:R}, expected={expected:R}");

    private static void CheckFivePointY(ToneCurveShape shape, double[] expectedY, double tol, string label)
    {
        double[] expectedX = [0.0, 0.25, 0.5, 0.75, 1.0];
        Check(shape.Mode == ToneCurveMode.Custom && shape.Points.Count == 5, $"{label}: expected 5 custom points");
        for (var i = 0; i < 5; i++)
        {
            CheckNear(shape.Points[i].X, expectedX[i], 1e-12, $"{label} X[{i}]");
            CheckNear(shape.Points[i].Y, expectedY[i], tol, $"{label} Y[{i}]");
        }
    }

    private static void RunLightroomParityVectorChecks()
    {
        // 1. 预设点归一化坐标（保留 8 位核对）与 1e-6 自定义容差
        var med = ToneCurvePointPresets.MediumContrastShape;
        (double X, double Y)[] medExpected =
        [
            (0.0, 0.0),
            (0.12549020, 0.08627451),
            (0.25098039, 0.21960784),
            (0.50196078, 0.50196078),
            (0.75294118, 0.76862745),
            (1.0, 1.0),
        ];
        Check(med.Points.Count == 6 && ToneCurvePointPresets.Detect(med, 0) == ToneCurvePointPreset.MediumContrast,
            "Medium contrast preset detected");
        for (var i = 0; i < 6; i++)
        {
            CheckNear(med.Points[i].X, medExpected[i].X, 1e-8, $"MediumContrast[{i}].X");
            CheckNear(med.Points[i].Y, medExpected[i].Y, 1e-8, $"MediumContrast[{i}].Y");
        }
        var medNudgedCustom = med.Moving(2, med.Points[2].X, 0.219609);
        Check(ToneCurvePointPresets.Detect(medNudgedCustom, 0) == ToneCurvePointPreset.Custom,
            "Nudging 3rd point Y to 0.219609 (> 1e-6) switches preset detection to Custom");
        var medWithinTol = med.Moving(2, med.Points[2].X, med.Points[2].Y + 5e-7);
        Check(ToneCurvePointPresets.Detect(medWithinTol, 0) == ToneCurvePointPreset.MediumContrast,
            "Nudge within 1e-6 tolerance remains MediumContrast");

        var strong = ToneCurvePointPresets.StrongContrastShape;
        (double X, double Y)[] strongExpected =
        [
            (0.0, 0.0),
            (0.12549020, 0.06274510),
            (0.25098039, 0.19607843),
            (0.50196078, 0.50196078),
            (0.75294118, 0.79215686),
            (1.0, 1.0),
        ];
        Check(strong.Points.Count == 6 && ToneCurvePointPresets.Detect(strong, 0) == ToneCurvePointPreset.StrongContrast,
            "Strong contrast preset detected");
        for (var i = 0; i < 6; i++)
        {
            CheckNear(strong.Points[i].X, strongExpected[i].X, 1e-8, $"StrongContrast[{i}].X");
            CheckNear(strong.Points[i].Y, strongExpected[i].Y, 1e-8, $"StrongContrast[{i}].Y");
        }
        Check(ToneCurvePointPresets.Detect(new ToneCurveShape(), 0) == ToneCurvePointPreset.Linear &&
              ToneCurvePointPresets.Detect(ToneCurveShape.Identity, 0) == ToneCurvePointPreset.Linear &&
              ToneCurvePointPresets.Detect(new ToneCurveShape(), 15) == ToneCurvePointPreset.Custom,
            "Linear and legacy S-curve preset detection");

        // 2. SDR 旧 S 曲线 5 点换算
        CheckFivePointY(ToneCurveShape.FromLegacySCurve(25, isHdr: false), [0.0, 0.21210709, 0.50947323, 0.78789291, 1.0], 1e-7, "SDR S-curve +25");
        CheckFivePointY(ToneCurveShape.FromLegacySCurve(50, isHdr: false), [0.0, 0.16294494, 0.52176376, 0.83705506, 1.0], 1e-7, "SDR S-curve +50");
        CheckFivePointY(ToneCurveShape.FromLegacySCurve(-40, isHdr: false), [0.0, 0.31660426, 0.48334894, 0.68339574, 1.0], 1e-7, "SDR S-curve -40");
        CheckFivePointY(ToneCurveShape.FromLegacySCurve(100, isHdr: false), [0.0, 0.05000000, 0.55000000, 0.95000000, 1.0], 1e-7, "SDR S-curve +100");

        // 3. HDR 旧 S 曲线 5 点换算
        CheckFivePointY(ToneCurveShape.FromLegacySCurve(14, isHdr: true), [0.0, 0.24125000, 0.5, 0.75875000, 1.0], 1e-8, "HDR S-curve +14");
        CheckFivePointY(ToneCurveShape.FromLegacySCurve(-80, isHdr: true), [0.0, 0.30000000, 0.5, 0.70000000, 1.0], 1e-8, "HDR S-curve -80");

        // 4. 中途切慢速（Alt / Shift 0.25x 无跳变、无取消）与 5. 方向键步进、未选中 Delete 无动作、Ctrl+左右选点
        var sessionCurve = ToneCurveSettings.Identity.Inserting(0.40, 0.40);
        int? sessionSelected = 1;
        var sessionLegacy = 0.0;
        var sessionBegins = 0;
        var sessionEnds = 0;
        var sessionCancels = 0;
        var inputSession = new ToneCurveInputSession();
        inputSession.Configure(new ToneCurveInputConfiguration(
            Read: () => sessionCurve,
            Selected: () => sessionSelected,
            Scope: "vec",
            Fine: false,
            Enabled: true,
            IsHdr: false,
            ReadLegacyPercent: () => sessionLegacy,
            ClearLegacy: () => sessionLegacy = 0,
            EvaluateY: null,
            IsCurrent: () => true,
            Prepare: () => true,
            Begin: () => { sessionBegins++; return true; },
            Select: idx => sessionSelected = idx,
            Change: (next, _) => sessionCurve = next,
            End: () => sessionEnds++,
            Cancel: () => sessionCancels++));

        Check(inputSession.Begin(0.40, 0.40, 0.05, 0.05, fine: false), "Mid-drag vector begin");
        inputSession.Move(0.50, 0.60, fine: false);
        CheckNear(sessionCurve.Points[1].X, 0.50, 1e-12, "Normal drag X");
        CheckNear(sessionCurve.Points[1].Y, 0.60, 1e-12, "Normal drag Y");
        inputSession.SetFine(true);
        CheckNear(sessionCurve.Points[1].X, 0.50, 1e-12, "Pressing Alt stationary does not jump X");
        CheckNear(sessionCurve.Points[1].Y, 0.60, 1e-12, "Pressing Alt stationary does not jump Y");
        inputSession.Move(0.50, 0.80, fine: true);
        CheckNear(sessionCurve.Points[1].X, 0.50, 1e-12, "Fine drag X");
        CheckNear(sessionCurve.Points[1].Y, 0.65, 1e-12, "Fine drag Y (0.60 + 0.20 * 0.25)");
        inputSession.SetFine(false);
        inputSession.Move(0.50, 0.75, fine: false);
        CheckNear(sessionCurve.Points[1].X, 0.50, 1e-12, "Resumed normal drag X");
        CheckNear(sessionCurve.Points[1].Y, 0.60, 1e-12, "Resumed normal drag Y (0.65 - 0.05 * 1.0)");
        inputSession.End();
        Check(sessionCancels == 0 && sessionBegins == 1 && sessionEnds == 1, "Mid-drag speed toggle completes in one gesture without cancelling");

        sessionCurve = ToneCurveSettings.Identity.Inserting(0.5, 0.5);
        sessionSelected = 1;
        Check(inputSession.Key(vertical: 1.0, coarse: false), "Arrow Up 1");
        Check(inputSession.Key(vertical: 1.0, coarse: false), "Arrow Up 2");
        Check(inputSession.Key(vertical: 1.0, coarse: true), "Shift+Arrow Up 1");
        CheckNear(sessionCurve.Points[1].Y, 0.5470588235294118, 1e-15, "Arrow stepping 0.5 + 12/255");
        Check(ToneCurveCoordinateBar.NormalizedToSdrByte(sessionCurve.Points[1].Y) == 140, "SDR display round(y * 255) == 140");

        var beforeUnselectedKey = sessionCurve;
        sessionSelected = null;
        Check(!inputSession.Key(vertical: 1.0) && !inputSession.Key(remove: true) && sessionCurve == beforeUnselectedKey,
            "Arrow and Delete keys do nothing when no point is selected");
        Check(inputSession.CycleSelection(1) && sessionSelected == 0, "Ctrl+Right selects first point when none selected");
        Check(!inputSession.Key(remove: true) && sessionCurve == beforeUnselectedKey, "Delete does nothing on endpoint");
        Check(inputSession.CycleSelection(1) && sessionSelected == 1, "Ctrl+Right advances to interior point");

        // 旧 S 曲线：点在 5 节点上不移动不换算、不记撤销；拖动立即换算并清零旧值
        sessionCurve = new ToneCurveSettings();
        sessionLegacy = 50.0;
        sessionSelected = null;
        var beginsBeforeStationary = sessionBegins;
        Check(inputSession.Begin(0.25, 0.16294494, 0.05, 0.05), "Stationary click on legacy S-curve node starts pending state");
        inputSession.End();
        Check(sessionCurve.Mode == ToneCurveMode.Legacy && Math.Abs(sessionLegacy - 50.0) < 1e-12 && sessionBegins == beginsBeforeStationary,
            "Stationary click on legacy S-curve node does not convert or open undo transaction");
        Check(inputSession.Begin(0.25, 0.16294494, 0.05, 0.05), "Drag on legacy S-curve node starts");
        inputSession.Move(0.25, 0.22);
        inputSession.End();
        Check(sessionCurve.Mode == ToneCurveMode.Custom && sessionCurve.Points.Count == 5 && Math.Abs(sessionLegacy) < 1e-12 &&
              sessionBegins == beginsBeforeStationary + 1,
            "Dragging legacy S-curve node converts to 5 points and clears legacy S-curve in single transaction");

        // 6. 参数曲线上下拖与 7. 分割点边界
        var paramVal = new ToneCurveParametric();
        ToneCurveParametricSplit? paramSplit = null;
        ToneCurveParametricBand? activeBand = null;
        var paramSession = new ToneCurveParametricSession();
        paramSession.Configure(new ToneCurveParametricInputConfiguration(
            Read: () => paramVal,
            SelectedSplit: () => paramSplit,
            Scope: "pvec",
            Fine: false,
            Enabled: true,
            IsCurrent: () => true,
            Prepare: () => true,
            Begin: () => true,
            SelectSplit: s => paramSplit = s,
            ActiveBandChanged: b => activeBand = b,
            Change: (next, _) => paramVal = next,
            End: () => { },
            Cancel: () => { }));

        Check(paramSession.Begin(0.35, 0.40, 0.04, 0.04, fine: false) && activeBand == ToneCurveParametricBand.Darks,
            "Parametric drag at x=0.35 hits Darks band");
        paramSession.Move(0.35, 0.475, fine: false);
        CheckNear(paramVal.Darks, 50.0, 1e-9, "Parametric Darks dy=+0.075 -> +50.0");
        paramSession.SetFine(true);
        paramSession.Move(0.35, 0.535, fine: true);
        CheckNear(paramVal.Darks, 60.0, 1e-9, "Parametric Darks hold Alt dy=+0.06 -> +60.0");
        paramSession.End();

        paramVal = new ToneCurveParametric();
        Check(paramSession.Begin(0.25, 0.01, 0.04, 0.04, fine: false) && paramSplit == ToneCurveParametricSplit.Shadow,
            "Hit bottom shadow split triangle");
        paramSession.Move(0.60, 0.01, fine: false);
        CheckNear(paramVal.SplitShadow, 0.45, 1e-9, "split_shadow dragged to 0.60 clamps to hard max 0.45");
        paramSession.End();

        paramVal = new ToneCurveParametric().SettingSplit(ToneCurveParametricSplit.Midtone, 0.30);
        CheckNear(paramVal.SettingSplit(ToneCurveParametricSplit.Shadow, 0.40).SplitShadow, 0.28, 1e-9,
            "split_shadow clamps to split_midtone - 0.02 = 0.28");

        // 8. 坐标换算（SDR 0..255 与 HDR -8.00..+8.00 EV）
        Check(ToneCurveCoordinateBar.NormalizedToSdrByte(186.0 / 255.0) == 186, "SDR 186/255 -> 186");
        var linearSamples = new ToneCurvePoint[] { new(0, 0), new(1, 1) };
        Check(ToneCurveCoordinateBar.FormatHoverReadout(0.25, linearSamples, horizontal: true, hdr: true) == "-4.00" &&
              ToneCurveCoordinateBar.FormatHoverReadout(0.50, linearSamples, horizontal: true, hdr: true) == "0.00" &&
              ToneCurveCoordinateBar.FormatHoverReadout(0.8125, linearSamples, horizontal: true, hdr: true) == "+5.00" &&
              ToneCurveCoordinateBar.FormatHoverReadout(null, linearSamples, horizontal: true, hdr: false) == "—",
            "HDR EV and empty hover readouts match specification");

        // 目标工具：参数曲线模式调对应明暗段；旧 S 曲线上一旦换算，拖回起点（delta=0）仍保持换算后 5 点状态，绝不退回直线
        var paramTarget = new CurveTargetInteraction();
        var rev = new HslTargetRevision(3, 4);
        var pTok = paramTarget.Begin(new ToneCurveSettings(), ToneCurveChannel.Rgb, rev, linearSamples, isParametric: true);
        var darkSample = new HslTargetSample(rev, HslTargetAvailability.Available, [0.35, 0.35, 0.35], new double[8], false);
        Check(paramTarget.Accept(darkSample, pTok, rev) != null && paramTarget.SelectedParametricBand == ToneCurveParametricBand.Darks,
            "Parametric target tool picks Darks band for luma 0.35");
        var paramMoved = paramTarget.Move(40.0);
        Check(paramMoved != null && Math.Abs(paramMoved.Parametric.Darks - 20.0) < 1e-9,
            "Parametric target tool applies delta * 0.5 to sampled band");

        var legacySamples = Enumerable.Range(0, 257)
            .Select(i => { var px = i / 256.0; return new ToneCurvePoint(px, ToneCurveShape.EvaluateSdrLegacySCurve(px, 50.0)); })
            .ToArray();
        var legacyTarget = new CurveTargetInteraction();
        var lTok = legacyTarget.Begin(new ToneCurveSettings(), ToneCurveChannel.Rgb, rev, legacySamples, legacyPercent: 50.0);
        var quarterSample = new HslTargetSample(rev, HslTargetAvailability.Available, [0.16294494, 0.16294494, 0.16294494], new double[8], false);
        var legacyAccepted = legacyTarget.Accept(quarterSample, lTok, rev);
        Check(legacyAccepted != null && legacyAccepted.Mode == ToneCurveMode.Legacy && !legacyTarget.ActiveConvertedLegacy,
            "Stationary target click on legacy S-curve node does not prematurely convert before drag");
        var draggedUp = legacyTarget.Move(30.0);
        Check(draggedUp != null && draggedUp.Mode == ToneCurveMode.Custom && draggedUp.Points.Count == 5 &&
              legacyTarget.ActiveConvertedLegacy,
            "Target drag on legacy S-curve materializes and latches 5-point custom curve");
        var draggedBackToOrigin = legacyTarget.Move(0.0);
        Check(draggedBackToOrigin != null &&
              draggedBackToOrigin.Mode == ToneCurveMode.Custom &&
              draggedBackToOrigin.Points.Count == 5 &&
              legacyTarget.ActiveConvertedLegacy &&
              Math.Abs(draggedBackToOrigin.Points[1].Y - 0.16294494) < 1e-6,
            "Dragging target tool back to delta=0 keeps latched 5-point S-curve and never collapses to legacy flat line");
    }

    private static void RunCanvasMouseChecks()
    {
        Exception? staFailure = null;
        var sta = new Thread(() =>
        {
            try
            {
                var canvas = new ToneCurveCanvas
                {
                    Width = 228,
                    Height = 168,
                    DisplaySampler = static (settings, _, _, _, _, _) =>
                        settings.Mode == ToneCurveMode.Custom ? settings.Points : ToneCurveShape.Identity.Points,
                };
                canvas.Measure(new Size(228, 168));
                canvas.Arrange(new Rect(0, 0, 228, 168));

                var captured = false;
                var lostCaptureEvents = 0;
                var gestureCompletedCount = 0;
                var gestureCancelledCount = 0;
                var commits = 0;
                int? selected = 0;
                var showParametric = false;
                var current = ToneCurveSettings.Identity;
                var beforeGesture = current;

                canvas.CaptureMouseOverride = () => { captured = true; return true; };
                canvas.ReleaseMouseCaptureOverride = () =>
                {
                    if (!captured) return;
                    captured = false;
                    lostCaptureEvents++;
                    canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0)
                    {
                        RoutedEvent = UIElement.LostMouseCaptureEvent,
                        Source = canvas,
                    });
                };
                canvas.SelectedPointChanged += idx => selected = idx;
                canvas.AddHandler(ParameterRow.GestureStartedEvent, new RoutedEventHandler((_, _) => beforeGesture = current));
                canvas.AddHandler(ParameterRow.GestureCompletedEvent, new RoutedEventHandler((_, _) => gestureCompletedCount++));
                canvas.AddHandler(ParameterRow.GestureCancelledEvent, new RoutedEventHandler((_, _) =>
                {
                    gestureCancelledCount++;
                    current = beforeGesture;
                }));
                canvas.Changed += (next, interactive) =>
                {
                    current = next;
                    if (!interactive) commits++;
                    canvas.Refresh(
                        current,
                        "photo-1",
                        selected,
                        ToneCurveChannel.Rgb,
                        nextShowSplitMarkers: showParametric,
                        nextAllowsPointEditing: !showParametric,
                        nextAllowsParametricEditing: showParametric);
                };

                static Point Pt(double nx, double ny) =>
                    new(ToneCurveCanvas.PlotInset + nx * 200.0, ToneCurveCanvas.PlotInset + (1.0 - ny) * 140.0);
                canvas.Refresh(current, "photo-1", 0, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);

                // 点击空白处：在当前曲线上无跳变插入点（x=0.5 落在 y=0.5），再按指针相对位移 +0.05 拖到 y=0.55
                Check(canvas.HandleLeftButtonDown(Pt(0.5, 0.55), clickCount: 1, nowMsOverride: 1000), "Click 1 on empty curve space starts insertion");
                Check(Math.Abs(current.Points[1].Y - 0.5) < 1e-12, "Empty-space click inserts directly on curve without jump");
                Check(canvas.HandlePointerMove(Pt(0.5, 0.60)), "Relative drag newly inserted point by +0.05 to 0.55");
                Check(canvas.HandleLeftButtonUp(Pt(0.5, 0.60)), "Click 1 release succeeds");
                Check(current.Points.Count == 3 && commits == 1 && lostCaptureEvents == 1, "Click 1 inserts one interior point and fires LostMouseCapture");
                Check(canvas.HandleLeftButtonDown(Pt(0.5, 0.55), clickCount: 2, nowMsOverride: 1100), "Click 2 after empty-space insertion selects instead of deleting");
                Check(canvas.HandleLeftButtonUp(Pt(0.5, 0.55)), "Click 2 release succeeds");
                Check(current.Points.Count == 3, "Newly inserted point survives accidental double-click on empty curve space");

                var lostBefore = lostCaptureEvents;
                Check(canvas.HandleLeftButtonDown(Pt(0.5, 0.55), clickCount: 1, nowMsOverride: 2000), "Click 1 on existing interior point starts selection");
                Check(canvas.HandleLeftButtonUp(Pt(0.5, 0.55)), "Click 1 release on existing interior point succeeds");
                Check(lostCaptureEvents == lostBefore + 1 && current.Points.Count == 3, "ReleaseMouseCapture synchronously dispatched LostMouseCapture");
                Check(!canvas.HandleLeftButtonDown(Pt(0.5, 0.55), clickCount: 2, nowMsOverride: 2120) || current.Points.Count == 2, "Click 2 within double-click window deletes interior point");
                Check(current.Points.Count == 2 && commits == 2, "Windows double-click deletes existing interior point cleanly");

                current = ToneCurveSettings.Identity.Inserting(0.5, 0.55);
                canvas.Refresh(current, "photo-1", 1, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);
                Check(canvas.HandleLeftButtonDown(Pt(0.5, 0.55), clickCount: 1, nowMsOverride: 3000), "Jitter Click 1 down");
                Check(canvas.HandlePointerMove(Pt(0.505, 0.555)), "Sub-threshold 1px jitter move");
                Check(canvas.HandleLeftButtonUp(Pt(0.505, 0.555)), "Jitter Click 1 up");
                Check(current.Points.Count == 3 && commits == 3, "Jitter Click 1 committed slight nudge");
                _ = canvas.HandleLeftButtonDown(Pt(0.505, 0.555), clickCount: 2, nowMsOverride: 3150);
                Check(current.Points.Count == 2 && commits == 4, "Double-click delete survives sub-threshold jitter and Refresh");

                current = ToneCurveSettings.Identity.Inserting(0.4, 0.4);
                canvas.Refresh(current, "photo-1", 1, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);
                Check(canvas.HandleLeftButtonDown(Pt(0.4, 0.4), clickCount: 1, nowMsOverride: 4000), "Drag Click 1 down");
                Check(canvas.HandlePointerMove(Pt(0.4, 0.65)), "Significant drag move");
                Check(canvas.HandleLeftButtonUp(Pt(0.4, 0.65)), "Drag Click 1 up");
                Check(canvas.HandleLeftButtonDown(Pt(0.4, 0.65), clickCount: 2, nowMsOverride: 4100), "Quick click after significant drag selects without deleting");
                Check(canvas.HandleLeftButtonUp(Pt(0.4, 0.65)), "Quick click release");
                Check(current.Points.Count == 3 && Math.Abs(current.Points[1].Y - 0.65) < 1e-12, "Significant drag disarms quick second-click deletion");

                Check(canvas.HandleLeftButtonDown(Pt(0.4, 0.65), clickCount: 1, nowMsOverride: 5000), "Mid-drag capture-loss down");
                Check(canvas.HandlePointerMove(Pt(0.4, 0.80)), "Mid-drag move to 0.80");
                Check(Math.Abs(current.Points[1].Y - 0.80) < 1e-12, "Interactive preview reached 0.80 before capture loss");
                captured = false;
                canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0)
                {
                    RoutedEvent = UIElement.LostMouseCaptureEvent,
                    Source = canvas,
                });
                canvas.Refresh(current, "photo-1", selected, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);
                Check(gestureCancelledCount == 1 && current.Points.Count == 3 && Math.Abs(current.Points[1].Y - 0.65) < 1e-12,
                    "Involuntary mid-drag LostMouseCapture cancels gesture and restores pre-drag curve");

                Check(canvas.HandleLeftButtonDown(Pt(0.4, 0.65), clickCount: 1, nowMsOverride: 6000), "Drag-out down");
                Check(canvas.HandlePointerMove(Pt(0.4, -0.20)), "Drag outside bottom margin");
                Check(current.Points.Count == 2, "Dragging interior point outside bounds previews removal");
                Check(canvas.HandlePointerMove(Pt(0.45, 0.60)), "Drag back inside bounds");
                Check(current.Points.Count == 3 && Math.Abs(current.Points[1].X - 0.45) < 1e-12 && Math.Abs(current.Points[1].Y - 0.60) < 1e-12,
                    "Dragging back inside bounds before release restores interior point");
                Check(canvas.HandlePointerMove(Pt(1.20, 0.60)), "Drag outside right margin");
                Check(canvas.HandleLeftButtonUp(Pt(1.20, 0.60)), "Release outside bounds");
                Check(current.Points.Count == 2, "Releasing outside bounds commits interior point deletion");

                // 右键只弹上下文菜单（不再直接删点），进行中的拖动先取消；菜单项启用状态符合命中点类型
                current = ToneCurveSettings.Identity.Inserting(0.3, 0.35);
                canvas.CanResetChannel = () => true;
                canvas.OnResetChannel = () => { };
                canvas.CanResetAll = () => true;
                canvas.OnResetAll = () => { };
                canvas.Refresh(current, "photo-1", 1, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);
                Check(canvas.HandleLeftButtonDown(Pt(0.3, 0.35), clickCount: 1, nowMsOverride: 6500) &&
                      canvas.HandlePointerMove(Pt(0.3, 0.75)), "Start drag before right-click menu");
                var interiorMenu = canvas.BuildContextMenu(Pt(0.3, 0.35));
                canvas.Refresh(current, "photo-1", selected, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);
                Check(!canvas.IsDragging && current.Points.Count == 3 && Math.Abs(current.Points[1].Y - 0.35) < 1e-12,
                    "Opening context menu cancels active drag and does not immediately delete interior point");
                var deleteInteriorItem = (System.Windows.Controls.MenuItem)interiorMenu.Items[0]!;
                Check(deleteInteriorItem.IsEnabled, "Context menu enables Delete Control Point when hitting interior point");
                var endpointMenu = canvas.BuildContextMenu(Pt(0.0, 0.0));
                Check(!((System.Windows.Controls.MenuItem)endpointMenu.Items[0]!).IsEnabled,
                    "Context menu disables Delete Control Point on endpoint");
                deleteInteriorItem.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.MenuItem.ClickEvent));
                Check(current.Points.Count == 2, "Clicking Delete Control Point menu item deletes interior point");

                Check(canvas.HandleLeftButtonDown(Pt(0.0, 0.0), clickCount: 1, nowMsOverride: 7000) && canvas.HandleLeftButtonUp(Pt(0.0, 0.0)), "Endpoint Click 1");
                Check(canvas.HandleLeftButtonDown(Pt(0.0, 0.0), clickCount: 2, nowMsOverride: 7100) && canvas.HandleLeftButtonUp(Pt(0.0, 0.0)) && current.Points.Count == 2,
                    "Double-clicking endpoint never deletes endpoint");
                showParametric = true;
                canvas.Refresh(current, "photo-1", 0, ToneCurveChannel.Rgb, nextShowSplitMarkers: true, nextAllowsPointEditing: false, nextAllowsParametricEditing: true);
                Check(canvas.HandleLeftButtonDown(Pt(0.35, 0.40), clickCount: 1, nowMsOverride: 8000) &&
                      canvas.HandlePointerMove(Pt(0.35, 0.475)) &&
                      canvas.HandleLeftButtonUp(Pt(0.35, 0.475)) &&
                      current.Points.Count == 2 && Math.Abs(current.Parametric.Darks - 50.0) < 1e-9,
                    "Parametric view drags band amplitude on canvas without inserting control points");
                Check(gestureCompletedCount >= 6, "Completed gestures emit GestureCompletedEvent");
            }
            catch (Exception ex)
            {
                staFailure = ex;
            }
            finally
            {
                Dispatcher.CurrentDispatcher.InvokeShutdown();
            }
        });
        sta.SetApartmentState(ApartmentState.STA);
        sta.Start();
        sta.Join();
        if (staFailure != null) ExceptionDispatchInfo.Capture(staFailure).Throw();
    }
}
