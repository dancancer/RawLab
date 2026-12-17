using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Microsoft.Win32;

namespace RawLab.Windows;

public partial class BatchExportWindow : Window
{
    private BatchJob job;
    private readonly AppPaths appPaths;
    private readonly AIDiagnosticStore aiDiagnostics;
    private readonly BatchJournal journal;
    private readonly Func<int,RenderEngine> createEngine;
    private readonly BatchHDRPreparation? hdrPreparation;
    private readonly ObservableCollection<BatchRow> rows = [];
    private CancellationTokenSource cancellation = new();
    private CancellationTokenSource? sizeEstimateCts;
    private readonly System.Collections.Concurrent.ConcurrentDictionary<string, (int Width, int Height)> targetDimensionsCache = new(StringComparer.Ordinal);
    private string? lastEstimateKey;
    private bool ready, refreshingSize, refreshingSharpening, refreshingTiffCompression, refreshingColorSpace, refreshingJpegQuality, refreshingPrivacy, editingCustomSize, preflighting, closed, lastReportedBusy;
    private int activeInspections;
    private volatile bool closeRequested;
    private Task? thumbnailLoading;
    private AIDenoiseState? aiProgress;
    internal ObservableCollection<BatchRow> Rows => rows;
    internal CancellationTokenSource Cancellation => cancellation;
    internal bool CloseRequested => closeRequested;
    internal Action? BeforeInspectRenderForTests { get; set; }
    public bool Running { get; private set; }
    public bool Busy => Running || preflighting || activeInspections > 0;
    public bool UpdateJournalFailed { get; private set; }
    public bool PreserveOnUpdateExit { get; set; }
    public bool UpdateTasksRunning => Busy || thumbnailLoading is { IsCompleted:false };
    public bool Discarded { get; private set; }
    public bool CloseFailed { get; private set; }
    public BatchJob Job => job;
    private bool Frozen=>job.Mode==BatchJob.PerTargetFrozen;
    public event Action<bool>? BusyChanged;
    public event Action<BatchJob, BatchJob, int>? RunCompleted;

    public BatchExportWindow(BatchJob job, BatchJournal journal) : this(job,journal,AppPaths.Default) { }
    internal BatchExportWindow(BatchJob job, BatchJournal journal, AppPaths appPaths)
        : this(job,journal,new AIDiagnosticStore(appPaths.AiDiagnosticsDirectory),appPaths) { }
    private BatchExportWindow(BatchJob job, BatchJournal journal, AIDiagnosticStore aiDiagnostics, AppPaths appPaths)
        : this(job,journal,backend=>new RenderEngine(aiBackend:backend,aiDeviceID:job.AIDeviceID,aiDiagnostics:aiDiagnostics,appPaths:appPaths),aiDiagnostics,appPaths:appPaths) { }
    internal BatchExportWindow(BatchJob job, BatchJournal journal, Func<int,RenderEngine> createEngine,
        AIDiagnosticStore? aiDiagnostics=null, BatchHDRPreparation? hdrPreparation=null, AppPaths? appPaths=null)
    {
        this.job = job; this.journal = journal; this.createEngine=createEngine;
        this.appPaths=appPaths ?? AppPaths.Default;
        this.aiDiagnostics=aiDiagnostics ?? AIDiagnosticStore.Default;
        this.hdrPreparation=hdrPreparation;
        InitializeComponent(); Targets.ItemsSource = rows;
        Loc.Changed += RefreshLanguage;
        Closed += (_, _) => {closed=true;CancelBatchSizeEstimate();targetDimensionsCache.Clear();Loc.Changed -= RefreshLanguage;};
        Jpeg.IsChecked = job.Format == ExportFormat.Jpeg;
        HdrJpeg.IsChecked = job.Format == ExportFormat.HdrJpeg;
        SdrJpeg.IsChecked = job.Format == ExportFormat.SdrJpeg;
        Png.IsChecked = job.Format == ExportFormat.Png;
        Tiff.IsChecked = job.Format == ExportFormat.Tiff;
        Dng.IsChecked = job.Format == ExportFormat.RenderedDng;
        SourceName.Text = Path.GetFileName(job.Source); SourceName.ToolTip = job.Source;
        Loaded += async (_, _) => {
            try { var source=await Task.Run(() => RenderEngine.Thumbnail(job.Source, this.appPaths));if(closed || closeRequested)return;SourceThumbnail.Source=source; } catch (Exception) { }
            if(closed || closeRequested)return;
            await LoadThumbnails();
        };
        Closing += (_, args) => {
            if(Busy){args.Cancel=true;closeRequested=true;if(Running)CancelExecution();return;}
            if(!PreserveOnUpdateExit && !Frozen && !job.Started && !Discarded)try{journal.Discard(job);Discarded=true;CloseFailed=false;}catch(Exception error){args.Cancel=true;CloseFailed=true;closeRequested=false;job.Error=AdjustmentTransferPresentation.Detail(error);Refresh();_=LoadThumbnails();}
        };
        ready = true;
        RefreshLanguage();
    }

    private void NotifyBusyChanged()
    {
        var current = Busy;
        if (current == lastReportedBusy) return;
        lastReportedBusy = current;
        BusyChanged?.Invoke(current);
    }

    private void RefreshLanguage()
    {
        var state = RenderEngine.PrepareInputSettings(job.Source,job.Settings.Restore());
        var raster=LibraryEntry.IsRaster(job.Source);
        var lookName = job.Look == null && !job.Settings.HasLook ? Loc.Text("中性") : job.LookName;
        SourceLook.Text = $"{lookName} · {ParameterSpec.All[(int)Parameter.Strength].ToDisplay(state[Parameter.Strength]):0}%";
        SourceSummary.Text = Loc.Format("曝光  {0:+0.00;-0.00;0.00} EV\n白平衡  {1}\n曝光基准  {2}", state[Parameter.Exposure], raster ? Loc.Text("不适用") : state.CameraWhiteBalance ? Loc.Text("拍摄时设置") : Loc.Text("自定义"), raster ? Loc.Text("显示图像") : new[] { Loc.Text("标准显影"), Loc.Text("匹配内嵌预览"), Loc.Text("传感器基准") }[state.ExposureMode]);
        AllSettings.Text = Frozen ? string.Join("\n\n",job.Items.Select(item=>
            item.Frozen is {} frozen ?
                Path.GetFileName(item.Input)+" · "+frozen.OutputFormat.Title()+" · "+(frozen.LongEdge?.ToString() ?? Loc.Text("原尺寸"))+"\n"+
                BatchSettingsText.Describe(frozen.Settings,frozen.LookName,item.Input) :
                Path.GetFileName(item.Input)+"\n"+item.Error)) :
            BatchSettingsText.Describe(job.Settings,lookName,job.Source);
        SourceHeading.Text=Loc.Text(Frozen ? "逐张参数已冻结" : "调整来源");
        SourcePhoto.Visibility=SourceSummary.Visibility=Frozen ? Visibility.Collapsed : Visibility.Visible;
        Refresh();
    }

    private static string Row(string title, string value) => $"{Loc.Text(title)}  {value}";
    private static string OnOff(bool on) => Loc.Text(on ? "开启" : "停用");
    private static string Number(double value) => value.ToString("0.#", CultureInfo.GetCultureInfo(Loc.Language));

    internal void Refresh()
    {
        Heading.Text = preflighting ? Loc.Text("正在检查照片…") : Running ? cancellation.IsCancellationRequested ? Loc.Text("正在停止…") : Loc.Text("正在导出") :
            job.Interrupted ? Loc.Text("导出已中断") : job.Cancelled ? Loc.Text("导出已取消") : job.Started ? Loc.Text("导出完成") : Loc.Text("批量导出");
        Summary.Text = job.Started ? Loc.Format("成功 {0} 张 · 失败 {1} 张 · 未处理 {2} 张", job.SucceededCount, job.FailedCount, job.RemainingCount) : Loc.Format("已选 {0} 张", job.SelectedCount);
        if (!Frozen && job.Settings.HDR?.Mode != HDRMode.Hdr && job.Settings.AIDenoiseEnabled &&
            job.Items.Any(item => item.Selected && PhotoInput.IsRaster(item.Input)))
            Summary.Text += "\n" + Loc.Text("普通图片未使用 AI 降噪");
        ErrorText.Text = job.Error ?? ""; ErrorText.Visibility = string.IsNullOrEmpty(job.Error) ? Visibility.Collapsed : Visibility.Visible;
        Progress.Visibility = job.Started || preflighting ? Visibility.Visible : Visibility.Collapsed;Progress.IsIndeterminate=preflighting;
        Progress.Maximum = Math.Max(1, job.SelectedCount); Progress.Value = job.SucceededCount + job.FailedCount;
        AIStatus.Visibility=AIProgress.Visibility=aiProgress==null ? Visibility.Collapsed : Visibility.Visible;
        if(aiProgress is {} ai) {
            AIStatus.Text=Loc.Format("{0} · {1}/{2}",Loc.Text(ai.Phase switch {
                2=>"正在处理 RAW 噪声",3=>"正在处理颜色噪声",4=>"正在保存 AI 结果",_=>"正在准备 AI 降噪"}),ai.Done,ai.Total);
            AIProgress.IsIndeterminate=ai.Total==0;
            AIProgress.Value=ai.Total==0 ? 0 : Math.Clamp((double)ai.Done/ai.Total,0,1);
        }
        SelectionActions.Visibility = job.Started || Frozen ? Visibility.Collapsed : Visibility.Visible;
        SelectionActions.IsEnabled=!preflighting;
        var isHdr = job.Settings.HDR is { Mode: HDRMode.Hdr };
        FormatOptions.IsEnabled = !Frozen && !job.Started && !Running && !preflighting; ChooseFolder.IsEnabled = !Frozen && !Running && !preflighting;
        Tiff.Visibility = isHdr ? Visibility.Collapsed : Visibility.Visible;
        Tiff.IsEnabled = !isHdr && FormatOptions.IsEnabled;
        SizeSelection.IsEnabled = CustomLongEdge.IsEnabled = !Frozen && !job.Started && !Running && !preflighting;
        RefreshSizeControls();
        SharpeningSelection.IsEnabled = !Frozen && !job.Started && !Running && !preflighting && job.Format != ExportFormat.RenderedDng;
        RefreshSharpeningControls();
        TiffCompressionPanel.Visibility = !isHdr && job.Format == ExportFormat.Tiff ? Visibility.Visible : Visibility.Collapsed;
        TiffCompressionSelection.IsEnabled = !Frozen && !job.Started && !Running && !preflighting && !isHdr && job.Format == ExportFormat.Tiff;
        RefreshTiffCompressionControls();
        ColorSpacePanel.Visibility = !isHdr && job.Format.SupportsExportColorSpace() ? Visibility.Visible : Visibility.Collapsed;
        ColorSpaceSelection.IsEnabled = !Frozen && !job.Started && !Running && !preflighting && !isHdr && job.Format.SupportsExportColorSpace();
        RefreshColorSpaceControls();
        var showJpegQuality = job.Format.SupportsJpegQuality();
        JpegQualityPanel.Visibility = showJpegQuality ? Visibility.Visible : Visibility.Collapsed;
        JpegQualitySlider.IsEnabled = !Frozen && !job.Started && !Running && !preflighting && showJpegQuality;
        foreach (var btn in new[] { JpegPreset80, JpegPreset90, JpegPreset95, JpegPreset100 })
            btn.IsEnabled = JpegQualitySlider.IsEnabled;
        JpegSizeEstimateRow.Visibility = job.Format.SupportsJpegSizeEstimation() ? Visibility.Visible : Visibility.Collapsed;
        RefreshJpegQualityControls();
        ScheduleBatchSizeEstimate();
        var showPrivacy = job.Format != ExportFormat.RenderedDng;
        PrivacyPanel.Visibility = showPrivacy ? Visibility.Visible : Visibility.Collapsed;
        IncludeLocationCheck.IsEnabled = IncludeSerialNumbersCheck.IsEnabled = !Frozen && !job.Started && !Running && !preflighting && showPrivacy;
        RefreshPrivacyControls();
        Destination.Text = job.OutputDirectory == null ? Loc.Text("未选择") : Path.GetFileName(job.OutputDirectory.TrimEnd(Path.DirectorySeparatorChar));
        Destination.ToolTip = job.OutputDirectory;
        EmptyState.Visibility = job.Items.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        foreach (var old in rows.Where(row => !job.Items.Any(item => item.Id == row.Item.Id)).ToArray()) rows.Remove(old);
        foreach (var item in job.Items)
        {
            var row = rows.FirstOrDefault(row => row.Item.Id == item.Id);
            if (row == null) { row = new BatchRow(item, Select); rows.Add(row); }
            row.Refresh(item, !Frozen && !job.Started && !preflighting, !Running && !preflighting && item.CanSelect && !item.AwaitingTargetSettings);
        }
        CloseAction.Content = job.Started || Frozen ? Loc.Text("关闭") : Loc.Text("取消"); CloseAction.IsEnabled = !Running;
        RevealFolder.Visibility = job.SucceededCount > 0 ? Visibility.Visible : Visibility.Collapsed;
        PrimaryAction.Content = Running ? cancellation.IsCancellationRequested ? Loc.Text("正在停止…") : Loc.Text("取消导出") :
            !job.Started ? Loc.Format("导出 {0} 张", job.SelectedCount) : job.RemainingCount > 0 ? Loc.Format("继续未完成的 {0} 张", job.SelectedCount - job.SucceededCount) : Loc.Format("重试失败的 {0} 张", job.FailedCount);
        PrimaryAction.Visibility = !Running && job.Started && job.SucceededCount == job.SelectedCount ? Visibility.Collapsed : Visibility.Visible;
        Footnote.Text=Running ? Loc.Text(aiProgress!=null ? "AI 准备可取消；已完成的输出会保留。" : "当前项完成后停止，已完成的输出会保留。") : Loc.Text(Frozen ? "使用每张照片已冻结的调整，保留逐张差异。" : "仅用于本次导出，保留各照片原有调整");
        DiscardTask.IsEnabled=!Running && !preflighting;
        PrimaryAction.IsEnabled = !preflighting && (Running ? !cancellation.IsCancellationRequested : job.SelectedCount > 0 && job.OutputDirectory != null &&
            (!editingCustomSize || ExportSize.Parse(CustomLongEdge.Text) != null));
    }

    private void SaveDraft()
    {
        try { journal.Save(job); job.Error = null; UpdateJournalFailed=false; }
        catch (Exception error) { UpdateJournalFailed=true;job.Error = Loc.Format("任务未保存：{0}", AdjustmentTransferPresentation.Detail(error)); }
        Refresh();
    }
    public bool PrepareForUpdate()
    {
        if(UpdateTasksRunning)return false;
        SaveDraft();return !UpdateJournalFailed;
    }
    private void Select(Guid id, bool selected)
    {
        if (Frozen || job.Started || Running || preflighting) return;
        var index = job.Items.FindIndex(x => x.Id == id);
        if (index >= 0 && job.Items[index].CanSelect) { job.Items[index] = job.Items[index] with { Selected = selected }; SaveDraft(); }
    }
    private async void AddClicked(object sender, RoutedEventArgs e)
    {
        if (Frozen || Running || job.Started || preflighting) return;
        var picker = new OpenFileDialog { Title = Loc.Text("选择待导出的照片"), Multiselect = true,
            Filter = Loc.Text("照片|") + LibraryEntry.ImageFilter };
        if (picker.ShowDialog(this) != true) return;
        await AddInputs(picker.FileNames);
    }
    internal async Task AddInputs(IEnumerable<string> inputs)
    {
        if(Frozen || Running || job.Started || preflighting || closed)return;
        CloseFailed=closeRequested=false;preflighting=true;NotifyBusyChanged();Refresh();var errors=new List<string>();
        var snapshot=job.Copy();
        try
        {
            var checkedItems=await Task.Run(()=>{
                var accepted=new List<BatchItem>();using var validator=new RenderEngine(0,aiBackend:job.AIBackend,aiDeviceID:job.AIDeviceID,aiDiagnostics:aiDiagnostics,appPaths:appPaths);
                foreach(var input in inputs.Distinct(StringComparer.OrdinalIgnoreCase))
                {
                    if(closeRequested)break;
                    try { accepted.Add(ValidateInput(snapshot,BatchItem.Create(input) with {Selected=true},validator)); }
                    catch(Exception error){errors.Add(Path.GetFileName(input)+": "+AdjustmentTransferPresentation.Detail(error));}
                }
                return accepted;
            });
            if(closed || closeRequested)return;
            foreach(var item in checkedItems){var index=job.Items.FindIndex(x=>StringComparer.OrdinalIgnoreCase.Equals(x.Input,item.Input));if(index<0)job.Items.Add(item);else job.Items[index]=item;}
            SaveDraft();if(errors.Count>0)job.Error=string.Join("\n",errors);
            await LoadThumbnails();
        }
        catch(Exception error){if(!closed)job.Error=AdjustmentTransferPresentation.Detail(error);}
        finally{preflighting=false;if(!closed){Refresh();if(closeRequested && !Busy)Close();}NotifyBusyChanged();}
    }
    private BatchItem ValidateInput(BatchJob snapshot, BatchItem item, RenderEngine validator)
    {
        try {
            if (!item.Identity.SameFile(OriginalIdentity.Read(item.Input))) throw new PhotoChangedException();
            var prepared=BatchHDRPreparation.Required(snapshot) ? RequireHDRPreparation().Prepare(snapshot,item) : null;
            var effective=prepared?.Settings.Restore() ??
                RenderEngine.PrepareBatchSettings(snapshot.Source,item.Input,snapshot.Settings.Restore());
            if (prepared == null && effective.IsHDREditing)
                BatchSelectionExport.ValidateHDRFormat(item.Input,effective.Capture(),ExportFormat.SdrJpeg);
            if (effective.ActiveAIDenoise)
                RenderEngine.ValidateAIInput(item.Input,snapshot.AIDeviceID,effective.X3fMode,appPaths);
            else
                validator.Render(item.Input,effective,prepared == null ? snapshot.Look : prepared.Look,64,statistics:false,clipping:false,viewportPreview:true);
            return ApplyFormatValidation(item with {ValidationError=null,HDRJpegIncompatible=!effective.IsHDREditing},snapshot.Format);
        } catch (Exception error) {
            return item with {ValidationError=AdjustmentTransferPresentation.Detail(error),HDRJpegIncompatible=false,Selected=false};
        }
    }
    private static BatchItem ApplyFormatValidation(BatchItem item, ExportFormat format)
    {
        // 只有通过文件和解码检查的 SDR 项才会记录格式冲突。
        if (item.HDRJpegIncompatible != true) return item;
        return format == ExportFormat.HdrJpeg
            ? item with {ValidationError=Loc.Text("HDR JPEG 需要启用 HDR 编辑。"),Selected=false}
            : item with {ValidationError=null};
    }
    internal Task LoadThumbnails()
    {
        if(thumbnailLoading is { IsCompleted:false })return thumbnailLoading;
        return thumbnailLoading=ReadThumbnails();
    }
    private async Task ReadThumbnails()
    {
        var attempted=new HashSet<Guid>();
        while(!closed && !closeRequested && rows.FirstOrDefault(row=>row.Thumbnail==null && !attempted.Contains(row.Item.Id)) is {} row)
        {
            attempted.Add(row.Item.Id);
            try {
                var image=await Task.Run(() => RenderEngine.Thumbnail(row.Input, appPaths));
                if(closed || closeRequested)return;
                if(rows.Contains(row))row.SetThumbnail(image);
            } catch (Exception) { }
        }
    }
    private void SelectAllClicked(object sender, RoutedEventArgs e) => SelectAll(true);
    private void SelectNoneClicked(object sender, RoutedEventArgs e) => SelectAll(false);
    internal void SelectAll(bool value)
    {
        if (Frozen || job.Started || Running || preflighting) return;
        job.Items = job.Items.Select(x => x with { Selected = value && x.CanSelect }).ToList(); SaveDraft();
    }
    private void RemoveClicked(object sender, RoutedEventArgs e)
    {
        if (!Frozen && !job.Started && !Running && !preflighting && sender is FrameworkElement { DataContext: BatchRow row }) { job.Items.RemoveAll(x => x.Id == row.Item.Id); SaveDraft(); }
    }
    private void FolderClicked(object sender, RoutedEventArgs e)
    {
        if(Frozen || Running || preflighting)return;
        var picker = new OpenFolderDialog { Title = Loc.Text("选择输出文件夹") };
        if (picker.ShowDialog(this) == true) { job.OutputDirectory = picker.FolderName; SaveDraft(); }
    }
    private async void FormatChanged(object sender, RoutedEventArgs e)
    {
        if (!ready || Frozen || job.Started || Running || preflighting || closed) return;
        var format = Dng.IsChecked == true ? ExportFormat.RenderedDng :
            Tiff.IsChecked == true ? ExportFormat.Tiff :
            Png.IsChecked == true ? ExportFormat.Png : HdrJpeg.IsChecked == true ? ExportFormat.HdrJpeg :
            SdrJpeg.IsChecked == true ? ExportFormat.SdrJpeg : ExportFormat.Jpeg;
        if (job.Settings.HDR is { Mode: HDRMode.Hdr } && format == ExportFormat.Tiff)
        {
            job.Error = Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。");
            var fallback = job.Format switch {
                ExportFormat.HdrJpeg => HdrJpeg, ExportFormat.SdrJpeg => SdrJpeg,
                ExportFormat.Png => Png, ExportFormat.RenderedDng => Dng, _ => Jpeg
            };
            fallback.IsChecked = true;
            Refresh();
            return;
        }
        if (job.Format == format) return;
        if (job.Items.All(item => item.HDRJpegIncompatible != null) ||
            job.Format != ExportFormat.HdrJpeg && format != ExportFormat.HdrJpeg) {
            job.Format=format;
            if (format == ExportFormat.RenderedDng) job.OutputSharpening = OutputSharpening.Off;
            job.Items=job.Items.Select(item => ApplyFormatValidation(item,format)).ToList();
            SaveDraft();
            return;
        }
        CloseFailed=closeRequested=false;
        preflighting=true;
        NotifyBusyChanged();
        Refresh();
        var snapshot=job.Copy();
        snapshot.Format=format;
        if (format == ExportFormat.RenderedDng) snapshot.OutputSharpening = OutputSharpening.Off;
        try {
            var checkedItems=await Task.Run(() => {
                using var validator=new RenderEngine(0,aiBackend:snapshot.AIBackend,aiDeviceID:snapshot.AIDeviceID,aiDiagnostics:aiDiagnostics,appPaths:appPaths);
                var items=new List<BatchItem>();
                foreach (var item in snapshot.Items) {
                    if (closeRequested) break;
                    items.Add(item.HDRJpegIncompatible == null ? ValidateInput(snapshot,item,validator) : ApplyFormatValidation(item,format));
                }
                return items;
            });
            if (closed || closeRequested) return;
            job.Format=format;
            if (format == ExportFormat.RenderedDng) job.OutputSharpening = OutputSharpening.Off;
            job.Items=checkedItems;
            SaveDraft();
        } catch (Exception error) {
            if (!closed) {
                var previous = job.Format switch {
                    ExportFormat.HdrJpeg => HdrJpeg, ExportFormat.SdrJpeg => SdrJpeg,
                    ExportFormat.Png => Png, ExportFormat.Tiff => Tiff, ExportFormat.RenderedDng => Dng, _ => Jpeg
                };
                previous.IsChecked=true;
                job.Error=AdjustmentTransferPresentation.Detail(error);
            }
        } finally {
            preflighting=false;
            if (!closed) { Refresh(); if (closeRequested && !Busy) Close(); }
            NotifyBusyChanged();
        }
    }
    private void RefreshSizeControls()
    {
        refreshingSize=true;
        try
        {
            if (!editingCustomSize || job.Started)
            {
                var index=job.LongEdge switch { 2048 => 1, 3000 => 2, 4096 => 3, null => 0, _ => 4 };
                SizeSelection.SelectedIndex=index;
                CustomLongEdge.Text=index == 4 ? job.LongEdge?.ToString() ?? "" : "";
                editingCustomSize=index == 4;
            }
            CustomLongEdge.Visibility=editingCustomSize ? Visibility.Visible : Visibility.Collapsed;
        }
        finally { refreshingSize=false; }
    }
    private void RefreshSharpeningControls()
    {
        refreshingSharpening = true;
        try
        {
            var effective = job.Format == ExportFormat.RenderedDng ? OutputSharpening.Off : job.EffectiveOutputSharpening;
            SharpeningSelection.SelectedIndex = Math.Clamp((int)effective, 0, 3);
        }
        finally { refreshingSharpening = false; }
    }
    private void SharpeningChanged(object sender, SelectionChangedEventArgs e)
    {
        if (Frozen || !ready || refreshingSharpening || job.Started || Running || preflighting || closed) return;
        if (job.Format == ExportFormat.RenderedDng) return;
        if (SharpeningSelection.SelectedItem is not ComboBoxItem { Tag: string tag } || !int.TryParse(tag, out var raw)) return;
        var selected = Enum.IsDefined((OutputSharpening)raw) ? (OutputSharpening)raw : OutputSharpening.Off;
        if (job.EffectiveOutputSharpening == selected) return;
        job.OutputSharpening = selected;
        SaveDraft();
    }
    private void RefreshTiffCompressionControls()
    {
        refreshingTiffCompression = true;
        try
        {
            var effective = job.EffectiveTiffCompression;
            TiffCompressionSelection.SelectedIndex = Math.Clamp((int)effective, 0, 1);
        }
        finally { refreshingTiffCompression = false; }
    }
    private void TiffCompressionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (Frozen || !ready || refreshingTiffCompression || job.Started || Running || preflighting || closed) return;
        if (job.Format != ExportFormat.Tiff) return;
        if (TiffCompressionSelection.SelectedItem is not ComboBoxItem { Tag: string tag } || !int.TryParse(tag, out var raw)) return;
        var selected = Enum.IsDefined((TiffCompression)raw) ? (TiffCompression)raw : TiffCompression.Deflate;
        if (job.TiffCompression == selected) return;
        job.TiffCompression = selected;
        SaveDraft();
    }
    private void RefreshColorSpaceControls()
    {
        refreshingColorSpace = true;
        try
        {
            var effective = job.EffectiveExportColorSpace;
            ColorSpaceSelection.SelectedIndex = Math.Clamp((int)effective, 0, 3);
        }
        finally { refreshingColorSpace = false; }
    }
    private void ColorSpaceChanged(object sender, SelectionChangedEventArgs e)
    {
        if (Frozen || !ready || refreshingColorSpace || job.Started || Running || preflighting || closed) return;
        if (job.Settings.HDR is { Mode: HDRMode.Hdr } || !job.Format.SupportsExportColorSpace()) return;
        if (ColorSpaceSelection.SelectedItem is not ComboBoxItem { Tag: string tag } || !int.TryParse(tag, out var raw)) return;
        var selected = Enum.IsDefined((ExportColorSpace)raw) ? (ExportColorSpace)raw : ExportColorSpace.Srgb;
        if (job.ExportColorSpace == selected) return;
        job.ExportColorSpace = selected;
        SaveDraft();
    }
    private void RefreshJpegQualityControls()
    {
        refreshingJpegQuality = true;
        try
        {
            var effective = job.EffectiveJpegQuality;
            JpegQualityValueText.Text = effective.ToString();
            System.Windows.Documents.Typography.SetNumeralAlignment(JpegQualityValueText, FontNumeralAlignment.Tabular);
            System.Windows.Documents.Typography.SetNumeralAlignment(JpegSizeEstimateValue, FontNumeralAlignment.Tabular);
            if ((int)Math.Round(JpegQualitySlider.Value) != effective)
                JpegQualitySlider.Value = effective;
            var accent = (SolidColorBrush)new BrushConverter().ConvertFromString("#F2CE48")!;
            var accentFill = new SolidColorBrush(Color.FromArgb(36, 242, 206, 72));
            foreach (var (preset, btn) in new[] { (80, JpegPreset80), (90, JpegPreset90), (95, JpegPreset95), (100, JpegPreset100) })
            {
                if (preset == effective)
                {
                    btn.BorderBrush = accent;
                    btn.Background = accentFill;
                    btn.Foreground = accent;
                }
                else
                {
                    btn.ClearValue(Control.BorderBrushProperty);
                    btn.ClearValue(Control.BackgroundProperty);
                    btn.ClearValue(Control.ForegroundProperty);
                }
            }
        }
        finally { refreshingJpegQuality = false; }
    }
    private void JpegQualitySliderChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (Frozen || !ready || refreshingJpegQuality || job.Started || Running || preflighting || closed) return;
        if (!job.Format.SupportsJpegQuality()) return;
        var next = ExportJpegQuality.Clamp((int)Math.Round(e.NewValue));
        if (job.JpegQuality == next) return;
        job.JpegQuality = next;
        SaveDraft();
    }
    private void JpegQualityPresetClicked(object sender, RoutedEventArgs e)
    {
        if (Frozen || !ready || job.Started || Running || preflighting || closed) return;
        if (!job.Format.SupportsJpegQuality()) return;
        if (sender is not Button { Tag: string tag } || !int.TryParse(tag, out var parsed)) return;
        var next = ExportJpegQuality.Clamp(parsed);
        if (job.JpegQuality == next) return;
        job.JpegQuality = next;
        SaveDraft();
    }
    private void CancelBatchSizeEstimate()
    {
        sizeEstimateCts?.Cancel();
        sizeEstimateCts?.Dispose();
        sizeEstimateCts = null;
    }
    private void ScheduleBatchSizeEstimate()
    {
        if (closed || !job.Format.SupportsJpegSizeEstimation())
        {
            CancelBatchSizeEstimate();
            lastEstimateKey = null;
            JpegSizeEstimateValue.Text = "—";
            return;
        }
        var selectedItems = job.Items.Where(item => item.Selected && item.CanSelect).ToArray();
        if (selectedItems.Length == 0)
        {
            CancelBatchSizeEstimate();
            lastEstimateKey = null;
            JpegSizeEstimateValue.Text = "—";
            return;
        }
        int? activeLongEdge = editingCustomSize ? ExportSize.Parse(CustomLongEdge.Text) : job.LongEdge;
        if (editingCustomSize && activeLongEdge == null)
        {
            CancelBatchSizeEstimate();
            lastEstimateKey = null;
            JpegSizeEstimateValue.Text = "—";
            return;
        }
        var key = $"{job.Format}|{activeLongEdge ?? 0}|{job.EffectiveJpegQuality}|{job.EffectiveExportColorSpace}|{string.Join(",", selectedItems.Select(x => $"{x.Id}:{x.Identity.Length}:{x.Identity.Modified}"))}";
        if (string.Equals(key, lastEstimateKey, StringComparison.Ordinal)) return;
        lastEstimateKey = key;
        CancelBatchSizeEstimate();
        var cts = new CancellationTokenSource();
        sizeEstimateCts = cts;
        var snapshot = job.Copy();
        JpegSizeEstimateValue.Text = Loc.Text("估算中…");
        _ = RunBatchSizeEstimateAsync(snapshot, selectedItems, activeLongEdge, cts.Token);
    }
    private async Task RunBatchSizeEstimateAsync(BatchJob snapshot, BatchItem[] selectedItems, int? longEdge, CancellationToken token)
    {
        try
        {
            await Task.Delay(80, token);
            var est = await Task.Run(() =>
            {
                ulong totalEst = 0, totalMin = 0, totalMax = 0;
                int lastW = 0, lastH = 0;
                bool anySample = false;
                foreach (var item in selectedItems)
                {
                    if (token.IsCancellationRequested) return null;
                    var itemSnap = snapshot.SnapshotFor(item);
                    var settings = itemSnap.Settings.Restore();
                    var dimKey = $"{item.Input}|{item.Identity.Length}|{item.Identity.Modified}|{settings.Geometry}|{settings.X3fMode}|{settings.Processing.Version}";
                    if (!targetDimensionsCache.TryGetValue(dimKey, out var dims))
                    {
                        var probed = RenderEngine.ProbeNativeDimensions(item.Input, settings);
                        if (probed is not { } p) return null;
                        dims = p;
                        targetDimensionsCache[dimKey] = dims;
                    }
                    var estimateInput = itemSnap.OutputFormat.ResolveJpegSizeEstimateInput(settings.IsHDREditing, snapshot.EffectiveExportColorSpace);
                    var single = RenderEngine.EstimateJpegFileSize(
                        null,
                        dims.Width,
                        dims.Height,
                        longEdge,
                        snapshot.EffectiveJpegQuality,
                        estimateInput.ColorSpace,
                        estimateInput.IsHdr);
                    if (single == null) return null;
                    totalEst += single.EstimatedBytes;
                    totalMin += single.MinBytes;
                    totalMax += single.MaxBytes;
                    lastW = single.OutputWidth;
                    lastH = single.OutputHeight;
                    anySample = anySample || single.UsedImageSample;
                }
                return new JpegSizeEstimate(lastW, lastH, totalEst, totalMin, totalMax, anySample);
            }, token);
            if (token.IsCancellationRequested || closed) return;
            await Dispatcher.InvokeAsync(() =>
            {
                if (token.IsCancellationRequested || closed) return;
                JpegSizeEstimateValue.Text = est != null ? ExportJpegQuality.FormatApproximateBatchBytes(est.EstimatedBytes) : "—";
            });
        }
        catch (OperationCanceledException) { }
        catch
        {
            if (!token.IsCancellationRequested && !closed)
                await Dispatcher.InvokeAsync(() => { if (!closed) JpegSizeEstimateValue.Text = "—"; });
        }
    }
    private void RefreshPrivacyControls()
    {
        refreshingPrivacy = true;
        try
        {
            IncludeLocationCheck.IsChecked = job.EffectiveIncludeLocation;
            IncludeSerialNumbersCheck.IsChecked = job.EffectiveIncludeSerialNumbers;
        }
        finally { refreshingPrivacy = false; }
    }
    private void PrivacyChanged(object sender, RoutedEventArgs e)
    {
        if (Frozen || !ready || refreshingPrivacy || job.Started || Running || preflighting || closed) return;
        if (job.Format == ExportFormat.RenderedDng) return;
        var nextLocation = IncludeLocationCheck.IsChecked == true;
        var nextSerials = IncludeSerialNumbersCheck.IsChecked == true;
        if (job.IncludeLocation == nextLocation && job.IncludeSerialNumbers == nextSerials) return;
        job.IncludeLocation = nextLocation;
        job.IncludeSerialNumbers = nextSerials;
        SaveDraft();
    }
    private void ExportSizeChanged(object sender, SelectionChangedEventArgs e)
    {
        if (Frozen || !ready || refreshingSize || job.Started || Running || SizeSelection.SelectedItem is not ComboBoxItem { Tag: string tag }) return;
        if (tag == "custom")
        {
            editingCustomSize=true;
            Refresh(); CustomLongEdge.Focus(); CustomLongEdge.SelectAll();
            return;
        }
        editingCustomSize=false;
        job.LongEdge=tag == "original" ? null : ExportSize.Parse(tag);
        SizeError.Text=""; SaveDraft();
    }
    private void CustomSizeKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter) { CommitCustomSize(); e.Handled=true; }
        else if (e.Key == Key.Escape) { editingCustomSize=false; Refresh(); e.Handled=true; }
    }
    private void CustomSizeCommitted(object sender, KeyboardFocusChangedEventArgs e) { if (!refreshingSize && SizeSelection.SelectedItem is ComboBoxItem { Tag: "custom" }) CommitCustomSize(); }
    private void CustomSizeTextChanged(object sender, TextChangedEventArgs e)
    {
        if (Frozen || !ready || refreshingSize || !editingCustomSize || job.Started || Running) return;
        SizeError.Text=ExportSize.Parse(CustomLongEdge.Text) == null ? Loc.Text("请输入 1 到 65535 之间的整数。") : "";
        PrimaryAction.IsEnabled=job.SelectedCount > 0 && job.OutputDirectory != null && ExportSize.Parse(CustomLongEdge.Text) != null;
    }
    private bool CommitCustomSize()
    {
        if(Frozen)return true;
        var value=ExportSize.Parse(CustomLongEdge.Text);
        if (value is null)
        {
            SizeError.Text=Loc.Text("请输入 1 到 65535 之间的整数。"); return false;
        }
        job.LongEdge=value; SizeError.Text=""; SaveDraft();
        return true;
    }
    private void DiscardTaskClicked(object sender,RoutedEventArgs e)
    {
        if(Running || preflighting)return;
        if(MessageBox.Show(this,Loc.Text("结束此任务并保留已导出的照片？"),Loc.Text("结束导出任务"),MessageBoxButton.YesNo,MessageBoxImage.Question)!=MessageBoxResult.Yes)return;
        try{journal.Discard(job);Discarded=true;Close();}catch(Exception error){job.Error=AdjustmentTransferPresentation.Detail(error);Refresh();}
    }
    private void CloseClicked(object sender, RoutedEventArgs e)
    {
        Close();
    }
    private void RevealFolderClicked(object sender, RoutedEventArgs e) { if (job.OutputDirectory != null) Process.Start(new ProcessStartInfo(job.OutputDirectory) { UseShellExecute = true }); }
    private void RevealClicked(object sender, RoutedEventArgs e)
    {
        if (sender is FrameworkElement { DataContext: BatchRow { Item.Output: {} path } })
            Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{path}\"") { UseShellExecute = true });
    }
    public void CancelExecution() { cancellation.Cancel(); Refresh(); }
    private BatchHDRPreparation RequireHDRPreparation() => hdrPreparation ?? throw new InvalidOperationException(Loc.Text("无法读取调整记录"));
    internal async void PrimaryClicked(object sender, RoutedEventArgs e)
    {
        if (Running) { CancelExecution(); return; }
        await StartExecution();
    }
    internal async Task<bool> StartExecution()
    {
        if(closed || closeRequested || preflighting || Running || Discarded)return false;
        if (job.SelectedCount == 0 || job.OutputDirectory == null) return false;
        if (!job.Started && editingCustomSize && !CommitCustomSize()) return false;
        CloseFailed=closeRequested=false;Running = true; cancellation = new(); NotifyBusyChanged(); Refresh();
        var before = job.Copy();
        var work = job.Copy(); var failuresOnly = job.Started && job.RemainingCount == 0;
        var runFailed = new HashSet<Guid>();
        try
        {
            await Task.Run(() => {
                if (BatchHDRPreparation.Required(work) || work.Items.Any(item => item.AwaitingTargetSettings)) {
                    work=RequireHDRPreparation().Freeze(work,journal,cancellation.Token);
                    foreach (var item in work.Items.Where(item => item.AwaitingTargetSettings))
                        runFailed.Add(item.Id);
                }
                var previousStatuses = work.Items.ToDictionary(item => item.Id, item => item.Status);
                if (work.Format is not (ExportFormat.RenderedDng or ExportFormat.HdrJpeg or ExportFormat.Tiff)) ExportMetadata.VerifyAvailable();
                using var engine = createEngine(work.AIBackend);engine.SetAIDevice(work.AIDeviceID);
                BatchRunner.Run(work, journal, failuresOnly, cancellation.Token,
                    (updated, _) => {
                        foreach (var item in updated.Items)
                        {
                            if (item.Status == BatchStatus.Failed && previousStatuses.TryGetValue(item.Id, out var previous) && previous != BatchStatus.Failed)
                                runFailed.Add(item.Id);
                            previousStatuses[item.Id] = item.Status;
                        }
                        Dispatcher.BeginInvoke(new Action(() => SetRunJob(updated)));
                    },
                    (input, settings, look, destination, longEdge, outputSharpening, format, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, jpegQuality) => {
                        if(settings.ActiveAIDenoise) {
                            using var progress=new AIPreparation((phase,done,total)=>
                                Dispatcher.BeginInvoke(new Action(()=>{aiProgress=new(AIDenoiseStatus.Running,phase,done,total);Refresh();})));
                            using var registration=cancellation.Token.Register(progress.Cancel);
                            engine.SetCancellation(cancellation.Token);
                            try { engine.PrepareAI(input,settings,progress); cancellation.Token.ThrowIfCancellationRequested(); }
                            finally {
                                // 取消只中止 AI 准备；成片导出必须完成当前项。
                                engine.SetCancellation(CancellationToken.None);
                                Dispatcher.BeginInvoke(new Action(()=>{aiProgress=null;Refresh();}));
                            }
                        }
                        engine.Render(input, settings, look, 0, output: destination, longEdge: longEdge, formatOverride: format, outputSharpening: outputSharpening, tiffCompression: tiffCompression, exportColorSpace: exportColorSpace, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, jpegQuality: jpegQuality);
                    },
                    resolveX3fMode: null,
                    prepareStage1: static (input, _, token) => PrefetchInputFile(input, token));
            });
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { work.Cancelled=true; }
        catch (Exception error)
        {
            if(work.Settings.ActiveAIDenoise || work.Items.Any(item=>item.Selected && item.Frozen?.Settings.ActiveAIDenoise==true))
                aiDiagnostics.Capture(error,new("batch",work.AIDeviceID,work.AIBackend,Devices:RenderEngine.GetAIDevices().JSON,ModelDirectory:RenderEngine.ResolveAIModelDirectory(appPaths)));
            work.Error = AdjustmentTransferPresentation.Detail(error); work.Interrupted = true;
            try { journal.Save(work); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
        finally
        {
            Running = false; aiProgress=null;
            SetRunJob(work);
            RunCompleted?.Invoke(before, job.Copy(), runFailed.Count);
            NotifyBusyChanged();
            if (closeRequested && !Busy && IsLoaded) Close();
        }
        return true;
    }

    private static void PrefetchInputFile(string input, CancellationToken cancellation)
    {
        cancellation.ThrowIfCancellationRequested();
        try
        {
            using var stream = new FileStream(input, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 65536, FileOptions.SequentialScan);
            var header = new byte[Math.Min(65536, (int)Math.Min(stream.Length, 65536))];
            if (header.Length > 0) _ = stream.Read(header, 0, header.Length);
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private void SetRunJob(BatchJob value)
    {
        var settingsChanged = job.Mode != value.Mode ||
            !job.Items.Where(item => item.AwaitingTargetSettings).SequenceEqual(value.Items.Where(item => item.AwaitingTargetSettings));
        job = value;
        if (settingsChanged) RefreshLanguage(); else Refresh();
    }

    private async void InspectClicked(object sender, RoutedEventArgs e)
    {
        if (Running || closed || closeRequested || sender is not FrameworkElement { DataContext: BatchRow row }) return;
        await InspectRowAsync(row);
    }

    internal async Task InspectRowAsync(BatchRow row, bool showPreviewWindow = true)
    {
        if (Running || closed || closeRequested) return;
        Window? preview = null;
        TextBlock? title = null;
        Image? image = null;
        if (showPreviewWindow)
        {
            title = new TextBlock { Text = Loc.Text("正在生成本次导出效果…"), Margin = new Thickness(16) };
            image = new Image { Stretch = Stretch.Uniform, Margin = new Thickness(16) };
            var panel = new DockPanel(); DockPanel.SetDock(title, Dock.Top); panel.Children.Add(title); panel.Children.Add(image);
            preview = new Window { Title = Loc.Format("{0} · 本次导出效果", row.Name), Owner = this, Width = 820, Height = 620, Content = panel };
            preview.Show();
        }
        activeInspections++;
        NotifyBusyChanged();
        var snapshot = job.Copy();
        try
        {
            var (frame, lookName) = await Task.Run(() => {
                BeforeInspectRenderForTests?.Invoke();
                if (!row.Item.Identity.SameFile(OriginalIdentity.Read(row.Input))) throw new InvalidOperationException(Loc.Text("原始文件已被替换，请重新选择照片。"));
                var prepareHDR=BatchHDRPreparation.Required(snapshot);
                var frozen=prepareHDR ? RequireHDRPreparation().Prepare(snapshot,row.Item) : snapshot.SnapshotFor(row.Item);
                if(snapshot.Mode==BatchJob.PerTargetFrozen || prepareHDR)frozen.VerifyLook();
                else if (frozen.Look != null && !File.Exists(frozen.Look)) throw new InvalidOperationException(Loc.Text("任务使用的外观文件不可用，请重新创建任务。"));
                using var engine = createEngine(snapshot.AIBackend);
                engine.SetAIDevice(snapshot.AIDeviceID);
                var settings=frozen.Settings.Restore();
                return (engine.Render(row.Input, settings, frozen.Look, 1600, statistics: false, clipping: false),frozen.LookName);
            });
            if (preview?.IsVisible == true && image != null && title != null)
            {
                image.Source = frame?.Image;
                title.Text = Loc.Format("{0} · 本次导出效果", lookName);
            }
        }
        catch (Exception error) { if (preview?.IsVisible == true && title != null) title.Text = AdjustmentTransferPresentation.Detail(error); }
        finally
        {
            activeInspections = Math.Max(0, activeInspections - 1);
            if (!closed && closeRequested && !Busy && IsLoaded) Close();
            NotifyBusyChanged();
        }
    }
}

public sealed class BatchRow : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;
    private readonly Action<Guid, bool> select;
    public BatchItem Item { get; private set; }
    public bool Editable { get; private set; }
    public bool Selectable=>Editable && Item.CanSelect;
    public bool CanInspect { get; private set; }
    public BitmapSource? Thumbnail { get; private set; }
    public string Name => Path.GetFileName(Item.Input);
    public string Input => Item.Input;
    public bool Selected { get => Item.Selected && Item.CanSelect; set { if (Selectable && value != Selected) select(Item.Id, value); } }
    public string Detail => Item.ValidationError!=null ? Loc.Text("验证失败")+"\n"+Item.ValidationError : Editable ? Path.GetDirectoryName(Input)! : Item.StatusText + (Item.Error == null ? "" : "\n" + Item.Error);
    public bool HasError => Item.ValidationError!=null || Item.Status == BatchStatus.Failed;
    public Visibility EditVisibility => Editable ? Visibility.Visible : Visibility.Collapsed;
    public Visibility OutputVisibility => Item.Status == BatchStatus.Succeeded ? Visibility.Visible : Visibility.Collapsed;
    public BatchRow(BatchItem item, Action<Guid, bool> select) { Item = item; this.select = select; }
    public void Refresh(BatchItem item, bool editable, bool canInspect) { Item = item; Editable = editable; CanInspect = canInspect; PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(null)); }
    public void SetThumbnail(BitmapSource? image) { Thumbnail = image; PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Thumbnail))); }
}
