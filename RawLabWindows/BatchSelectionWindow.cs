using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Microsoft.Win32;

namespace RawLab.Windows;

internal sealed class BatchSelectionWindow : Window
{
    private sealed class PhotoRow(
        string photoId,
        StackPanel root,
        CheckBox selection,
        Button edit,
        Image thumbnail,
        TextBlock name,
        TextBlock errorLabel)
    {
        public string PhotoID { get; } = photoId;
        public StackPanel Root { get; } = root;
        public CheckBox Selection { get; } = selection;
        public Button Edit { get; } = edit;
        public Image Thumbnail { get; } = thumbnail;
        public TextBlock Name { get; } = name;
        public TextBlock ErrorLabel { get; } = errorLabel;
        public bool SyncingSelection { get; set; }
    }

    private readonly MainWindow editor;
    private readonly StackPanel rows=new();
    private readonly ScrollViewer scroll;
    private readonly TextBlock summary=AdjustmentDialogLayout.Text("");
    private readonly TextBlock source=AdjustmentDialogLayout.Text("");
    private readonly TextBlock emptyHint=AdjustmentDialogLayout.Text(Loc.Text("添加照片后，可同步调整、逐张微调并导出。"));
    private readonly Button sync,export,history,task;
    private readonly BatchSelectionCoordinator<PhotoRow,BitmapSource> coordinator;
    private double offset;
    private bool preparing,pendingReturn,closed;
    private readonly WrapPanel selectionActions=new();
    internal BatchSelectionWindow(MainWindow editor)
    {
        this.editor=editor;
        coordinator=new BatchSelectionCoordinator<PhotoRow,BitmapSource>(new BatchSelectionCoordinatorHooks<PhotoRow,BitmapSource>(
            CreateRow: CreateRow,
            InsertRow: (index, row) => rows.Children.Insert(index, row.Root),
            RemoveRow: row => rows.Children.Remove(row.Root),
            MoveRow: (from, to, row) => { rows.Children.RemoveAt(from); rows.Children.Insert(to, row.Root); },
            UpdateSelection: (row, isSelected) => {
                row.SyncingSelection=true;
                try { row.Selection.IsChecked=isSelected; }
                finally { row.SyncingSelection=false; }
            },
            UpdateFailure: ApplyRowFailure,
            UpdatePath: (row, path) => { row.Name.Text=Path.GetFileName(path); row.Name.ToolTip=path; },
            UpdateThumbnail: (row, image) => row.Thumbnail.Source=image,
            DecodeThumbnailAsync: (path, token) => Task.Run(() => {
                token.ThrowIfCancellationRequested();
                return RenderEngine.Thumbnail(path, editor.Paths);
            }, token),
            ValidatePhoto: photo => {
                try { photo.Validate(); return null; }
                catch (Exception error) { return AdjustmentTransferPresentation.Detail(error); }
            },
            PostToUi: action => {
                if (!closed && !Dispatcher.HasShutdownStarted) Dispatcher.BeginInvoke(action);
            },
            OnFailuresChanged: RefreshButtons));
        var root=AdjustmentDialogLayout.Configure(this,editor,"批量编辑","collection.window");Width=880;Height=760;
        var header=new StackPanel();root.Children.Add(header);
        var actions=selectionActions;header.Children.Add(actions);
        actions.Children.Add(AdjustmentDialogLayout.Button("添加照片","collection.add",()=>{
            var picker=new OpenFileDialog{Multiselect=true,Filter=Loc.Text("照片|")+LibraryEntry.ImageFilter};
            if(picker.ShowDialog(this)==true){editor.AddCollectionPhotos(picker.FileNames);Refresh();}
        }));
        actions.Children.Add(AdjustmentDialogLayout.Button("全选","collection.select-all",()=>{editor.Collection.SelectAll(true);Refresh();}));
        actions.Children.Add(AdjustmentDialogLayout.Button("取消全选","collection.select-none",()=>{editor.Collection.SelectAll(false);Refresh();}));
        header.Children.Add(summary);
        scroll=new ScrollViewer{Content=rows,VerticalScrollBarVisibility=ScrollBarVisibility.Auto};Grid.SetRow(scroll,1);root.Children.Add(scroll);
        scroll.ScrollChanged+=(_,_)=>offset=scroll.VerticalOffset;
        var footer=new StackPanel();Grid.SetRow(footer,2);root.Children.Add(footer);footer.Children.Add(source);
        var buttons=new WrapPanel{HorizontalAlignment=HorizontalAlignment.Right};footer.Children.Add(buttons);
        history=AdjustmentDialogLayout.Button("上次同步记录","collection.history",()=>editor.ShowCollectionHistory(this));buttons.Children.Add(history);
        task=AdjustmentDialogLayout.Button("查看批量任务…","collection.task",editor.ViewCollectionExport);buttons.Children.Add(task);
        sync=AdjustmentDialogLayout.Button("同步调整","collection.sync",async()=>{
            preparing=true;RefreshButtons();
            try{await editor.SynchronizeCollection(this);}finally{preparing=false;Refresh();}
        });buttons.Children.Add(sync);
        export=AdjustmentDialogLayout.Button("逐张导出","collection.export",()=>{new CollectionExportDialog(this,editor).ShowDialog();Refresh();});export.SetResourceReference(StyleProperty,"AccentButton");buttons.Children.Add(export);
        buttons.Children.Add(AdjustmentDialogLayout.Button("关闭","collection.close",Close));
        Activated+=(_,_)=>{if(!preparing)Refresh();};
        Closing+=(_,_)=>{if(preparing)editor.CancelCollectionOperation();coordinator.CancelPending();};
        Closed+=(_,_)=>{closed=true;coordinator.Dispose();};
    }
    internal void Refresh(bool restorePosition=false)
    {
        if(closed)return;
        pendingReturn|=restorePosition;
        var position=offset;
        var hasPhotos=editor.Collection.Photos.Count>0;
        if(hasPhotos)rows.Children.Remove(emptyHint);
        coordinator.Refresh(editor.Collection);
        if(!hasPhotos && !rows.Children.Contains(emptyHint))rows.Children.Add(emptyHint);
        scroll.ScrollToVerticalOffset(position);RefreshButtons();
        if(pendingReturn)Dispatcher.BeginInvoke(new Action(()=>{
            if(closed || !IsVisible || editor.Collection.Photos.Count==0)return;
            var index=Math.Clamp(editor.Collection.ReturnPosition,0,editor.Collection.Photos.Count-1);
            if(index<rows.Children.Count && rows.Children[index] is FrameworkElement row){row.BringIntoView();pendingReturn=false;}
        }),System.Windows.Threading.DispatcherPriority.Loaded);
    }
    private PhotoRow CreateRow(CollectionPhoto photo, bool isSelected, string? failure)
    {
        var panel=new StackPanel{Margin=new Thickness(0,8,0,12)};
        var rowPanel=new DockPanel();panel.Children.Add(rowPanel);
        var selection=new CheckBox{IsChecked=isSelected,Margin=new Thickness(0,0,12,0),VerticalAlignment=VerticalAlignment.Center};
        AutomationProperties.SetAutomationId(selection,"collection.select."+photo.ID);
        rowPanel.Children.Add(selection);
        var edit=AdjustmentDialogLayout.Button("编辑","collection.edit."+photo.ID,()=>{offset=scroll.VerticalOffset;editor.EditCollectionPhoto(photo.ID);});
        DockPanel.SetDock(edit,Dock.Right);rowPanel.Children.Add(edit);
        var remove=AdjustmentDialogLayout.Button("移除","collection.remove."+photo.ID,()=>{editor.Collection.Remove(photo.ID);Refresh();});
        DockPanel.SetDock(remove,Dock.Right);rowPanel.Children.Add(remove);
        var image=new Image{Width=64,Height=52,Stretch=Stretch.Uniform,Margin=new Thickness(0,0,12,0)};rowPanel.Children.Add(image);
        var name=AdjustmentDialogLayout.Text(Path.GetFileName(photo.Path));name.ToolTip=photo.Path;name.VerticalAlignment=VerticalAlignment.Center;rowPanel.Children.Add(name);
        var errorLabel=AdjustmentDialogLayout.Text("");errorLabel.SetResourceReference(TextBlock.ForegroundProperty,"ErrorForeground");
        errorLabel.Visibility=Visibility.Collapsed;panel.Children.Add(errorLabel);
        var row=new PhotoRow(photo.ID,panel,selection,edit,image,name,errorLabel);
        selection.Checked+=(_,_)=>{if(!row.SyncingSelection){editor.Collection.Select(row.PhotoID,true);RefreshButtons();}};
        selection.Unchecked+=(_,_)=>{if(!row.SyncingSelection){editor.Collection.Select(row.PhotoID,false);RefreshButtons();}};
        ApplyRowFailure(row,failure);
        return row;
    }
    private static void ApplyRowFailure(PhotoRow row, string? failure)
    {
        row.Edit.IsEnabled=failure==null;
        if(failure!=null){row.ErrorLabel.Text=failure;row.ErrorLabel.Visibility=Visibility.Visible;}
        else{row.ErrorLabel.Text="";row.ErrorLabel.Visibility=Visibility.Collapsed;}
    }
    private void RefreshButtons()
    {
        summary.Text=Loc.Format("已选择 {0} 张",editor.Collection.Selected.Count);
        var id=editor.CollectionSourceID;var count=id==null ? 0 : editor.Collection.SynchronizationTargets(id).Count;
        source.Text=id==null ? Loc.Text("先进入一张照片，将它作为同步来源。") :
            Loc.Format("来源：{0} · 目标 {1} 张",Path.GetFileName(editor.CollectionSourcePath),count);
        if(id!=null && count==0)source.Text+="\n"+Loc.Text("排除来源照片后没有可同步的目标。");
        sync.IsEnabled=!preparing && !editor.CollectionBusy && count>0;
        export.IsEnabled=!preparing && !editor.CollectionBusy && editor.Collection.Selected.Count>0;
        history.Visibility=editor.Collection.LastSynchronization==null ? Visibility.Collapsed : Visibility.Visible;
        task.Visibility=editor.CollectionHasExport ? Visibility.Visible : Visibility.Collapsed;
        rows.IsEnabled=selectionActions.IsEnabled=!preparing && !editor.CollectionBusy;
        history.IsEnabled=!preparing && !editor.CollectionBusy;
        task.IsEnabled=!preparing;
    }
}

internal sealed class CollectionExportDialog : Window
{
    private readonly MainWindow editor;
    private readonly HashSet<string> skipping=new(StringComparer.Ordinal);
    private readonly StackPanel rows=new();
    private readonly TextBlock message=AdjustmentDialogLayout.Text("");
    private readonly Button confirm;
    private readonly StackPanel configuration=new();
    private bool checking,closed;
    private int generation;
    private CollectionExportReview? review;
    // 测试缝：经生产入口记录冻结阶段（revalidate/copy）所在线程，不改变生产路径。
    internal Action<string>? freezeStage;
    private ExportFormat format=ExportFormat.Jpeg;
    private OutputSharpening outputSharpening=OutputSharpening.Off;
    private TiffCompression tiffCompression=TiffCompression.Deflate;
    private ExportColorSpace exportColorSpace=ExportColorSpace.Srgb;
    private int jpegQuality = ExportJpegQuality.Default;
    private bool includeLocation,includeSerialNumbers;
    private readonly ComboBox formats=new(){MinWidth=150};
    private readonly ComboBox sharpening=new(){MinWidth=130};
    private readonly ComboBox tiffCompressionBox=new(){MinWidth=140};
    private readonly ComboBox colorSpaceBox=new(){MinWidth=170};
    private readonly TextBlock tiffCompressionLabel=AdjustmentDialogLayout.Text(Loc.Text("TIFF 压缩"));
    private readonly TextBlock colorSpaceLabel=AdjustmentDialogLayout.Text(Loc.Text("色彩空间"));
    private readonly Slider jpegQualitySlider = new() { Minimum = ExportJpegQuality.Min, Maximum = ExportJpegQuality.Max, Value = ExportJpegQuality.Default, Width = 140, TickFrequency = 1, IsSnapToTickEnabled = true, IsMoveToPointEnabled = true };
    private readonly TextBlock jpegQualityLabel = AdjustmentDialogLayout.Text(Loc.Text("JPEG 质量"));
    private readonly TextBlock jpegQualityValueText = AdjustmentDialogLayout.Text(ExportJpegQuality.Default.ToString());
    private readonly List<(int Quality, Button Button)> jpegPresetButtons = [];
    private readonly StackPanel jpegQualityPanel = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly DockPanel jpegSizeEstimateRow = new() { Margin = new Thickness(0, 4, 0, 0) };
    private readonly TextBlock jpegSizeEstimateValue = AdjustmentDialogLayout.Text("—");
    private CancellationTokenSource? estimateCts;
    private readonly TextBox edge=new(){MinWidth=100};
    private readonly CheckBox includeLocationCheck=new(){Content=Loc.Text("包含位置信息 (GPS)"),IsChecked=false,Padding=new Thickness(6,0,0,0),Margin=new Thickness(0,6,18,0)};
    private readonly CheckBox includeSerialNumbersCheck=new(){Content=Loc.Text("包含相机与镜头序列号"),IsChecked=false,Padding=new Thickness(6,0,0,0),Margin=new Thickness(0,6,0,0)};
    private readonly TextBlock privacyHint=AdjustmentDialogLayout.Text(Loc.Text("默认移除 GPS 坐标以及机身、镜头序列号和所有者信息，以保护隐私。"));
    private readonly StackPanel privacyPanel=new(){Margin=new Thickness(0,8,0,6)};
    private StackPanel? tiffCompressionGroup;
    private StackPanel? colorSpaceGroup;
    private string? directory;
    internal ComboBox FormatsBox => formats;
    internal ComboBox SharpeningBox => sharpening;
    internal ComboBox TiffCompressionBox => tiffCompressionBox;
    internal ComboBox ColorSpaceBox => colorSpaceBox;
    internal TextBox EdgeBox => edge;
    internal CheckBox IncludeLocationCheckBox => includeLocationCheck;
    internal CheckBox IncludeSerialNumbersCheckBox => includeSerialNumbersCheck;
    internal string? DirectoryPath { get => directory; set => directory = value; }
    internal Task ConfirmAsync() => Confirm();
    internal CollectionExportDialog(Window owner,MainWindow editor)
    {
        this.editor=editor;var root=AdjustmentDialogLayout.Configure(this,owner,"逐张导出","collection.export-review");
        var header=configuration;root.Children.Add(header);
        header.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("将按每张照片已保存的调整导出。跳过只影响本次导出。")));
        var output=new WrapPanel();header.Children.Add(output);
        formats.ItemsSource=Enum.GetValues<ExportFormat>();formats.ItemTemplate=CreateEnumTitleTemplate();formats.SelectedItem=format;
        sharpening.ItemsSource=Enum.GetValues<OutputSharpening>();sharpening.ItemTemplate=CreateEnumTitleTemplate();sharpening.SelectedItem=outputSharpening;
        sharpening.IsEnabled=format!=ExportFormat.RenderedDng;
        sharpening.SelectionChanged+=(_,_)=>{
            outputSharpening=format==ExportFormat.RenderedDng ? OutputSharpening.Off : (OutputSharpening)(sharpening.SelectedItem ?? OutputSharpening.Off);
            Invalidate();
        };
        tiffCompressionBox.ItemsSource=Enum.GetValues<TiffCompression>();tiffCompressionBox.ItemTemplate=CreateEnumTitleTemplate();tiffCompressionBox.SelectedItem=tiffCompression;
        tiffCompressionBox.SelectionChanged+=(_,_)=>{
            tiffCompression=format.SupportsTiffCompression() ? (TiffCompression)(tiffCompressionBox.SelectedItem ?? TiffCompression.Deflate) : TiffCompression.Deflate;
            Invalidate();
        };
        colorSpaceBox.ItemsSource=Enum.GetValues<ExportColorSpace>();colorSpaceBox.ItemTemplate=CreateEnumTitleTemplate();colorSpaceBox.SelectedItem=exportColorSpace;
        colorSpaceBox.SelectionChanged+=(_,_)=>{
            exportColorSpace=format.SupportsExportColorSpace() ? (ExportColorSpace)(colorSpaceBox.SelectedItem ?? ExportColorSpace.Srgb) : ExportColorSpace.Srgb;
            Invalidate();
        };
        formats.SelectionChanged+=(_,_)=>{
            format=(ExportFormat)formats.SelectedItem;
            if(format==ExportFormat.RenderedDng){outputSharpening=OutputSharpening.Off;sharpening.SelectedItem=OutputSharpening.Off;}
            sharpening.IsEnabled=format!=ExportFormat.RenderedDng;
            if(!format.SupportsTiffCompression()){tiffCompression=TiffCompression.Deflate;tiffCompressionBox.SelectedItem=TiffCompression.Deflate;}
            if(!format.SupportsExportColorSpace()){exportColorSpace=ExportColorSpace.Srgb;colorSpaceBox.SelectedItem=ExportColorSpace.Srgb;}
            RefreshOutputOptionVisibility();
            Invalidate();
        };
        StackPanel OptionGroup(TextBlock? label, FrameworkElement control)
        {
            var group = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 14, 8) };
            if (label != null)
            {
                label.Margin = new Thickness(0, 0, 8, 0);
                label.VerticalAlignment = VerticalAlignment.Center;
                label.TextWrapping = TextWrapping.NoWrap;
                group.Children.Add(label);
            }
            control.VerticalAlignment = VerticalAlignment.Center;
            group.Children.Add(control);
            return group;
        }
        tiffCompressionGroup = OptionGroup(tiffCompressionLabel, tiffCompressionBox);
        colorSpaceGroup = OptionGroup(colorSpaceLabel, colorSpaceBox);
        output.Children.Add(OptionGroup(null, formats));
        output.Children.Add(OptionGroup(new TextBlock { Text = Loc.Text("输出锐化") }, sharpening));
        output.Children.Add(tiffCompressionGroup);
        output.Children.Add(colorSpaceGroup);
        output.Children.Add(OptionGroup(new TextBlock { Text = Loc.Text("导出长边像素（留空为原尺寸）") }, edge));
        var jpegHeader = new DockPanel { Margin = new Thickness(0, 0, 0, 4) };
        System.Windows.Documents.Typography.SetNumeralAlignment(jpegQualityValueText, FontNumeralAlignment.Tabular);
        jpegQualityValueText.FontWeight = FontWeights.SemiBold;
        DockPanel.SetDock(jpegQualityValueText, Dock.Right);
        jpegHeader.Children.Add(jpegQualityValueText);
        jpegHeader.Children.Add(jpegQualityLabel);
        jpegQualityPanel.Children.Add(jpegHeader);
        var jpegControls = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        AutomationProperties.SetAutomationId(jpegQualitySlider, "collection.jpeg-quality.slider");
        jpegQualitySlider.VerticalAlignment = VerticalAlignment.Center;
        jpegQualitySlider.Margin = new Thickness(0, 0, 10, 0);
        jpegQualitySlider.ValueChanged += (_, args) => SetCollectionJpegQuality((int)Math.Round(args.NewValue));
        jpegControls.Children.Add(jpegQualitySlider);
        foreach (var preset in ExportJpegQuality.Presets)
        {
            var btn = new Button { Content = preset.ToString(), MinWidth = 42, Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 0, 6, 0) };
            System.Windows.Documents.Typography.SetNumeralAlignment(btn, FontNumeralAlignment.Tabular);
            btn.Click += (_, _) => SetCollectionJpegQuality(preset);
            jpegPresetButtons.Add((preset, btn));
            jpegControls.Children.Add(btn);
        }
        jpegQualityPanel.Children.Add(jpegControls);
        System.Windows.Documents.Typography.SetNumeralAlignment(jpegSizeEstimateValue, FontNumeralAlignment.Tabular);
        jpegSizeEstimateValue.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        AutomationProperties.SetAutomationId(jpegSizeEstimateValue, "collection.jpeg-size-estimate");
        DockPanel.SetDock(jpegSizeEstimateValue, Dock.Right);
        jpegSizeEstimateRow.Children.Add(jpegSizeEstimateValue);
        var estLabel = AdjustmentDialogLayout.Text(Loc.Text("估算文件大小"));
        estLabel.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        jpegSizeEstimateRow.Children.Add(estLabel);
        jpegQualityPanel.Children.Add(jpegSizeEstimateRow);
        header.Children.Add(jpegQualityPanel);
        var privacyChecks=new WrapPanel();
        AutomationProperties.SetAutomationId(includeLocationCheck,"collection.include-location");
        AutomationProperties.SetAutomationId(includeSerialNumbersCheck,"collection.include-serial-numbers");
        includeLocationCheck.Checked+=(_,_)=>{includeLocation=true;Invalidate();};
        includeLocationCheck.Unchecked+=(_,_)=>{includeLocation=false;Invalidate();};
        includeSerialNumbersCheck.Checked+=(_,_)=>{includeSerialNumbers=true;Invalidate();};
        includeSerialNumbersCheck.Unchecked+=(_,_)=>{includeSerialNumbers=false;Invalidate();};
        privacyChecks.Children.Add(includeLocationCheck);
        privacyChecks.Children.Add(includeSerialNumbersCheck);
        privacyHint.FontSize=11;
        privacyHint.Margin=new Thickness(0,6,0,0);
        privacyHint.SetResourceReference(TextBlock.ForegroundProperty,"Muted");
        var privacyTitle=AdjustmentDialogLayout.Text(Loc.Text("元数据隐私"));
        privacyTitle.Margin=new Thickness(0,0,0,2);
        privacyPanel.Children.Add(privacyTitle);
        privacyPanel.Children.Add(privacyChecks);
        privacyPanel.Children.Add(privacyHint);
        header.Children.Add(privacyPanel);
        RefreshOutputOptionVisibility();
        edge.TextChanged+=(_,_)=>Invalidate();
        var destination=AdjustmentDialogLayout.Text(Loc.Text("请选择输出文件夹。"));header.Children.Add(destination);
        header.Children.Add(AdjustmentDialogLayout.Button("选择输出文件夹","collection.export-folder",()=>{
            var picker=new OpenFolderDialog();if(picker.ShowDialog(this)==true){directory=picker.FolderName;destination.Text=directory;Invalidate();}
        }));
        var scroll=new ScrollViewer{Content=rows,VerticalScrollBarVisibility=ScrollBarVisibility.Auto};Grid.SetRow(scroll,1);root.Children.Add(scroll);
        var footer=new StackPanel();Grid.SetRow(footer,2);root.Children.Add(footer);footer.Children.Add(message);
        AutomationProperties.SetAutomationId(message,"collection.export-count");
        var actions=new WrapPanel{HorizontalAlignment=HorizontalAlignment.Right};footer.Children.Add(actions);
        actions.Children.Add(AdjustmentDialogLayout.Button("取消","collection.export-cancel",Close));
        confirm=AdjustmentDialogLayout.Button("开始导出 {0} 张","collection.export-confirm",async()=>await Confirm());confirm.SetResourceReference(StyleProperty,"AccentButton");actions.Children.Add(confirm);
        Closed+=(_,_)=>{closed=true;CancelEstimate();CancelCheck();};
        Deactivated+=(_,_)=>{CancelEstimate();CancelCheck();};
        UpdateCollectionJpegQualityVisuals();
        RefreshRows();Invalidate();
    }
    private void SetCollectionJpegQuality(int next)
    {
        var clamped = ExportJpegQuality.Clamp(next);
        if (jpegQuality == clamped && (int)Math.Round(jpegQualitySlider.Value) == clamped)
        {
            UpdateCollectionJpegQualityVisuals();
            return;
        }
        jpegQuality = clamped;
        if ((int)Math.Round(jpegQualitySlider.Value) != clamped)
            jpegQualitySlider.Value = clamped;
        UpdateCollectionJpegQualityVisuals();
        Invalidate();
    }
    private void UpdateCollectionJpegQualityVisuals()
    {
        jpegQualityValueText.Text = jpegQuality.ToString();
        var accent = (SolidColorBrush)new BrushConverter().ConvertFromString("#F2CE48")!;
        var accentFill = new SolidColorBrush(Color.FromArgb(36, 242, 206, 72));
        foreach (var (preset, btn) in jpegPresetButtons)
        {
            if (preset == jpegQuality)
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
    private void CancelEstimate()
    {
        estimateCts?.Cancel();
        estimateCts?.Dispose();
        estimateCts = null;
    }
    private void ScheduleEstimate()
    {
        CancelEstimate();
        if (closed || !format.SupportsJpegSizeEstimation())
        {
            jpegSizeEstimateValue.Text = "—";
            return;
        }
        var count = editor.Collection.SelectedPhotos.Count(photo => !skipping.Contains(photo.ID));
        if (count == 0)
        {
            jpegSizeEstimateValue.Text = "—";
            return;
        }
        int? longEdge = null;
        if (!string.IsNullOrWhiteSpace(edge.Text))
        {
            longEdge = ExportSize.Parse(edge.Text);
            if (longEdge == null)
            {
                jpegSizeEstimateValue.Text = "—";
                return;
            }
        }
        var cts = new CancellationTokenSource();
        estimateCts = cts;
        var reqSkipping = skipping.ToArray();
        var reqFormat = format;
        var reqQuality = jpegQuality;
        var reqSpace = exportColorSpace;
        jpegSizeEstimateValue.Text = Loc.Text("估算中…");
        _ = RunCollectionEstimateAsync(reqSkipping, reqFormat, longEdge, reqQuality, reqSpace, cts.Token);
    }
    private async Task RunCollectionEstimateAsync(
        string[] reqSkipping, ExportFormat reqFormat, int? longEdge, int reqQuality, ExportColorSpace reqSpace, CancellationToken token)
    {
        try
        {
            await Task.Delay(80, token);
            var est = await Task.Run(() => editor.EstimateCollectionJpegSize(reqSkipping, reqFormat, longEdge, reqQuality, reqSpace, token), token);
            if (token.IsCancellationRequested || closed) return;
            await Dispatcher.InvokeAsync(() =>
            {
                if (token.IsCancellationRequested || closed) return;
                jpegSizeEstimateValue.Text = est != null ? ExportJpegQuality.FormatApproximateBatchBytes(est.EstimatedBytes) : "—";
            });
        }
        catch (OperationCanceledException) { }
        catch
        {
            if (!token.IsCancellationRequested && !closed)
                await Dispatcher.InvokeAsync(() => { if (!closed) jpegSizeEstimateValue.Text = "—"; });
        }
    }
    private void Invalidate()
    {
        review=null;
        if(confirm==null)return;
        var count=editor.Collection.SelectedPhotos.Count(photo=>!skipping.Contains(photo.ID));
        confirm.Content=Loc.Format("开始导出 {0} 张",count);confirm.IsEnabled=count>0 && !checking;
        message.Text=count==0 ? Loc.Text("没有可导出的照片，请取消跳过或重新选择。") : "";
        ScheduleEstimate();
    }
    private void RefreshRows()
    {
        rows.Children.Clear();editor.Collection.RefreshFailures();
        foreach(var photo in editor.Collection.SelectedPhotos) {
            var row=new StackPanel{Margin=new Thickness(0,10,0,14)};rows.Children.Add(row);
            row.Children.Add(AdjustmentDialogLayout.Text(Path.GetFileName(photo.Path)));
            var checkedRow=review?.Rows.FirstOrDefault(item=>item.Photo.ID==photo.ID);
            var draft=editor.CollectionDraftFailure(photo.ID);
            var error=checkedRow?.Error ?? editor.Collection.Failures.GetValueOrDefault(photo.ID) ?? draft;
            if(error!=null){var label=AdjustmentDialogLayout.Text(error);label.SetResourceReference(TextBlock.ForegroundProperty,"ErrorForeground");row.Children.Add(label);}
            var draftActions=new List<Button>();
            if(draft!=null) {
                var actions=new WrapPanel();row.Children.Add(actions);
                draftActions.Add(AdjustmentDialogLayout.Button("应用并保存草稿","collection.draft-apply",()=>Resolve(photo.ID,true)));
                draftActions.Add(AdjustmentDialogLayout.Button("放弃草稿","collection.draft-discard",()=>Resolve(photo.ID,false)));
                foreach(var button in draftActions){button.IsEnabled=!skipping.Contains(photo.ID);actions.Children.Add(button);}
            }
            var skip=new CheckBox{Content=Loc.Text("仅本次跳过"),IsChecked=skipping.Contains(photo.ID)};row.Children.Add(skip);
            skip.Checked+=(_,_)=>{skipping.Add(photo.ID);foreach(var button in draftActions)button.IsEnabled=false;Invalidate();};skip.Unchecked+=(_,_)=>{skipping.Remove(photo.ID);foreach(var button in draftActions)button.IsEnabled=true;Invalidate();};
            if(checkedRow?.Settings is {} settings)row.Children.Add(new Expander{Header=Loc.Text("最终已保存参数"),
                Content=AdjustmentDialogLayout.Text(BatchSettingsText.Describe(settings,checkedRow.LookName ?? Loc.Text("中性"),photo.Path))});
        }
    }
    private void Resolve(string id,bool apply)
    {
        var success=editor.ResolveCollectionDraft(id,apply);Invalidate();RefreshRows();
        if(!success)message.Text=editor.CollectionDraftFailure(id) ?? Loc.Text("草稿未保存，请重试。");
    }
    private void CancelCheck()
    {
        if(!checking)return;
        ++generation;checking=false;editor.CancelCollectionOperation();
        configuration.IsEnabled=rows.IsEnabled=true;Invalidate();
    }
    private async Task Confirm()
    {
        if(checking || closed)return;
        var request=++generation;
        try {
            var longEdge=string.IsNullOrWhiteSpace(edge.Text) ? (int?)null : ExportSize.Parse(edge.Text) ?? throw new ArgumentException(Loc.Text("请输入 1 到 65535 之间的整数。"));
            checking=true;confirm.IsEnabled=configuration.IsEnabled=rows.IsEnabled=false;
            message.Text=Loc.Text("正在检查照片…");
            var prepared=await editor.PrepareCollectionExportAsync(skipping,format,longEdge,directory ?? "",outputSharpening,tiffCompression,exportColorSpace,format!=ExportFormat.RenderedDng && includeLocation,format!=ExportFormat.RenderedDng && includeSerialNumbers,format.SupportsJpegQuality() ? jpegQuality : ExportJpegQuality.Default);
            if(closed || request!=generation)return;
            if(prepared==null){checking=false;Invalidate();return;}
            review=prepared;RefreshRows();
            if(review.Ready) {
                // 冻结等待期保持取消门禁：取消/关窗/失焦照常走 CancelCheck；journal 落盘与实时复核通过后、
                // 任务窗口激活前才解除门禁，避免 ShowBatch 的 Deactivated 把正常挂载误判为取消。
                await editor.FreezeCollectionExportAsync(review,autoStart:true,beforeShowBatch:()=>{++generation;checking=false;},observeStage:freezeStage);
                if(closed)return;
                DialogResult=true;return;
            }
            checking=false;
            message.Text=review.Rows.Count==0 ? Loc.Text("没有可导出的照片，请取消跳过或重新选择。") : Loc.Format("实际导出 {0} 张",review.Rows.Count);
        }catch(Exception error){if(!closed && request==generation){Invalidate();message.Text=AdjustmentTransferPresentation.Detail(error);}}
        finally{if(request==generation){checking=false;configuration.IsEnabled=rows.IsEnabled=true;confirm.IsEnabled=editor.Collection.SelectedPhotos.Any(photo=>!skipping.Contains(photo.ID));}}
    }
    private void RefreshOutputOptionVisibility()
    {
        var showCompression = format.SupportsTiffCompression();
        tiffCompressionLabel.Visibility = tiffCompressionBox.Visibility = showCompression ? Visibility.Visible : Visibility.Collapsed;
        if (tiffCompressionGroup != null) tiffCompressionGroup.Visibility = showCompression ? Visibility.Visible : Visibility.Collapsed;
        tiffCompressionBox.IsEnabled = showCompression;
        var showColorSpace = format.SupportsExportColorSpace();
        colorSpaceLabel.Visibility = colorSpaceBox.Visibility = showColorSpace ? Visibility.Visible : Visibility.Collapsed;
        if (colorSpaceGroup != null) colorSpaceGroup.Visibility = showColorSpace ? Visibility.Visible : Visibility.Collapsed;
        colorSpaceBox.IsEnabled = showColorSpace;
        var showJpegQuality = format.SupportsJpegQuality();
        jpegQualityPanel.Visibility = showJpegQuality ? Visibility.Visible : Visibility.Collapsed;
        jpegQualitySlider.IsEnabled = showJpegQuality;
        foreach (var (_, btn) in jpegPresetButtons) btn.IsEnabled = showJpegQuality;
        jpegSizeEstimateRow.Visibility = format.SupportsJpegSizeEstimation() ? Visibility.Visible : Visibility.Collapsed;
        var showPrivacy = format != ExportFormat.RenderedDng;
        privacyPanel.Visibility = showPrivacy ? Visibility.Visible : Visibility.Collapsed;
        includeLocationCheck.IsEnabled = includeSerialNumbersCheck.IsEnabled = showPrivacy;
    }
    private static DataTemplate CreateEnumTitleTemplate()
    {
        var factory = new FrameworkElementFactory(typeof(TextBlock));
        factory.SetBinding(TextBlock.TextProperty, new Binding { Converter = EnumTitleConverter.Instance });
        return new DataTemplate { VisualTree = factory };
    }
    private sealed class EnumTitleConverter : IValueConverter
    {
        internal static readonly EnumTitleConverter Instance = new();
        public object Convert(object? value, Type targetType, object? parameter, CultureInfo culture) => value switch
        {
            ExportFormat f => f.Title(),
            OutputSharpening s => s.Title(),
            TiffCompression t => t.Title(),
            ExportColorSpace c => c.Title(),
            _ => value?.ToString() ?? ""
        };
        public object ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) => Binding.DoNothing;
    }
}
