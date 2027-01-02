namespace RawLab.Windows;

internal enum SubjectMaskPhase { Idle, Detecting, NeedsModel, Downloading, Installing }

internal enum SubjectMaskTarget { Subject, Background }

/// <summary>按钮下方的说明，留到下一次操作。</summary>
internal enum SubjectMaskNotice
{
    None,
    /// <summary>照片上的蒙版是用别的镜头设置做的，边缘可能错开。</summary>
    Outdated,
    NoSubject, Unsupported, DeviceMissing, OutOfMemory, TooComplex, StackFull, Failed,
    DownloadInterrupted, DownloadUnavailable, DownloadDamaged, DownloadNoSpace, DownloadNotSaved
}

/// <summary>识别只对这一份画面有效。</summary>
internal sealed record SubjectMaskPhoto(string Path, long OpenRevision, LensSettings Lens, X3fMode X3fMode)
{
    internal bool SamePhoto(SubjectMaskPhoto? other) => other != null && Path == other.Path && OpenRevision == other.OpenRevision;
}

internal sealed record SubjectMaskHost(
    /// <summary>正在编辑的照片；没有打开照片或在 HDR 编辑时为 null。</summary>
    Func<SubjectMaskPhoto?> Photo,
    Func<SubjectMaskPhoto, string> LensMark,
    /// <summary>没有在裁剪、对比、取色或导出，图层也没有满。</summary>
    Func<bool> CanSelect,
    /// <summary>用户手上没有做到一半的事，这时写入才会自成一步撤销。</summary>
    Func<bool> CanWrite,
    Func<SubjectMaskPhoto, SubjectMaskLevel, CancellationToken, Task<SubjectMaskDetection>> Detect,
    Func<SubjectMaskLevel, CancellationToken, Action<AIModelInstallPhase>, Task> Download,
    Func<SubjectMaskLevel, ulong> DownloadBytes,
    /// <summary>加成新图层并选中；蒙版数据超过上限时返回 false，什么都不改。</summary>
    Func<LocalMaskRasterParams, SubjectMaskTarget, bool> AddLayer,
    Func<Task> Pause,
    Action<string> Log,
    Action Changed,
    Func<bool>? HasRoom = null);

/// <summary>「选择主体」按钮背后的状态：识别、按需下载模型、等空闲再写入。只在界面线程上读写。</summary>
internal sealed class SubjectMaskState(SubjectMaskHost host)
{
    // 取消、换照片都会先清掉或换掉它，迟到的结果据此丢弃。
    private CancellationTokenSource? request;
    private (SubjectMaskPhoto Photo, string Text)? mark;
    private SubjectMaskNotice notice;
    private string? noticeMark;
    private SubjectMaskPhoto? shownPhoto;
    private bool misaligned, onlyObjects, unsupported, lowered;
    private SubjectMaskTarget target = SubjectMaskTarget.Subject;
    private ulong requiredBytes;
    private int detecting;

    internal SubjectMaskPhase Phase { get; private set; }
    internal SubjectMaskLevel MissingLevel { get; private set; }
    internal int DoneMegabytes { get; private set; }
    internal int TotalMegabytes { get; private set; }

    /// <summary>取消以后识别还要一会儿才真正停下，这时仍占着显存和模型文件。</summary>
    internal bool IsDetecting => detecting > 0;
    internal bool UsesModels => IsDetecting || Phase is SubjectMaskPhase.Downloading or SubjectMaskPhase.Installing;
    internal bool CanSelect => Phase is SubjectMaskPhase.Idle or SubjectMaskPhase.NeedsModel && !unsupported && host.CanSelect();

    internal SubjectMaskNotice Notice =>
        unsupported ? SubjectMaskNotice.Unsupported :
        notice == SubjectMaskNotice.None && misaligned && Phase == SubjectMaskPhase.Idle ? SubjectMaskNotice.Outdated : notice;

    internal void Select(SubjectMaskTarget nextTarget = SubjectMaskTarget.Subject)
    {
        if (!CanSelect || host.Photo() is not { } photo) return;
        if (host.HasRoom?.Invoke() == false) { End(SubjectMaskPhase.Idle, SubjectMaskNotice.StackFull); return; }
        target = nextTarget;
        Detect(photo, SubjectMaskLevel.Fine);
    }

    internal void NotifyStackFull()
    {
        if (Phase == SubjectMaskPhase.Idle) End(SubjectMaskPhase.Idle, SubjectMaskNotice.StackFull);
    }

    internal void ClearStackFullNotice()
    {
        if (Phase == SubjectMaskPhase.Idle && notice == SubjectMaskNotice.StackFull)
            End(SubjectMaskPhase.Idle, SubjectMaskNotice.None);
    }

    internal void Download()
    {
        if (Phase != SubjectMaskPhase.NeedsModel) return;
        TotalMegabytes = Megabytes(host.DownloadBytes(MissingLevel));
        DoneMegabytes = 0;
        _ = DownloadAsync(MissingLevel, host.Photo(), Begin(SubjectMaskPhase.Downloading));
    }

    internal void Cancel()
    {
        request?.Cancel();
        End(SubjectMaskPhase.Idle, SubjectMaskNotice.None);
    }

    /// <summary>照片或编辑内容可能变了时调用。换照片会停下识别；下载继续，但装好后不再自动识别。</summary>
    internal void Sync(LocalMaskStackSettings masks)
    {
        var photo = host.Photo();
        if (photo == null || !photo.SamePhoto(shownPhoto))
        {
            if (Phase is SubjectMaskPhase.Detecting or SubjectMaskPhase.NeedsModel)
            {
                request?.Cancel();
                request = null;
                Phase = SubjectMaskPhase.Idle;
            }
            notice = SubjectMaskNotice.None;
        }
        shownPhoto = photo;
        // 上一次的说明针对当时的镜头设置，不能盖住或冒充下面的提醒。
        if (notice != SubjectMaskNotice.None && photo != null && Phase == SubjectMaskPhase.Idle && noticeMark != MarkOf(photo))
            notice = SubjectMaskNotice.None;
        misaligned = photo != null && SubjectMaskLensMark.HasMark(masks) && SubjectMaskLensMark.IsMisaligned(masks, MarkOf(photo));
        onlyObjects = masks.SelectsOnlyObjects();
    }

    internal string NoticeText() => Notice switch
    {
        SubjectMaskNotice.Outdated => Loc.Text(onlyObjects ? "照片设置已变化，请重新选择物体。" : "照片设置已变化，请重新选择主体。"),
        SubjectMaskNotice.NoSubject => Loc.Text("没有找到明显的主体。"),
        SubjectMaskNotice.Unsupported => Loc.Text("此设备不支持选择主体。"),
        SubjectMaskNotice.DeviceMissing => Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。"),
        SubjectMaskNotice.OutOfMemory => Loc.Text("可用内存不够。请关掉一些应用后再试。"),
        SubjectMaskNotice.TooComplex => Loc.Text("主体轮廓太复杂，蒙版超出大小上限。"),
        SubjectMaskNotice.StackFull => Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。"),
        SubjectMaskNotice.Failed => Loc.Text("选择主体失败，请重试。"),
        SubjectMaskNotice.DownloadInterrupted => Loc.Text("下载没有完成。请检查网络后再试。"),
        SubjectMaskNotice.DownloadUnavailable => Loc.Text("暂时下载不到识别模型。请稍后再试，或更新 RawLab。"),
        SubjectMaskNotice.DownloadDamaged => Loc.Text("下载的文件不完整，已删除。请重新下载。"),
        SubjectMaskNotice.DownloadNoSpace => Loc.Format("存储空间不够，需要约 {0} MB 可用空间。", Megabytes(requiredBytes)),
        SubjectMaskNotice.DownloadNotSaved => Loc.Text("无法保存识别模型。请检查存储空间后再试。"),
        _ => ""
    };

    /// <summary>正在做什么，或者要先下载什么；空闲时为空。</summary>
    internal string ProgressText() => Phase switch
    {
        SubjectMaskPhase.Detecting => Loc.Text("正在识别主体…"),
        SubjectMaskPhase.Downloading => Loc.Format("正在下载识别模型… {0} / {1} MB", DoneMegabytes, TotalMegabytes),
        SubjectMaskPhase.Installing => Loc.Text("正在检查并安装识别模型…"),
        // 更细的一档这次放不下，才会要求下载小一档的；先说原因，用户可以选择腾出内存。
        SubjectMaskPhase.NeedsModel => (lowered ? Loc.Text("可用内存不够。请关掉一些应用后再试。") + "\n" : "") +
            Loc.Format("使用「{0}」要先下载识别模型，约 {1} MB，只需下载一次。", Loc.Text("选择主体"), Megabytes(host.DownloadBytes(MissingLevel))),
        _ => ""
    };

    private void Detect(SubjectMaskPhoto photo, SubjectMaskLevel limit) =>
        _ = DetectAsync(photo, limit, Begin(SubjectMaskPhase.Detecting));

    private async Task DetectAsync(SubjectMaskPhoto photo, SubjectMaskLevel limit, CancellationTokenSource current)
    {
        SubjectMaskDetection found;
        detecting++;
        try { found = await host.Detect(photo, limit, current.Token); }
        catch (Exception error) { found = new(SubjectMaskOutcome.Failed, Message: error.ToString()); }
        detecting--;
        if (request != current)
        {
            host.Changed();
            return;
        }
        // 降到低一档后成功也会有内容：高一档真有毛病时，要在记录里看得到。
        if (found.Message is { } message) host.Log(message);
        if (!StillShows(photo)) return;
        switch (found.Outcome)
        {
            case SubjectMaskOutcome.Ok:
                await WriteAsync(photo, found.Raster!, current);
                break;
            case SubjectMaskOutcome.ModelMissing:
                MissingLevel = found.Level;
                lowered = found.Level < limit;
                End(SubjectMaskPhase.NeedsModel, SubjectMaskNotice.None);
                break;
            default:
                unsupported = found.Outcome == SubjectMaskOutcome.Unsupported;
                End(SubjectMaskPhase.Idle, found.Outcome switch
                {
                    SubjectMaskOutcome.NoSubject => SubjectMaskNotice.NoSubject,
                    SubjectMaskOutcome.DeviceMissing => SubjectMaskNotice.DeviceMissing,
                    SubjectMaskOutcome.OutOfMemory => SubjectMaskNotice.OutOfMemory,
                    SubjectMaskOutcome.MaskTooLarge => SubjectMaskNotice.TooComplex,
                    _ => SubjectMaskNotice.Failed
                });
                break;
        }
    }

    private async Task WriteAsync(SubjectMaskPhoto photo, LocalMaskRasterParams raster, CancellationTokenSource current)
    {
        // 正在拖动或对话框开着时先不写入，否则会和那次调整合成一步撤销，或者被它盖掉。
        while (!host.CanWrite())
        {
            if (host.HasRoom?.Invoke() == false)
            {
                End(SubjectMaskPhase.Idle, SubjectMaskNotice.StackFull);
                return;
            }
            await host.Pause();
            if (request != current || !StillShows(photo)) return;
        }
        request = null;
        Phase = SubjectMaskPhase.Idle;
        var added = host.AddLayer(SubjectMaskLensMark.AddTo(raster, MarkOf(photo)), target);
        End(SubjectMaskPhase.Idle, added ? SubjectMaskNotice.None : SubjectMaskNotice.StackFull);
    }

    /// <summary>照片换了、进了 HDR 编辑或镜头设置变了，结果就作废。</summary>
    private bool StillShows(SubjectMaskPhoto photo)
    {
        var now = host.Photo();
        if (now != null && photo.SamePhoto(now) && MarkOf(now) == MarkOf(photo) && now.X3fMode == photo.X3fMode) return true;
        End(SubjectMaskPhase.Idle, photo.SamePhoto(now) ? SubjectMaskNotice.Outdated : SubjectMaskNotice.None);
        return false;
    }

    private async Task DownloadAsync(SubjectMaskLevel level, SubjectMaskPhoto? photo, CancellationTokenSource current)
    {
        try
        {
            await host.Download(level, current.Token, step =>
            {
                if (request == current) Report(step);
            });
        }
        catch (Exception error)
        {
            if (request != current) return;
            host.Log(error.ToString());
            requiredBytes = (error as AIModelPackageException)?.RequiredBytes ?? 0;
            End(SubjectMaskPhase.NeedsModel, NoticeFor((error as AIModelPackageException)?.Code));
            return;
        }
        if (request != current) return;
        // 只用刚下载的这一档：下载期间内存可能又够用更细的一档，那样会马上要求再下载一次。
        if (host.Photo() is not { } now || !now.SamePhoto(photo)) End(SubjectMaskPhase.Idle, SubjectMaskNotice.None);
        else if (host.HasRoom?.Invoke() == false) End(SubjectMaskPhase.Idle, SubjectMaskNotice.StackFull);
        else if (host.CanSelect()) Detect(now, level);
        else End(SubjectMaskPhase.Idle, SubjectMaskNotice.None);
    }

    private void Report(AIModelInstallPhase step)
    {
        Phase = step.Kind == AIModelInstallPhaseKind.Downloading ? SubjectMaskPhase.Downloading : SubjectMaskPhase.Installing;
        var done = Math.Min(Megabytes(step.CompletedBytes), TotalMegabytes);
        if (step.Kind == AIModelInstallPhaseKind.Downloading && DoneMegabytes == done && done > 0) return;
        DoneMegabytes = done;
        host.Changed();
    }

    private static SubjectMaskNotice NoticeFor(AIModelPackageErrorCode? code) => code switch
    {
        AIModelPackageErrorCode.NetworkUnavailable or AIModelPackageErrorCode.NetworkTimeout or
            AIModelPackageErrorCode.NetworkError => SubjectMaskNotice.DownloadInterrupted,
        AIModelPackageErrorCode.HttpNotFound or AIModelPackageErrorCode.HttpStatus or
            AIModelPackageErrorCode.InsecureUrl or AIModelPackageErrorCode.InvalidCatalog => SubjectMaskNotice.DownloadUnavailable,
        AIModelPackageErrorCode.ArchiveSizeMismatch or AIModelPackageErrorCode.ArchiveDigestMismatch or
            AIModelPackageErrorCode.MemberVerificationFailed or
            AIModelPackageErrorCode.ArchiveExtractionFailed => SubjectMaskNotice.DownloadDamaged,
        AIModelPackageErrorCode.InsufficientDiskSpace => SubjectMaskNotice.DownloadNoSpace,
        _ => SubjectMaskNotice.DownloadNotSaved
    };

    private CancellationTokenSource Begin(SubjectMaskPhase phase)
    {
        request?.Cancel();
        request = new();
        notice = SubjectMaskNotice.None;
        Phase = phase;
        var current = request;
        host.Changed();
        return current;
    }

    private void End(SubjectMaskPhase phase, SubjectMaskNotice next)
    {
        request = null;
        Phase = phase;
        notice = next;
        noticeMark = next == SubjectMaskNotice.None || host.Photo() is not { } photo ? null : MarkOf(photo);
        host.Changed();
    }

    private string MarkOf(SubjectMaskPhoto photo)
    {
        if (mark is not { } known || known.Photo != photo) mark = (photo, host.LensMark(photo));
        return mark.Value.Text;
    }

    private static int Megabytes(ulong bytes) => (int)((bytes + 500_000) / 1_000_000);
}
