using System.IO;

namespace RawLab.Windows;

public sealed record CollectionPhoto(string ID,string Path,OriginalIdentity Identity)
{
    public static string Key(OriginalIdentity identity)=>identity.StableKey;
    public static CollectionPhoto Read(string path)
    {
        var identity=OriginalIdentity.Read(path);return new(Key(identity),identity.Path,identity);
    }
    public void Validate()
    {
        var current=OriginalIdentity.Read(Path);
        if(Key(current)!=ID || !Identity.SameFile(current))throw new PhotoChangedException();
    }
}

public sealed class BatchSelectionSession
{
    private readonly List<CollectionPhoto> photos=[];
    private readonly HashSet<string> selected=new(StringComparer.Ordinal);
    private readonly Dictionary<string,string> failures=new(StringComparer.Ordinal);
    public IReadOnlyList<CollectionPhoto> Photos=>photos.AsReadOnly();
    public IReadOnlySet<string> Selected=>selected;
    public IReadOnlyDictionary<string,string> Failures=>failures;
    public IEnumerable<CollectionPhoto> SelectedPhotos=>photos.Where(photo=>selected.Contains(photo.ID));
    public string? CurrentID {get;private set;}
    public int ReturnPosition {get;private set;}
    public Guid? LastSynchronization {get;private set;}
    public void Add(IEnumerable<string> paths,string? currentPath=null)
    {
        CollectionPhoto? current=null;
        if(currentPath!=null)try{current=CollectionPhoto.Read(currentPath);}catch(IOException){}catch(UnauthorizedAccessException){}
        foreach(var path in paths) {
            var full=System.IO.Path.GetFullPath(path);
            var fallbackId=full.ToUpperInvariant();
            CollectionPhoto photo;
            try {
                photo=CollectionPhoto.Read(path);
                if(current?.ID==photo.ID)photo=current;
            }catch(Exception error) {
                var detail=AdjustmentTransferPresentation.Detail(error);
                var existingIndex=photos.FindIndex(existing=>existing.ID==fallbackId || StringComparer.OrdinalIgnoreCase.Equals(existing.Path,full));
                if(existingIndex>=0) {
                    failures[photos[existingIndex].ID]=detail;
                    continue;
                }
                photo=new(fallbackId,full,new(full,0,0,0));
                failures[fallbackId]=detail;
                photos.Add(photo);
                selected.Add(photo.ID);
                continue;
            }
            var indexById=photos.FindIndex(existing=>existing.ID==photo.ID);
            if(indexById>=0) {
                var existing=photos[indexById];
                if(existing.Identity.Modified==0 && existing.Identity.Created==0) {
                    photos[indexById]=photo;
                    failures.Remove(existing.ID);
                }
                else if(existing.Identity.SameContent(photo.Identity)) {
                    failures.Remove(existing.ID);
                }
                else {
                    failures[existing.ID]=AdjustmentTransferPresentation.Detail(new PhotoChangedException());
                }
                continue;
            }
            var sentinelIndex=photos.FindIndex(existing=>
                existing.Identity.Modified==0 && existing.Identity.Created==0 &&
                (existing.ID==fallbackId || StringComparer.OrdinalIgnoreCase.Equals(existing.Path,photo.Path)));
            if(sentinelIndex>=0) {
                var sentinel=photos[sentinelIndex];
                photos[sentinelIndex]=photo;
                if(selected.Remove(sentinel.ID)) selected.Add(photo.ID);
                failures.Remove(sentinel.ID);
                failures.Remove(photo.ID);
                continue;
            }
            photos.Add(photo);selected.Add(photo.ID);
        }
    }
    public void Select(string id,bool value) {if(!photos.Any(photo=>photo.ID==id))return;if(value)selected.Add(id);else selected.Remove(id);}
    public void SelectAll(bool value) {selected.Clear();if(value)selected.UnionWith(photos.Select(photo=>photo.ID));}
    public void Remove(string id) {
        var index=photos.FindIndex(photo=>photo.ID==id);if(index<0)return;
        photos.RemoveAt(index);selected.Remove(id);failures.Remove(id);if(CurrentID==id)CurrentID=null;
        if(index<ReturnPosition)ReturnPosition--;
        ReturnPosition=Math.Clamp(ReturnPosition,0,Math.Max(0,photos.Count-1));
    }
    public void BeginEditing(string id) {var index=photos.FindIndex(photo=>photo.ID==id);if(index<0){CurrentID=null;return;}CurrentID=id;ReturnPosition=index;}
    public void ReturnToCollection()=>CurrentID=null;
    public void RecordSynchronization(Guid id,bool changed) {if(changed)LastSynchronization=id;}
    public IReadOnlyList<CollectionPhoto> SynchronizationTargets(string sourceID)=>SelectedPhotos.Where(photo=>photo.ID!=sourceID).ToArray();
    public string CanonicalPath(string path)
    {
        var key=CollectionPhoto.Key(OriginalIdentity.Read(path));return photos.FirstOrDefault(photo=>photo.ID==key)?.Path ?? path;
    }
    public void RefreshFailures()
    {
        foreach(var photo in photos)try{photo.Validate();failures.Remove(photo.ID);}catch(Exception error){failures[photo.ID]=AdjustmentTransferPresentation.Detail(error);}
    }
    internal bool ApplyFailureUpdates(IReadOnlyList<(string ID, OriginalIdentity Identity, string? Error)> updates)
    {
        var changed = false;
        foreach (var (id, identity, error) in updates)
        {
            var current = photos.FirstOrDefault(photo => photo.ID == id);
            if (current == null || current.Identity != identity) continue;
            if (error == null)
            {
                if (failures.Remove(id)) changed = true;
            }
            else if (!failures.TryGetValue(id, out var existing) || !string.Equals(existing, error, StringComparison.Ordinal))
            {
                failures[id] = error;
                changed = true;
            }
        }
        return changed;
    }
}

public sealed record CollectionExportRow(CollectionPhoto Photo,PhotoEditState? Record=null,
    AdjustmentSnapshot? Settings=null,string? Look=null,string? LookSHA256=null,string? LookName=null,string? Error=null,long EditGeneration=0);
public sealed record CollectionExportReview(IReadOnlyList<string> SelectionIDs,IReadOnlyList<CollectionExportRow> Rows,
    ExportFormat Format,int? LongEdge,string OutputDirectory,OutputSharpening OutputSharpening=OutputSharpening.Off,
    TiffCompression TiffCompression=TiffCompression.Deflate,ExportColorSpace ExportColorSpace=ExportColorSpace.Srgb,
    bool IncludeLocation=false,bool IncludeSerialNumbers=false,int JpegQuality=ExportJpegQuality.Default)
{
    public bool Ready=>Rows.Count>0 && Rows.All(row=>row.Error==null && row.Record!=null && row.Settings!=null);
}

// 冻结事务：持有已写进日志目录的 look 副本所有权；Commit 成功后落盘并释放旧已完成任务，
// 未提交（异常或提前释放）时自动回滚删除本次暂存的 look 副本。
public sealed class FrozenCollectionExport : IDisposable
{
    private readonly BatchJournal journal;
    private readonly BatchJob? previousCompletedJob;
    private readonly List<string> stagedLookCopies;
    private bool committed;
    private bool rolledBack;
    private bool disposed;

    internal FrozenCollectionExport(
        BatchJob job,
        BatchJournal journal,
        BatchJob? previousCompletedJob,
        List<string> stagedLookCopies)
    {
        Job = job;
        this.journal = journal;
        this.previousCompletedJob = previousCompletedJob;
        this.stagedLookCopies = stagedLookCopies;
    }

    public BatchJob Job { get; }
    public int StagedLookCopyCount => stagedLookCopies.Count;

    public BatchJob Commit(Action? validateBeforeCommit = null)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (committed || rolledBack)
            throw new InvalidOperationException("Frozen collection export has already completed.");

        try
        {
            validateBeforeCommit?.Invoke();
            journal.Save(Job);
            committed = true;
            stagedLookCopies.Clear();
            if (previousCompletedJob != null)
            {
                try { journal.ReleaseResources(previousCompletedJob); }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            return Job;
        }
        catch
        {
            if (!committed) Rollback();
            throw;
        }
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        if (!committed) Rollback();
    }

    private void Rollback()
    {
        rolledBack = true;
        foreach (var path in stagedLookCopies)
        {
            try
            {
                if (File.Exists(path)) File.Delete(path);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        stagedLookCopies.Clear();
    }
}

public sealed class BatchSelectionExport(EditStore store,BatchJournal journal,Func<SavedEdit,string?> resolveLook,
    Action<string>? validateAI=null,Func<string,long>? editGeneration=null,string? cameraInputProfileDirectory=null)
{
    private void ValidateInputProfile(string path, AdjustmentSnapshot settings)
    {
        if (PhotoInput.IsRaster(path) || PhotoInput.IsX3f(path) || settings.HDR is { Mode: HDRMode.Hdr })
            return;
        if (settings.EffectiveInputProfile is { IsDcpFile: true } ip)
        {
            CameraInputProfileStore.VerifiedPath(ip, cameraInputProfileDirectory ?? AppPaths.Default.CameraInputProfilesDirectory);
        }
    }
    internal static HDRSourceInfo? ValidateHDRFormat(string path, AdjustmentSnapshot settings, ExportFormat format)
    {
        if (settings.HDR is not { Mode: HDRMode.Hdr } hdr) {
            if (format == ExportFormat.HdrJpeg) throw new InvalidOperationException(Loc.Text("HDR JPEG 需要启用 HDR 编辑。"));
            return null;
        }
        if (format == ExportFormat.Tiff) throw new InvalidOperationException(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"));
        var raw = PhotoInput.IsRaw(path);
        var probe = raw ? PhotoInput.ProbeCameraRaw(path,out var info,settings.Processing.Version) : PhotoInput.ProbeHDR(path,out info);
        if (probe != HDRProbeState.Supported || info == null)
            throw new InvalidOperationException(Loc.Text(raw ? "不支持此相机 RAW 的 HDR 显影。" : "此照片没有可编辑的 HDR 增益图。"));
        if (settings.ProRAWDecodeVersion != (info.IsProRAW ? HDRNative.ProRAWDecodeVersion : (int?)null))
            throw new InvalidOperationException(Loc.Text("不支持此相机 RAW 的 HDR 显影。"));
        if (!hdr.CameraSettings.IsDefault && (!info.IsCameraRaw || info.IsProRAW))
            throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        hdr.CameraSettings.CameraProfile?.RequireAsset();
        if (settings.HDRCameraAIEnabled && !PhotoInput.IsHDRCameraAICandidate(info))
            throw new InvalidOperationException(Loc.Text("此照片或构建尚不能使用 AI 降噪。"));
        if (!hdr.LookSettings.AssetIsAvailable())
            throw new AdjustmentTransferException(AdjustmentFailure.MissingLook, hdr.LookSettings.Name ?? "HDR LUT");
        return info;
    }

    public CollectionExportReview Prepare(BatchSelectionSession selection,IReadOnlyCollection<string> skipping,
        ExportFormat format,int? longEdge,string outputDirectory,Func<string,string?> activeFailure,
        OutputSharpening outputSharpening=OutputSharpening.Off,
        TiffCompression tiffCompression=TiffCompression.Deflate,
        ExportColorSpace exportColorSpace=ExportColorSpace.Srgb,
        bool includeLocation=false,
        bool includeSerialNumbers=false,
        int jpegQuality=ExportJpegQuality.Default)
        =>Prepare(selection.SelectedPhotos.ToArray(),skipping,format,longEdge,outputDirectory,activeFailure,outputSharpening,tiffCompression,exportColorSpace,includeLocation,includeSerialNumbers,jpegQuality);
    public CollectionExportReview Prepare(IReadOnlyList<CollectionPhoto> photos,IReadOnlyCollection<string> skipping,
        ExportFormat format,int? longEdge,string outputDirectory,Func<string,string?> activeFailure,
        OutputSharpening outputSharpening=OutputSharpening.Off,
        TiffCompression tiffCompression=TiffCompression.Deflate,
        ExportColorSpace exportColorSpace=ExportColorSpace.Srgb,
        bool includeLocation=false,
        bool includeSerialNumbers=false,
        int jpegQuality=ExportJpegQuality.Default)
    {
        if(!Enum.IsDefined(format) || !Enum.IsDefined(outputSharpening) ||
           !Enum.IsDefined(tiffCompression) || !Enum.IsDefined(exportColorSpace) ||
           !ExportJpegQuality.IsValid(jpegQuality) ||
           longEdge is {} edge && !ExportSize.IsValid(edge))throw new ArgumentException("Invalid output settings");
        if(!Directory.Exists(outputDirectory))throw new DirectoryNotFoundException(Loc.Text("请选择输出文件夹。"));
        var rows=new List<CollectionExportRow>();
        foreach(var photo in photos.Where(photo=>!skipping.Contains(photo.ID))) {
            try {
                if(activeFailure(photo.ID) is {} draft)throw new InvalidOperationException(draft);
                var generation=editGeneration?.Invoke(photo.Path) ?? 0;
                photo.Validate();var record=X3fModeReset.RepairLegacyNormalX3f(store.ReadState(photo.Path)).State;
                if(!record.Identity.SameFile(photo.Identity))throw new PhotoChangedException();
                var settings=record.Edit?.Settings ?? PhotoInput.PrepareDefaultSettings(photo.Path).Capture();
                ValidateHDRFormat(photo.Path,settings,format);
                ValidateInputProfile(photo.Path,settings);
                var hdr = settings.HDR is { Mode: HDRMode.Hdr };
                if(settings.ActiveAIDenoise) {
                    if(PhotoInput.IsX3f(photo.Path) && settings.X3fMode==X3fMode.Normal)throw new InvalidOperationException(Loc.Text("此 X3F 显影模式不支持 AI 降噪。"));
                    if(!PhotoInput.IsRaw(photo.Path))throw new InvalidOperationException(Loc.Text("AI 降噪仅支持 RAW 照片。"));
                    validateAI?.Invoke(photo.Path);
                }
                var look=!hdr && record.Edit is {} edit ? resolveLook(edit) : null;
                if(!hdr && settings.RequiresLutFileFor(record.Edit?.Look) && look==null)throw new FileNotFoundException(Loc.Text("外观不可用。"));
                var hash=look==null ? null : BatchFrozenSettings.Checksum(look);
                var lookName=settings.MasterRecipeID is {} recipeId && MasterRecipe.Find(recipeId) is {} recipe
                    ? Loc.Text(recipe.Name)
                    : look==null ? Loc.Text("中性") : System.IO.Path.GetFileNameWithoutExtension(look);
                rows.Add(new(photo,record.Copy(),settings.Copy(),look,hash,lookName,EditGeneration:generation));
            }catch(Exception error){rows.Add(new(photo,Error:AdjustmentTransferPresentation.Detail(error)));}
        }
        var effectiveSharpening = format == ExportFormat.RenderedDng ? OutputSharpening.Off : outputSharpening;
        var effectiveCompression = format.SupportsTiffCompression() ? tiffCompression : TiffCompression.Deflate;
        var effectiveColorSpace = format.SupportsExportColorSpace() ? exportColorSpace : ExportColorSpace.Srgb;
        var effectiveJpegQuality = format.SupportsJpegQuality() ? ExportJpegQuality.Clamp(jpegQuality) : ExportJpegQuality.Default;
        var effectiveIncludeLocation = format != ExportFormat.RenderedDng && includeLocation;
        var effectiveIncludeSerialNumbers = format != ExportFormat.RenderedDng && includeSerialNumbers;
        return new(photos.Select(photo=>photo.ID).ToArray(),rows,format,longEdge,System.IO.Path.GetFullPath(outputDirectory),effectiveSharpening,effectiveCompression,effectiveColorSpace,effectiveIncludeLocation,effectiveIncludeSerialNumbers,effectiveJpegQuality);
    }
    private BatchJob? EnsureNoUnfinishedTask()
    {
        var persisted = journal.Load();
        if (persisted != null && persisted.SelectedCount > persisted.SucceededCount)
            throw new InvalidOperationException(Loc.Text("请先结束或完成当前导出任务。"));
        return persisted;
    }

    // 冻结核心：前后双遍全集重验 + 每目标 look 副本拷贝。只做文件读取、会话代次比较与入口已固化的委托查询，
    // 可经 Task.Run 在后台线程执行（FreezeAsync 与 PrepareCollectionExportAsync 同形）；
    // 日志落盘、上一任务释放与 UI 复核通过返回的 FrozenCollectionExport.Commit 原子完成。
    public FrozenCollectionExport FreezeCore(CollectionExportReview review,IReadOnlyList<string> selectionIDs,Func<string,string?> activeFailure,
        int aiBackend=2,string aiDeviceID="",Action<string>? observeStage=null,BatchJob? previousCompletedJob=null)
    {
        void Validate() {
            observeStage?.Invoke("revalidate");
            if(!selectionIDs.SequenceEqual(review.SelectionIDs))
                throw new InvalidOperationException(Loc.Text("照片选择已变化，请重新检查。"));
            foreach(var row in review.Rows) {
                if(activeFailure(row.Photo.ID) is {} draft)throw new InvalidOperationException(draft);
                row.Photo.Validate();
                if((editGeneration?.Invoke(row.Photo.Path) ?? 0)!=row.EditGeneration)throw new AdjustmentOperationExpiredException();
                var expected=row.Settings!;
                ValidateHDRFormat(row.Photo.Path,expected,review.Format);
                ValidateInputProfile(row.Photo.Path,expected);
                if(expected.ActiveAIDenoise) {
                    if(PhotoInput.IsX3f(row.Photo.Path) && expected.X3fMode==X3fMode.Normal)throw new InvalidOperationException(Loc.Text("此 X3F 显影模式不支持 AI 降噪。"));
                    if(!PhotoInput.IsRaw(row.Photo.Path))throw new InvalidOperationException(Loc.Text("AI 降噪仅支持 RAW 照片。"));
                    validateAI?.Invoke(row.Photo.Path);
                }
                if(row.Look!=null && BatchFrozenSettings.Checksum(row.Look)!=row.LookSHA256)
                    throw new InvalidOperationException(Loc.Text("外观已变化，请重新检查。"));
            }
        }
        if(!review.Ready)throw new InvalidOperationException(Loc.Text("照片选择已变化，请重新检查。"));
        Validate();var owned=new List<string>();
        try {
            Directory.CreateDirectory(journal.DirectoryPath);
            observeStage?.Invoke("copy");
            var items=review.Rows.Select((row,index)=>{
                var id=Guid.NewGuid();string? look=null;
                if(row.Look!=null) {
                    look=System.IO.Path.Combine(journal.DirectoryPath,id+System.IO.Path.GetExtension(row.Look));
                    owned.Add(look);File.Copy(row.Look,look);
                    if(BatchFrozenSettings.Checksum(look)!=row.LookSHA256)throw new IOException("Look changed while freezing");
                }
                var rowColorSpace = row.Settings?.HDR is { Mode: HDRMode.Hdr } || !review.Format.SupportsExportColorSpace()
                    ? ExportColorSpace.Srgb
                    : review.ExportColorSpace;
                var rowCompression = review.Format.SupportsTiffCompression()
                    ? review.TiffCompression
                    : TiffCompression.Deflate;
                var rowJpegQuality = review.Format.SupportsJpegQuality()
                    ? ExportJpegQuality.Clamp(review.JpegQuality)
                    : ExportJpegQuality.Default;
                var effectiveIncludeLocation = review.Format != ExportFormat.RenderedDng && review.IncludeLocation;
                var effectiveIncludeSerialNumbers = review.Format != ExportFormat.RenderedDng && review.IncludeSerialNumbers;
                return new BatchItem(id,row.Photo.Path,row.Photo.Identity){Selected=true,Frozen=new(){Ordinal=index,
                    Settings=row.Settings!,Look=look,LookSha256=row.LookSHA256,LookName=row.LookName!,
                    OutputFormat=review.Format,TiffCompression=rowCompression,ExportColorSpace=rowColorSpace,JpegQuality=rowJpegQuality,LongEdge=review.LongEdge,
                    OutputSharpening=review.Format == ExportFormat.RenderedDng ? OutputSharpening.Off : review.OutputSharpening,
                    IncludeLocation=effectiveIncludeLocation,IncludeSerialNumbers=effectiveIncludeSerialNumbers}};
            }).ToList();
            Validate();
            var effectiveSharpening = review.Format == ExportFormat.RenderedDng ? OutputSharpening.Off : review.OutputSharpening;
            var job=new BatchJob{Version=3,AIBackend=aiBackend,AIDeviceID=aiDeviceID,SettingsMode=BatchJob.PerTargetFrozen,Source=items[0].Input,
                SourceIsProRAW=items[0].Frozen!.Settings.HDR is { Mode: HDRMode.Hdr } &&
                    items[0].Frozen!.Settings.ProRAWDecodeVersion == HDRNative.ProRAWDecodeVersion,
                SourceSupportsCameraHDR=items[0].Frozen!.Settings.HDR is { Mode: HDRMode.Hdr } && PhotoInput.IsRaw(items[0].Input),
                Settings=items[0].Frozen!.Settings,Items=items,OutputFormat=review.Format,Png=review.Format==ExportFormat.Png,
                TiffCompression=review.Format.SupportsTiffCompression() ? review.TiffCompression : TiffCompression.Deflate,
                ExportColorSpace=review.Format.SupportsExportColorSpace() ? review.ExportColorSpace : ExportColorSpace.Srgb,
                JpegQuality=review.Format.SupportsJpegQuality() ? ExportJpegQuality.Clamp(review.JpegQuality) : ExportJpegQuality.Default,
                LongEdge=review.LongEdge,OutputSharpening=effectiveSharpening,
                IncludeLocation=review.Format != ExportFormat.RenderedDng && review.IncludeLocation,
                IncludeSerialNumbers=review.Format != ExportFormat.RenderedDng && review.IncludeSerialNumbers,
                OutputDirectory=review.OutputDirectory};
            return new FrozenCollectionExport(job,journal,previousCompletedJob,owned);
        }catch {foreach(var path in owned)if(File.Exists(path))File.Delete(path);throw;}
    }
    public BatchJob Freeze(BatchSelectionSession selection,CollectionExportReview review,Func<string,string?> activeFailure,int aiBackend=2,string aiDeviceID="")
    {
        if(!review.Ready || !selection.SelectedPhotos.Select(photo=>photo.ID).SequenceEqual(review.SelectionIDs))
            throw new InvalidOperationException(Loc.Text("照片选择已变化，请重新检查。"));
        var previous=EnsureNoUnfinishedTask();
        using var frozen=FreezeCore(review,selection.SelectedPhotos.Select(photo=>photo.ID).ToList(),activeFailure,aiBackend,aiDeviceID,previousCompletedJob:previous);
        return frozen.Commit();
    }
    public async Task<BatchJob> FreezeAsync(CollectionExportReview review,IReadOnlyList<string> selectionIDs,Func<string,string?> activeFailure,
        Action? validateBeforeCommit=null,int aiBackend=2,string aiDeviceID="",Action<string>? observeStage=null)
    {
        var previous=EnsureNoUnfinishedTask();
        using var frozen=await Task.Run(()=>FreezeCore(review,selectionIDs,activeFailure,aiBackend,aiDeviceID,observeStage,previous));
        return frozen.Commit(validateBeforeCommit);
    }
}

internal sealed class BatchHDRPreparation(EditStore store, Func<SavedEdit,string?> resolveLook)
{
    internal static bool Required(BatchJob job) => job.Mode == BatchJob.UniformFrozen &&
        job.HasCameraHDRSource && job.Settings.HDR is { Mode: HDRMode.Hdr };

    private (PhotoEditState Record, BatchFrozenSettings Frozen) Candidate(BatchJob job, BatchItem item, int ordinal, bool validateFormat)
    {
        var record = X3fModeReset.RepairLegacyNormalX3f(store.ReadState(item.Input)).State;
        if (!record.Identity.SameFile(item.Identity)) throw new PhotoChangedException();
        var target = record.Edit ?? new SavedEdit(record.Identity,
            PhotoInput.PrepareDefaultSettings(item.Input).Capture(),null);
        var source = new SavedEdit(new OriginalIdentity(job.Source,0,0,0),job.Settings,null);
        var hdr = job.Settings.HDR!;
        var fields = AdjustmentFields.HDRSupportedFor(hdr.ProcessingVersion);
        if (target.Settings.HDR is not { Mode: HDRMode.Hdr }) {
            if (hdr.Temperature == 6500 && hdr.Tint == 0) fields = fields.Where(field => !field.IsHDRRelative()).ToHashSet();
            if (hdr.ToneSettings.IsDefault) fields = fields.Except(AdjustmentFields.HDRTone).ToHashSet();
            if (hdr.ColorSettings.IsDefault) fields = fields.Except(AdjustmentFields.HDRColor).ToHashSet();
            if (hdr.RenditionSettings.IsDefault) fields = fields.Except(AdjustmentFields.HDRRendition).ToHashSet();
            if (hdr.EffectSettings == PhotoEffectsSettings.Default) fields = fields.Except(AdjustmentFields.HDREffects).ToHashSet();
            if (hdr.DetailSettings.IsDefault) fields = fields.Except(AdjustmentFields.HDRDetail).ToHashSet();
            if (hdr.LookSettings.IsDefault) fields = fields.Where(field => field != AdjustmentField.HdrLook).ToHashSet();
        }
        var targetInfo = BatchSelectionExport.ValidateHDRFormat(item.Input,target.Settings,validateFormat ? job.Format : ExportFormat.SdrJpeg);
        var payload = AdjustmentTransfer.Capture(AdjustmentScope.Custom(fields),source,
            new(job.Source,true,IsProRAW:job.SourceIsProRAW,SupportsCameraHDR:job.HasCameraHDRSource));
        var prepared = AdjustmentTransfer.Prepare(payload,target,
            new(item.Input,PhotoInput.IsRaw(item.Input),IsProRAW:targetInfo?.IsProRAW == true,SupportsCameraHDR:targetInfo?.IsCameraRaw == true));
        var isHDR = prepared.Settings.HDR is { Mode: HDRMode.Hdr };
        var look = isHDR ? null : resolveLook(prepared);
        if (!isHDR && prepared.Settings.RequiresLutFileFor(prepared.Look) && look == null)
            throw new FileNotFoundException(Loc.Text("外观不可用。"));
        var lookName = isHDR ? "HDR"
            : prepared.Settings.MasterRecipeID is { } recipeId && MasterRecipe.Find(recipeId) is { } recipe ? Loc.Text(recipe.Name)
            : look == null ? Loc.Text("中性") : Path.GetFileNameWithoutExtension(look);
        var frozen = new BatchFrozenSettings { Ordinal=ordinal,Settings=prepared.Settings,Look=look,
            LookSha256=look == null ? null : BatchFrozenSettings.Checksum(look),
            LookName=lookName,
            OutputFormat=job.Format,
            TiffCompression=job.EffectiveTiffCompression,
            ExportColorSpace=isHDR || !job.Format.SupportsExportColorSpace() ? ExportColorSpace.Srgb : job.ExportColorSpace,
            LongEdge=job.LongEdge,
            OutputSharpening=job.Format == ExportFormat.RenderedDng ? OutputSharpening.Off : job.EffectiveOutputSharpening };
        frozen.Validate();
        return (record,frozen);
    }

    internal BatchFrozenSettings Prepare(BatchJob job, BatchItem item) => Candidate(job,item,0,false).Frozen;

    internal BatchJob Freeze(BatchJob job, BatchJournal journal, CancellationToken cancellation)
    {
        var work = job.Copy();
        var migrating = work.Mode != BatchJob.PerTargetFrozen;
        if (migrating) work.Items = work.Items.Where(item => item.Selected && item.CanSelect).ToList();
        var owned = new List<string>();
        try {
            Directory.CreateDirectory(journal.DirectoryPath);
            for (var index=0; index<work.Items.Count; index++) {
                cancellation.ThrowIfCancellationRequested();
                var item = work.Items[index];
                if (!migrating && !item.AwaitingTargetSettings) continue;
                // 已成功的旧任务项只保留原有结果，无需访问其原片或外观。
                if (item.Status == BatchStatus.Succeeded) {
                    work.Items[index] = item with { Frozen=work.SnapshotFor(item) with { Ordinal=index,Look=null } };
                    continue;
                }
                BatchFrozenSettings frozen;
                try {
                    var candidate = Candidate(work,item,index,true);
                    candidate.Record.Identity.RequireCurrent();
                    frozen = candidate.Frozen;
                } catch (Exception error) when (work.Started &&
                    error is IOException or UnauthorizedAccessException or InvalidOperationException or System.ComponentModel.Win32Exception) {
                    // 保存逐行失败，恢复后重试时再读取目标的调整。
                    work.Items[index] = item with { Status=BatchStatus.Failed,Error=AdjustmentTransferPresentation.Detail(error),AwaitingTargetSettings=true };
                    continue;
                }
                if (frozen.Look is {} look) {
                    // 每次冻结使用新的资源名，避免异常退出留下的副本阻断重试。
                    item = item with { Id=Guid.NewGuid() };
                    var copy = Path.Combine(journal.DirectoryPath,item.Id+Path.GetExtension(look));
                    using (var output = new FileStream(copy,FileMode.CreateNew)) {
                        owned.Add(copy);
                        using var input = File.OpenRead(look);
                        input.CopyTo(output);
                    }
                    frozen = frozen with { Look=copy };
                    frozen.VerifyLook();
                }
                work.Items[index] = item with { Frozen=frozen,AwaitingTargetSettings=false };
            }
            work.Version=3; work.SettingsMode=BatchJob.PerTargetFrozen;
            cancellation.ThrowIfCancellationRequested();
            journal.Save(work);
            return work;
        } catch {
            foreach (var path in owned) File.Delete(path);
            throw;
        }
    }
}
