using System.ComponentModel;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class BatchExportWindow : Window
{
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
