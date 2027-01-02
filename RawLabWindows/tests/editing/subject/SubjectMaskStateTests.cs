using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class SubjectMaskStateTests
{
    private static LocalMaskRasterParams Found => ImageMaskBrushTests.Raster;

    /// <summary>一张假的照片和假的识别。识别、下载、等待都停在测试手里，不靠时间。</summary>
    private sealed class Editor
    {
        internal SubjectMaskPhoto? Photo = new("a.dng", 1, new LensSettings(), X3fMode.Normal);
        internal bool CanSelect = true, CanWrite = true, Fits = true, HasRoom = true;
        internal readonly List<LocalMaskRasterParams> Added = [];
        internal readonly List<SubjectMaskTarget> AddedTargets = [];
        internal sealed record Detection(SubjectMaskLevel Limit, CancellationToken Token, TaskCompletionSource<SubjectMaskDetection> Result);
        internal sealed record Download(SubjectMaskLevel Level, CancellationToken Token, Action<AIModelInstallPhase> Report, TaskCompletionSource Done);
        internal readonly List<Detection> Detections = [];
        internal readonly List<Download> Downloads = [];
        internal readonly List<string> Logs = [];
        internal TaskCompletionSource? Pause;
        internal int Changes;
        internal readonly SubjectMaskState State;

        internal Editor() => State = new(new(
            () => Photo,
            // 与真正的记录一样，只看会移动画面的设置。
            photo => photo.Lens.Distortion ? ";lens=ed07aff9" : ";lens=off",
            () => CanSelect,
            () => CanWrite,
            (_, limit, token) => Add(Detections, new(limit, token, new())).Result.Task,
            (level, token, report) => Add(Downloads, new(level, token, report, new())).Done.Task,
            level => level == SubjectMaskLevel.Fine ? 90_400_000UL : 40_000_000UL,
            (raster, target) =>
            {
                if (Fits)
                {
                    Added.Add(raster);
                    AddedTargets.Add(target);
                }
                return Fits;
            },
            () => (Pause = new()).Task,
            Logs.Add,
            () => Changes++,
            () => HasRoom));

        private static T Add<T>(List<T> list, T item) { list.Add(item); return item; }
        internal void Finish(SubjectMaskOutcome outcome, SubjectMaskLevel level = SubjectMaskLevel.Fine, string? message = null) =>
            Detections[^1].Result.SetResult(new(outcome, level, outcome == SubjectMaskOutcome.Ok ? Found : null, message));
        internal LocalMaskStackSettings Masks(params LocalMaskRasterParams[] rasters) =>
            new(rasters.Select((raster, i) => new LocalMaskLayer(id: $"m{i}", components: [new(LocalMaskComponentKind.Raster, id: "c", raster: raster)])));
    }

    [Fact]
    public void AResultBecomesOneMarkedMask()
    {
        var editor = new Editor();
        editor.State.Select();
        Assert.Equal((SubjectMaskPhase.Detecting, false), (editor.State.Phase, editor.State.CanSelect));
        Assert.Equal(Loc.Text("正在识别主体…"), editor.State.ProgressText());
        // 桌面没有档位菜单：总是要最细的一档，由核心按内存降。
        Assert.Equal(SubjectMaskLevel.Fine, editor.Detections[0].Limit);
        editor.State.Select();
        Assert.Single(editor.Detections);

        editor.Finish(SubjectMaskOutcome.Ok);
        Assert.Equal(new LocalMaskRasterParams(3, 2, Found.Data, "apple-vision/subject/1;lens=off", rect: ImageMaskBrushTests.Part), Assert.Single(editor.Added));
        Assert.Equal((SubjectMaskPhase.Idle, SubjectMaskNotice.None, true), (editor.State.Phase, editor.State.Notice, editor.State.CanSelect));
        Assert.Equal("", editor.State.ProgressText() + editor.State.NoticeText());
    }

    [Fact]
    public void ACancelledDetectionNeverWrites()
    {
        var editor = new Editor();
        editor.State.Select();
        editor.State.Cancel();
        Assert.True(editor.Detections[0].Token.IsCancellationRequested);
        // 界面马上回到空闲，但显卡和模型文件要等它真正停下才算空出来。
        Assert.Equal((SubjectMaskPhase.Idle, true, true), (editor.State.Phase, editor.State.IsDetecting, editor.State.UsesModels));

        editor.State.Select();
        var changes = editor.Changes;
        editor.Detections[0].Result.SetResult(new(SubjectMaskOutcome.Ok, Raster: Found));
        Assert.Empty(editor.Added);
        Assert.Equal((SubjectMaskPhase.Detecting, changes + 1), (editor.State.Phase, editor.Changes));
        editor.Finish(SubjectMaskOutcome.Ok);
        Assert.Single(editor.Added);
        Assert.False(editor.State.UsesModels);
    }

    [Fact]
    public void AnotherPhotoOrHdrEditingDropsTheResult()
    {
        foreach (var next in new SubjectMaskPhoto?[] { new("b.dng", 2, new LensSettings(), X3fMode.Normal), new("a.dng", 2, new LensSettings(), X3fMode.Normal), null })
        {
            // 换照片时界面会刷新，识别马上停下。
            var editor = new Editor();
            editor.State.Sync(new());
            editor.State.Select();
            editor.Photo = next;
            editor.State.Sync(new());
            Assert.True(editor.Detections[0].Token.IsCancellationRequested);
            Assert.Equal(SubjectMaskPhase.Idle, editor.State.Phase);

            // 结果抢在刷新之前到，也不能写进新照片。
            editor = new Editor();
            editor.State.Sync(new());
            editor.State.Select();
            editor.Photo = next;
            editor.Finish(SubjectMaskOutcome.Ok);
            Assert.Empty(editor.Added);
            Assert.Equal((SubjectMaskPhase.Idle, SubjectMaskNotice.None), (editor.State.Phase, editor.State.Notice));
        }
    }

    [Fact]
    public void ChangedLensOrX3fSettingsDropTheResult()
    {
        foreach (var change in new Func<SubjectMaskPhoto, SubjectMaskPhoto>[]
                 { p => p with { Lens = new LensSettings(Distortion: true) }, p => p with { X3fMode = X3fMode.Legacy } })
            foreach (var outcome in new[] { SubjectMaskOutcome.Ok, SubjectMaskOutcome.Failed })
            {
                var editor = new Editor();
                editor.State.Sync(new());
                editor.State.Select();
                editor.Photo = change(editor.Photo!);
                editor.State.Sync(new());
                editor.Finish(outcome);
                Assert.Empty(editor.Added);
                Assert.Equal(Loc.Text("照片设置已变化，请重新选择主体。"), editor.State.NoticeText());
                Assert.True(editor.State.CanSelect);
            }

        // 暗角不移动画面，结果照样能用。
        var same = new Editor();
        same.State.Select();
        same.Photo = same.Photo! with { Lens = new LensSettings(Vignetting: true) };
        same.Finish(SubjectMaskOutcome.Ok);
        Assert.Single(same.Added);
    }

    [Fact]
    public void AResultWaitsUntilTheUserIsDone()
    {
        var editor = new Editor { CanWrite = false };
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.Ok);
        editor.Pause!.SetResult();
        Assert.Empty(editor.Added);
        Assert.Equal(SubjectMaskPhase.Detecting, editor.State.Phase);
        editor.CanWrite = true;
        editor.Pause!.SetResult();
        Assert.Single(editor.Added);

        // 等的时候仍能取消，镜头设置变了也仍然作废。
        editor = new Editor { CanWrite = false };
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.Ok);
        editor.State.Cancel();
        editor.CanWrite = true;
        editor.Pause!.SetResult();
        Assert.Empty(editor.Added);

        editor = new Editor { CanWrite = false };
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.Ok);
        editor.Photo = editor.Photo! with { Lens = new LensSettings(Distortion: true) };
        editor.CanWrite = true;
        editor.Pause!.SetResult();
        Assert.Empty(editor.Added);
        Assert.Equal(SubjectMaskNotice.Outdated, editor.State.Notice);
    }

    [Theory]
    [InlineData((int)SubjectMaskOutcome.NoSubject, "没有找到明显的主体。")]
    [InlineData((int)SubjectMaskOutcome.DeviceMissing, "所选 AI 显卡不可用，请在设置中重新选择。")]
    [InlineData((int)SubjectMaskOutcome.OutOfMemory, "可用内存不够。请关掉一些应用后再试。")]
    [InlineData((int)SubjectMaskOutcome.MaskTooLarge, "主体轮廓太复杂，蒙版超出大小上限。")]
    [InlineData((int)SubjectMaskOutcome.Failed, "选择主体失败，请重试。")]
    [InlineData((int)SubjectMaskOutcome.Cancelled, "选择主体失败，请重试。")]
    public void AFailureSaysWhyAndCanBeRetried(int outcome, string text)
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Finish((SubjectMaskOutcome)outcome, message: "detail");
        Assert.Equal((Loc.Text(text), true), (editor.State.NoticeText(), editor.State.CanSelect));
        Assert.Equal(["detail"], editor.Logs);
        editor.State.Select();
        Assert.Equal((SubjectMaskNotice.None, 2), (editor.State.Notice, editor.Detections.Count));
    }

    [Fact]
    public void AnUnexpectedErrorEndsTheDetection()
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Detections[0].Result.SetException(new IOException("gone"));
        Assert.Equal((SubjectMaskPhase.Idle, SubjectMaskNotice.Failed, false), (editor.State.Phase, editor.State.Notice, editor.State.IsDetecting));
        Assert.Contains("gone", Assert.Single(editor.Logs));
    }

    [Fact]
    public void AnUnsupportedDeviceIsNotAskedAgain()
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.Unsupported);
        editor.Photo = new("b.dng", 2, new LensSettings(), X3fMode.Normal);
        editor.State.Sync(new());
        Assert.Equal((Loc.Text("此设备不支持选择主体。"), false), (editor.State.NoticeText(), editor.State.CanSelect));
    }

    [Fact]
    public void AFullStackSaysSo()
    {
        var fullText = Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。");
        var editor = new Editor { Fits = false };
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.Ok);
        Assert.Equal((SubjectMaskPhase.Idle, fullText), (editor.State.Phase, editor.State.NoticeText()));

        // 额度已满时点“选择主体”，与“选择物体”一样立即提示，不启动识别。
        var noRoom = new Editor { HasRoom = false };
        noRoom.State.Select();
        Assert.Empty(noRoom.Detections);
        Assert.Equal((SubjectMaskPhase.Idle, fullText), (noRoom.State.Phase, noRoom.State.NoticeText()));

        // 识别期间栈满且窗口处于不可写入状态，不无限等待。
        var filledWhileDetecting = new Editor { CanWrite = false };
        filledWhileDetecting.State.Select();
        filledWhileDetecting.HasRoom = false;
        filledWhileDetecting.Finish(SubjectMaskOutcome.Ok);
        Assert.Null(filledWhileDetecting.Pause);
        Assert.Equal((SubjectMaskPhase.Idle, fullText), (filledWhileDetecting.State.Phase, filledWhileDetecting.State.NoticeText()));

        // 下载模型期间栈满（例如涨到 16 层），下载结束后同样提示已满。
        var filledWhileDownloading = new Editor();
        filledWhileDownloading.State.Select();
        filledWhileDownloading.Finish(SubjectMaskOutcome.ModelMissing);
        filledWhileDownloading.State.Download();
        filledWhileDownloading.CanSelect = false;
        filledWhileDownloading.HasRoom = false;
        filledWhileDownloading.Downloads[0].Done.SetResult();
        Assert.Single(filledWhileDownloading.Detections);
        Assert.Equal((SubjectMaskPhase.Idle, fullText), (filledWhileDownloading.State.Phase, filledWhileDownloading.State.NoticeText()));
    }

    [Fact]
    public void TheButtonFollowsTheEditor()
    {
        var editor = new Editor { CanSelect = false };
        Assert.False(editor.State.CanSelect);
        editor.State.Select();
        editor.CanSelect = true;
        editor.Photo = null;
        editor.State.Select();
        Assert.Empty(editor.Detections);
    }

    [Fact]
    public void AMissingModelIsDownloadedAndUsedAtOnce()
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.ModelMissing);
        Assert.Equal(SubjectMaskPhase.NeedsModel, editor.State.Phase);
        Assert.Equal(Loc.Format("使用「{0}」要先下载识别模型，约 {1} MB，只需下载一次。", Loc.Text("选择主体"), 90), editor.State.ProgressText());

        editor.State.Download();
        var download = editor.Downloads[0];
        Assert.Equal((SubjectMaskLevel.Fine, Loc.Format("正在下载识别模型… {0} / {1} MB", 0, 90)), (download.Level, editor.State.ProgressText()));
        download.Report(new(AIModelInstallPhaseKind.Downloading, 45_100_000, 90_400_000));
        Assert.Equal(Loc.Format("正在下载识别模型… {0} / {1} MB", 45, 90), editor.State.ProgressText());
        download.Report(new(AIModelInstallPhaseKind.Verifying));
        Assert.Equal(Loc.Text("正在检查并安装识别模型…"), editor.State.ProgressText());
        Assert.True(editor.State.UsesModels);

        download.Done.SetResult();
        Assert.Equal((SubjectMaskPhase.Detecting, 2, SubjectMaskLevel.Fine), (editor.State.Phase, editor.Detections.Count, editor.Detections[1].Limit));
        editor.Finish(SubjectMaskOutcome.Ok);
        Assert.Single(editor.Added);
    }

    [Fact]
    public void ShortMemoryAsksForTheSmallerModelAndSaysWhy()
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.ModelMissing, SubjectMaskLevel.Balanced);
        Assert.Equal(Loc.Text("可用内存不够。请关掉一些应用后再试。") + "\n" + Loc.Format("使用「{0}」要先下载识别模型，约 {1} MB，只需下载一次。", Loc.Text("选择主体"), 40), editor.State.ProgressText());
        editor.State.Download();
        editor.Downloads[0].Done.SetResult();
        // 只用刚下载的这一档，否则可能马上又要求下载更细的。
        Assert.Equal((SubjectMaskLevel.Balanced, SubjectMaskLevel.Balanced), (editor.Downloads[0].Level, editor.Detections[1].Limit));
    }

    [Theory]
    [InlineData((int)AIModelPackageErrorCode.NetworkUnavailable, "下载没有完成。请检查网络后再试。")]
    [InlineData((int)AIModelPackageErrorCode.NetworkTimeout, "下载没有完成。请检查网络后再试。")]
    [InlineData((int)AIModelPackageErrorCode.HttpNotFound, "暂时下载不到识别模型。请稍后再试，或更新 RawLab。")]
    [InlineData((int)AIModelPackageErrorCode.ArchiveDigestMismatch, "下载的文件不完整，已删除。请重新下载。")]
    [InlineData((int)AIModelPackageErrorCode.InsufficientDiskSpace, "存储空间不够，需要约 {0} MB 可用空间。")]
    [InlineData((int)AIModelPackageErrorCode.DiskFull, "无法保存识别模型。请检查存储空间后再试。")]
    public void AFailedDownloadSaysWhyAndCanBeRetried(int code, string text)
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.ModelMissing);
        editor.State.Download();
        editor.Downloads[0].Done.SetException(new AIModelPackageException((AIModelPackageErrorCode)code, requiredBytes: 250_000_000));
        Assert.Equal((SubjectMaskPhase.NeedsModel, text.Contains("{0}") ? Loc.Format(text, 250) : Loc.Text(text)), (editor.State.Phase, editor.State.NoticeText()));
        editor.State.Download();
        Assert.Equal((SubjectMaskPhase.Downloading, SubjectMaskNotice.None, 2), (editor.State.Phase, editor.State.Notice, editor.Downloads.Count));
    }

    [Fact]
    public void ACancelledDownloadLeavesNoTrace()
    {
        var editor = new Editor();
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.ModelMissing);
        editor.State.Download();
        editor.State.Cancel();
        var download = editor.Downloads[0];
        Assert.True(download.Token.IsCancellationRequested);
        download.Report(new(AIModelInstallPhaseKind.Downloading, 80_000_000, 90_400_000));
        download.Done.SetException(new AIModelPackageException(AIModelPackageErrorCode.Cancelled));
        Assert.Equal((SubjectMaskPhase.Idle, SubjectMaskNotice.None, 1), (editor.State.Phase, editor.State.Notice, editor.Detections.Count));
    }

    [Fact]
    public void ADownloadOutlivesThePhotoButDoesNotSelectOnAnotherOne()
    {
        var editor = new Editor();
        editor.State.Sync(new());
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.ModelMissing);
        editor.State.Download();
        editor.Photo = new("b.dng", 2, new LensSettings(), X3fMode.Normal);
        editor.State.Sync(new());
        Assert.Equal((SubjectMaskPhase.Downloading, false), (editor.State.Phase, editor.Downloads[0].Token.IsCancellationRequested));
        editor.Downloads[0].Done.SetResult();
        Assert.Equal((SubjectMaskPhase.Idle, 1), (editor.State.Phase, editor.Detections.Count));
    }

    [Fact]
    public void MasksMadeWithOtherLensSettingsAskToSelectAgain()
    {
        var editor = new Editor();
        LocalMaskRasterParams Made(string? source) => new(Found.Width, Found.Height, Found.Data, source);
        SubjectMaskNotice After(params LocalMaskRasterParams[] rasters)
        {
            editor.State.Sync(editor.Masks(rasters));
            return editor.State.Notice;
        }

        Assert.Equal(SubjectMaskNotice.Outdated, After(Made("birefnet-lite/1;lens=ed07aff9")));
        Assert.Equal(Loc.Text("照片设置已变化，请重新选择主体。"), editor.State.NoticeText());
        Assert.Equal(SubjectMaskNotice.None, After(Made("birefnet-lite/1;lens=off")));
        // 有一个相符就不提醒；没有记录或格式不对的不参与。
        Assert.Equal(SubjectMaskNotice.None, After(Made("a;lens=ed07aff9"), Made("b;lens=off")));
        Assert.Equal(SubjectMaskNotice.None, After(Made(null), Made("apple-vision/subject/1"), Made("x;lens=ED07AFF9"), Made("x;lens=ed07"), Made("x;lens=ed07aff9 ")));

        // 镜头设置一变，上次失败的说明就让位给提醒。
        editor.State.Select();
        editor.Finish(SubjectMaskOutcome.NoSubject);
        Assert.Equal(SubjectMaskNotice.NoSubject, After(Made("a;lens=off")));
        editor.Photo = editor.Photo! with { Lens = new LensSettings(Distortion: true) };
        Assert.Equal(SubjectMaskNotice.Outdated, After(Made("a;lens=off")));
        editor.Photo = editor.Photo with { Lens = new LensSettings() };
        Assert.Equal(SubjectMaskNotice.None, After(Made("a;lens=off")));
    }

    [Fact]
    public void AMarkThatDoesNotFitIsLeftOut()
    {
        var long55 = new LocalMaskRasterParams(3, 2, Found.Data, new string('s', 55), 12);
        Assert.Equal(new LocalMaskRasterParams(3, 2, Found.Data, new string('s', 55) + ";lens=off", 12), SubjectMaskLensMark.AddTo(long55, ";lens=off"));
        Assert.Same(long55, SubjectMaskLensMark.AddTo(long55, ";lens=ed07aff9"));
    }

    [Fact]
    public void SelectBackgroundReusesSubjectDetectionAndRemembersTargetAcrossDownload()
    {
        var editor = new Editor();
        editor.State.Select(SubjectMaskTarget.Background);
        Assert.Equal((SubjectMaskPhase.Detecting, false), (editor.State.Phase, editor.State.CanSelect));
        Assert.Equal(SubjectMaskLevel.Fine, editor.Detections[0].Limit);
        editor.Finish(SubjectMaskOutcome.ModelMissing);
        Assert.Equal(SubjectMaskPhase.NeedsModel, editor.State.Phase);

        editor.State.Download();
        editor.Downloads[0].Done.SetResult();
        editor.Finish(SubjectMaskOutcome.Ok);

        Assert.Equal(new LocalMaskRasterParams(3, 2, Found.Data, "apple-vision/subject/1;lens=off", rect: ImageMaskBrushTests.Part), Assert.Single(editor.Added));
        Assert.Equal([SubjectMaskTarget.Background], editor.AddedTargets);

        editor.State.NotifyStackFull();
        Assert.Equal(SubjectMaskNotice.StackFull, editor.State.Notice);
        editor.State.ClearStackFullNotice();
        Assert.Equal(SubjectMaskNotice.None, editor.State.Notice);
    }
}
