using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Automation;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using RawLab.Windows.Tests;

internal static class HDRWorkflowChecks
{
    private static void Ready(MainWindow window)=>WpfTestHost.PumpUntil(()=>window.ExportPng.IsEnabled);

    private static void WaitForHDRMode(MainWindow window, bool enabled) =>
        WpfTestHost.PumpUntil(() => window.ExportPng.IsEnabled &&
            window.Settings.IsHDREditing == enabled &&
            (window.CurrentResult?.HDR != null) == enabled);

    private static void ToggleHDRMode(MainWindow window, bool enabled)
    {
        window.HDREditMenu.IsChecked = enabled;
        window.HDREditMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
        WaitForHDRMode(window, enabled);
    }

    internal static void RunRendition(string repo, string fixture, Action<bool,string> check)
    {
        var root = Path.Combine(repo,"build","windows-hdr-rendition",Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var input = Path.Combine(root,"source.jpg");
        File.Copy(fixture,input);
        Loc.Initialize("en");
        var app = TestWindowState.CreateApplication();
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        var window = TestWindowState.CreateIsolatedWindow(root);
        Adjustments Settings() => window.Settings;
        HDRRenderedPair Frame() => window.CurrentResult!.HDR!;
        ParameterRow SelectRenditionTool(EditorAdjustmentTool tool)
        {
            check(!window.WorkspaceTools[tool].Button.IsVisible, "Single-parameter HDR rendition tool has no collapsible button: " + tool);
            window.UpdateLayout();
            var row = window.GetParameterRowForTests(tool);
            check(row.IsVisible && row.IsEnabled, "Inline HDR rendition row is directly visible: " + tool);
            return row;
        }
        void Edit(EditorAdjustmentTool tool, string value)
        {
            var row = SelectRenditionTool(tool);
            check(row.IsVisible && row.IsEnabled && row.Number.IsEnabled, "Visible inline rendition control accepts " + tool);
            row.Number.Text = value;
            check(row.Commit(), "Visible inline rendition control commits " + tool);
            Ready(window);
        }
        try {
            window.Show(); window.OpenFile(input); Ready(window);
            var original = Frame();
            var originalHDR = Settings().HDR!;
            var originalSDRExposure = Settings().Capture().Values[(int)Parameter.Exposure];
            check(window.HDRRenditionMenu.IsEnabled, "HDR rendition menu is enabled");
            window.HDRRenditionMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            window.UpdateLayout();
            Ready(window);
            check(window.OwnedWindows.Count == 0 &&
                  window.ExpandedGroup == EditorAdjustmentGroup.HdrRendition &&
                  window.CurrentToolForTests == EditorAdjustmentTool.HdrPeakLimit &&
                  window.ToolsScroller.IsVisible,
                "HDR rendition menu routes to the inline 7th inspector group instead of a modal dialog");
            var exposureRenditionRow = SelectRenditionTool(EditorAdjustmentTool.HdrSdrExposure);
            exposureRenditionRow.Number.Text = "-1.5";
            exposureRenditionRow.CancelInput();
            check(Settings().HDR == originalHDR, "Cancelling inline rendition edit preserves HDR settings");
            Edit(EditorAdjustmentTool.HdrSdrExposure, "-1.5");
            var baseEdited = Frame();
            check(Settings().HDR!.ProcessingVersion == 4 && Settings().HDR!.RenditionSettings.SdrExposureEV == -1.5 &&
                  baseEdited.HDR.RGB.SequenceEqual(original.HDR.RGB) && !baseEdited.SDR.RGB.SequenceEqual(original.SDR.RGB),
                "Editing the SDR base changes only its float plane");
            Edit(EditorAdjustmentTool.HdrPeakLimit, "0.3");
            var capped = Frame();
            Capture(window, Path.Combine(root, "hdr-rendition-inline.png"));
            var edited = Settings().HDR!;
            check(Math.Abs(edited.RenditionSettings.PeakLimitEV-.3) < 1e-9 &&
                  !capped.HDR.RGB.SequenceEqual(baseEdited.HDR.RGB) && capped.SDR.RGB.SequenceEqual(baseEdited.SDR.RGB),
                "Capping the HDR peak changes only the master");
            window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            check(Settings().HDR!.RenditionSettings.PeakLimitEV == 0 && Settings().HDR!.RenditionSettings.SdrExposureEV == -1.5,
                "Undo reverts only the last inline rendition parameter commit");
            window.RedoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            check(Settings().HDR == edited,"Redo restores the HDR peak edit");
            ToggleHDRMode(window, false);
            check(!window.HDRRenditionMenu.IsEnabled &&
                  window.ExpandedGroup != EditorAdjustmentGroup.HdrRendition &&
                  Settings()[Parameter.Exposure] == originalSDRExposure,
                "Ordinary SDR editing disables the 7th rendition group and retains its own exposure");
            ToggleHDRMode(window, true);
            window.OpenFile(input); Ready(window);
            check(Settings().HDR == edited,"Reopening restores both rendition controls");
            foreach (var format in new[] { ExportFormat.HdrJpeg, ExportFormat.SdrJpeg }) {
                var output = Path.Combine(root,format+".jpg");
                var task = window.ExportPhoto(format,output);
                WpfTestHost.PumpUntil(() => task.IsCompleted);
                task.GetAwaiter().GetResult(); Ready(window);
                var probe = HDRNative.Probe(output,out _);
                check(probe == (format == ExportFormat.HdrJpeg ? HDRProbeState.Supported : HDRProbeState.NotHDR),
                    "Rendition output reopens with the expected gain-map presence");
            }
        } finally { window.Close(); }
    }

    internal static void RunEffects(string repo, string fixture, Action<bool,string> check)
    {
        var root = Path.Combine(repo,"build","windows-hdr-effects",Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var input = Path.Combine(root,"source.jpg"); File.Copy(fixture,input);
        Loc.Initialize("en");
        var app = TestWindowState.CreateApplication();
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        var window = TestWindowState.CreateIsolatedWindow(root);
        const string lookName = "HDR Silver";
        var silverSource = Path.Combine(AppContext.BaseDirectory,"BundledLooks","HDR","HDR Silver.cube");
        var silverDigest = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(File.ReadAllBytes(silverSource))).ToLowerInvariant();
        var silverAsset = new HDRLookSettings(silverDigest,"HDR Silver",1).AssetPath(window.Paths.HdrLooksDirectory)!;
        var silverWasInstalled = File.Exists(silverAsset);
        Adjustments Settings() => window.Settings;
        HDRRenderedPair Frame() => window.CurrentResult!.HDR!;
        void Select(EditorAdjustmentTool tool)
        {
            var targetGroup = EditorAdjustmentRules.GroupFor(tool);
            if (window.ExpandedGroup != targetGroup)
            {
                var group = window.GroupButtons[targetGroup];
                check(group.IsVisible && group.IsEnabled, "HDR tool group is reachable: " + tool);
                WpfTestHost.Click(group);
                window.UpdateLayout();
            }
            if (InspectorExpansionRules.IsInlineSingleParameter(tool))
            {
                var row = window.GetParameterRowForTests(tool);
                check(row.IsVisible && row.IsEnabled, "HDR inline parameter row is directly visible: " + tool);
                return;
            }
            var button = window.Tools.Children.OfType<Button>().Single(item =>
                AutomationProperties.GetAutomationId(item) == tool.ToString());
            check(button.IsVisible && button.IsEnabled,"HDR tool button is reachable: "+tool);
            WpfTestHost.Click(button);
            window.UpdateLayout();
        }
        void Commit(ParameterRow row, string value)
        {
            check(row.IsVisible && row.IsEnabled && row.Number.IsEnabled,"Visible HDR parameter accepts input");
            row.Number.Text=value;
            check(row.Commit(),"HDR parameter commits "+value);
            Ready(window);
        }
        void Edit(PhotoEffectTool tool, PhotoEffectParameter parameter, string value)
        {
            Select(tool == PhotoEffectTool.Vignette ? EditorAdjustmentTool.Vignette : EditorAdjustmentTool.Grain);
            var row = window.PhotoEffectsEditor.Rows[parameter];
            Commit(row,value);
        }
        void EditLook(Action<Window, StackPanel, Button[]> edit)
        {
            Exception? error = null;
            window.Dispatcher.BeginInvoke(DispatcherPriority.ContextIdle, new Action(() => {
                try {
                    var dialog = window.OwnedWindows.OfType<Window>().Single(w => AutomationProperties.GetAutomationId(w) == "hdr.look");
                    var panel = (StackPanel)dialog.Content;
                    var buttons = panel.Children.OfType<WrapPanel>().SelectMany(row => row.Children.OfType<Button>()).ToArray();
                    edit(dialog, panel, buttons);
                    WpfTestHost.Click(buttons.Single(b => AutomationProperties.GetAutomationId(b) == "hdr.look.apply"));
                } catch (Exception failure) {
                    error = failure;
                    foreach (var child in window.OwnedWindows.OfType<Window>().ToArray()) child.Close();
                }
            }));
            check(window.HDRLookMenu.IsEnabled,"HDR LUT menu is enabled");
            window.HDRLookMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            if (error != null) throw error;
            Ready(window);
        }
        try {
            window.Show(); window.OpenFile(input); Ready(window);
            var original = Frame();
            var sdr = Settings().Effects;
            Edit(PhotoEffectTool.Vignette,PhotoEffectParameter.VignetteAmount,"-55");
            var dark = Frame();
            check(!dark.HDR.RGB.SequenceEqual(original.HDR.RGB) && !dark.SDR.RGB.SequenceEqual(original.SDR.RGB),
                "Vignette affects both renditions");
            Edit(PhotoEffectTool.Grain,PhotoEffectParameter.GrainAmount,"40");
            var edited = Settings().HDR!;
            check(edited.ProcessingVersion==5 && edited.EffectSettings.GrainAmount==40 && Settings().Effects==sdr &&
                  !Frame().HDR.RGB.SequenceEqual(dark.HDR.RGB), "Grain renders only in the active HDR edit");
            Capture(window,Path.Combine(root,"hdr-effects.png"));
            window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            check(Settings().HDR!.EffectSettings.GrainAmount==0 && Settings().HDR!.EffectSettings.VignetteAmount==-55,
                "Undo restores the last HDR effect without changing the vignette");
            window.RedoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            window.OpenFile(input); Ready(window);
            check(Settings().HDR==edited,"Reopening restores HDR vignette and grain");
            var previous = Settings().Capture();
            foreach (var (tool, amount) in new[] {
                (EditorAdjustmentTool.Clarity,"55"), (EditorAdjustmentTool.Dehaze,"-40"), (EditorAdjustmentTool.Sharpening,"125")
            }) {
                var before = Frame();
                Select(tool);
                Commit(window.GetParameterRowForTests(tool),amount);
                check(!Frame().HDR.RGB.SequenceEqual(before.HDR.RGB),"HDR detail changes the rendered master: "+tool);
            }
            var beforeDenoise = Frame();
            Select(EditorAdjustmentTool.Denoise);
            Commit((ParameterRow)window.DenoiseEditor.FindName("HDRAmount"),"65");
            var detail = Settings().HDR!;
            check(detail.ProcessingVersion==6 && detail.DetailSettings==new HDRDetailSettings(1.25,.55,-.4,.65) &&
                !Frame().HDR.RGB.SequenceEqual(beforeDenoise.HDR.RGB),"HDR denoise updates only its rendered HDR edit");
            Capture(window,Path.Combine(root,"hdr-detail.png"));
            window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            check(Settings().HDR!.DetailSettings.Denoise==0,"Undo reverts the HDR denoise strength");
            window.RedoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            window.OpenFile(input); Ready(window);
            var reopened = Settings().Capture();
            check(reopened.HDR==detail && reopened.Values.SequenceEqual(previous.Values) && reopened.Atmosphere==previous.Atmosphere &&
                reopened.Denoise==previous.Denoise,"Reopening restores all HDR detail and preserves the SDR settings");
            var output = Path.Combine(root,"hdr-effects.jpg");
            var task = window.ExportPhoto(ExportFormat.HdrJpeg,output);
            WpfTestHost.PumpUntil(() => task.IsCompleted);
            task.GetAwaiter().GetResult();
            check(HDRNative.Probe(output,out _) == HDRProbeState.Supported,"HDR effects and detail export with a readable gain map");
            var beforeLook = Frame();
            EditLook((dialog, panel, buttons) => {
                var silver = buttons.Single(b => AutomationProperties.GetAutomationId(b) == "hdr.look.silver");
                check(silver.IsVisible && silver.IsEnabled,"Bundled HDR look is reachable");
                WpfTestHost.Click(silver);
                WpfTestHost.PumpUntil(() => silver.IsEnabled);
                var row = panel.Children.OfType<ParameterRow>().Single();
                check(row.Number.IsEnabled && File.Exists(silverAsset),"Selecting HDR Silver installs the verified LUT");
                row.Number.Text="65";
                check(row.Commit(),"HDR LUT strength accepts 65 percent");
                Capture(dialog,Path.Combine(root,"hdr-look.png"));
            });
            var look = Settings().HDR!;
            check(look.ProcessingVersion==7 && look.LookSettings == new HDRLookSettings(silverDigest,lookName,.65) &&
                !Frame().HDR.RGB.SequenceEqual(beforeLook.HDR.RGB) && !Frame().SDR.RGB.SequenceEqual(beforeLook.SDR.RGB),
                "HDR Silver affects both renditions");
            window.OpenFile(input); Ready(window);
            check(Settings().HDR == look && window.ActiveFilm.Text == lookName,"Reopening restores the HDR look and strength");
            EditLook((_, _, buttons) => WpfTestHost.Click(buttons.Single(b => AutomationProperties.GetAutomationId(b) == "hdr.look.clear")));
            check(Settings().HDR!.LookSettings.IsDefault && Frame().HDR.RGB.SequenceEqual(beforeLook.HDR.RGB),"Clearing HDR LUT restores the ungraded master");
            window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            check(Settings().HDR == look,"Undo restores the HDR look");
            var graded = Path.Combine(root,"hdr-look.jpg");
            var export = window.ExportPhoto(ExportFormat.HdrJpeg,graded);
            WpfTestHost.PumpUntil(() => export.IsCompleted);
            export.GetAwaiter().GetResult();
            check(HDRNative.Probe(graded,out _) == HDRProbeState.Supported && !File.ReadAllBytes(output).SequenceEqual(File.ReadAllBytes(graded)),
                "HDR LUT survives gain-map JPEG export");
            EditLook((_, panel, buttons) => {
                var master = buttons.Single(b => AutomationProperties.GetAutomationId(b) == "hdr.look.silver-master");
                check(master.IsVisible && master.IsEnabled,"Bundled HDR Master recipe is reachable");
                WpfTestHost.Click(master);
                WpfTestHost.PumpUntil(() => master.IsEnabled);
                check(panel.Children.OfType<TextBlock>().Select(label => label.Text).SequenceEqual(new[] { "HDR Silver", "" }),
                    "Bundled HDR Master resolves its packaged LUT");
            });
            var masterEdit = Settings().HDR!;
            check(masterEdit.LookSettings.Sha256 == silverDigest && masterEdit.LookSettings.Strength == 1 &&
                masterEdit.ToneSettings.BlackPoint == -8 && Math.Abs(masterEdit.ToneSettings.CurveStrength - 14) < 1e-9 &&
                masterEdit.EffectSettings.GrainAmount == 14,
                "The bundled HDR Master applies its look, curve and grain in one edit");
            window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent)); Ready(window);
            check(Settings().HDR == look,"Undo reverts the entire HDR Master recipe");
        } finally {
            window.Close();
            if (!silverWasInstalled && File.Exists(silverAsset)) File.Delete(silverAsset);
        }
    }

    internal static void RunProRAWBatch(string repo, string fixture, Action<bool,string> check)
    {
        var root=Path.Combine(Path.GetFullPath(repo),"build","proraw-batch-workflow",Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        string Copy(string name) { var path=Path.Combine(root,name+".dng"); File.Copy(fixture,path); return path; }
        var source=Copy("source"); var low=Copy("sdr-target"); var high=Copy("hdr-target");
        var store=new EditStore(Path.Combine(root,"edits"));
        var hdr=new Adjustments(); hdr.SetHDRMode(true,true,cameraRaw:true,proRAW:true); hdr.Set(Parameter.Exposure,.75);
        var sdr=hdr.Clone(); sdr.SetHDRMode(false,true,cameraRaw:true,proRAW:true);
        sdr.Set(Parameter.Temperature,5200); sdr.Set(Parameter.Tint,9);
        var savedHDR=hdr.Clone(); savedHDR.Set(Parameter.Exposure,-.5);
        store.Save(low,sdr.Capture(),null); store.Save(high,savedHDR.Capture(),"builtin:missing-dormant-look.cube");
        var sdrRecord=store.ReadState(low); var hdrRecord=store.ReadState(high);

        var selection=new BatchSelectionSession(); selection.Add([high,low]);
        var collectionJournal=new BatchJournal(Path.Combine(root,"collection-journal"));
        var exporter=new BatchSelectionExport(store,collectionJournal,_=>null);
        var review=exporter.Prepare(selection,[],ExportFormat.HdrJpeg,512,root,_=>null);
        check(review.Rows[0].Error==null && review.Rows[1].Error!=null,"Collection admits HDR ProRAW and rejects the SDR target for HDR JPEG");
        selection.Select(selection.Photos[1].ID,false);
        review=exporter.Prepare(selection,[],ExportFormat.HdrJpeg,512,root,_=>null);
        var collection=exporter.Freeze(selection,review,_=>null);
        check(collection.Items.Single().Frozen?.Settings.ProRAWDecodeVersion==HDRNative.ProRAWDecodeVersion,
            "Collection freeze retains the saved ProRAW HDR settings");

        var journal=new BatchJournal(Path.Combine(root,"uniform-journal"));
        var preparation=new BatchHDRPreparation(store,_=>null);
        BatchJob Job(Adjustments settings) {
            var job=BatchJob.Create(source,settings.Capture(),null,"HDR");
            job.SourceIsProRAW=true; job.OutputDirectory=root; job.Format=ExportFormat.SdrJpeg; job.LongEdge=512;
            return job;
        }
        var tinted=hdr.Clone(); tinted.Set(Parameter.Tint,10);
        var rejected=Job(tinted); rejected.Items=[BatchItem.Create(low) with {Selected=true}];
        try { preparation.Freeze(rejected,journal,CancellationToken.None); check(false,"Non-neutral HDR WB reached an SDR target"); }
        catch(AdjustmentTransferException error) { check(error.Detail=="hdr.relative_white_balance" && journal.Load()==null,
            "Non-neutral HDR WB rejects the SDR target before creating a frozen job"); }

        var legacy=Job(hdr); legacy.Started=true;
        var removed=Copy("already-exported");
        var previousOutput=Path.Combine(root,"previous.jpg");
        File.WriteAllText(previousOutput,"completed output");
        var completed=BatchItem.Create(removed) with { Selected=true,Status=BatchStatus.Succeeded,
            Output=previousOutput,CompletedIdentity=OriginalIdentity.Read(previousOutput) };
        legacy.Items=[completed,BatchItem.Create(low) with {Selected=true}];
        var legacyJournal=new BatchJournal(Path.Combine(root,"legacy-journal"));
        legacyJournal.Save(legacy);
        File.Delete(removed);
        var migrated=preparation.Freeze(legacyJournal.Load()!,legacyJournal,CancellationToken.None);
        check(migrated.Items[0].Id==completed.Id && migrated.Items[0].Status==BatchStatus.Succeeded &&
            migrated.Items[0].Output==completed.Output && migrated.Items[1].Frozen?.Settings.HDR?.Mode==HDRMode.Sdr,
            "Recovering a legacy job does not reopen successful inputs and freezes the remaining SDR target");

        var app=TestWindowState.CreateApplication();
        var paths=TestWindowState.CreateIsolatedPaths(root);
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        var pending=Copy("missing-pending");
        store.Save(pending,sdr.Capture(),null);
        legacy.Items.Insert(1,BatchItem.Create(pending) with { Selected=true });
        legacyJournal.Save(legacy);
        var parked=pending+".parked";
        File.Move(pending,parked);
        void Run(BatchExportWindow batch) {
            var run=batch.StartExecution();
            WpfTestHost.PumpUntil(()=>run.IsCompleted);
            run.GetAwaiter().GetResult();
        }
        BatchExportWindow OpenLegacy() {
            var batch=new BatchExportWindow(legacyJournal.Load()!,legacyJournal,_=>new RenderEngine(0,appPaths:paths),hdrPreparation:preparation);
            batch.Show();
            return batch;
        }
        var legacyWindow=OpenLegacy();
        try {
            Run(legacyWindow);
            var first=legacyJournal.Load()!;
            var invalid=first.Items.Single(item=>item.Input==pending);
            check(first.SucceededCount==2 && invalid.Status==BatchStatus.Failed && invalid.Selected && invalid.Error!=null &&
                first.Items[0].Id==completed.Id && first.Items[0].Output==completed.Output && first.Error==null,
                "Legacy resume reports a missing unfinished target by row and exports the remaining photo: "+first.Error);
            var savedOutput=first.Items.Single(item=>item.Input==low).Output;
            legacyWindow.Close();
            File.Move(parked,pending);
            legacyWindow=OpenLegacy();
            Run(legacyWindow);
            var retried=legacyJournal.Load()!;
            check(retried.SucceededCount==3 && retried.Items.Single(item=>item.Input==low).Output==savedOutput &&
                retried.Items.Single(item=>item.Input==pending).Frozen?.Settings.HDR?.Mode==HDRMode.Sdr &&
                File.ReadAllText(previousOutput)=="completed output",
                "Legacy retry freezes the restored target in its saved SDR mode and preserves prior outputs: "+retried.Error);
        } finally {legacyWindow.Close();}

        var formatJob=Job(hdr); formatJob.Format=ExportFormat.HdrJpeg;
        var formatJournal=new BatchJournal(Path.Combine(root,"format-journal"));
        var broken=Path.Combine(root,"broken.jpg"); File.WriteAllText(broken,"not a photo");
        var missingLook=Copy("sdr-with-missing-look");
        store.Save(missingLook,sdr.Capture(),"builtin:missing-look.cube");
        var formatWindow=new BatchExportWindow(formatJob,formatJournal,_=>new RenderEngine(0,appPaths:paths),hdrPreparation:preparation);
        try {
            formatWindow.Show();
            var adding=formatWindow.AddInputs([low,high,broken,missingLook]);
            WpfTestHost.PumpUntil(()=>adding.IsCompleted); adding.GetAwaiter().GetResult();
            if (formatWindow.Job.Items.Count!=4)
                throw new InvalidOperationException("Format preflight did not retain all four inputs: "+formatWindow.Job.Error);
            BatchItem Item(string path)=>formatWindow.Job.Items.Single(item=>item.Input==path);
            check(!Item(low).CanSelect && Item(high).Selected && !Item(broken).CanSelect && !Item(missingLook).CanSelect,
                "HDR JPEG admits the HDR photo and rejects SDR, unreadable inputs and missing looks");
            var sdrId=Item(low).Id; var brokenError=Item(broken).ValidationError; var lookError=Item(missingLook).ValidationError;
            ((RadioButton)formatWindow.FindName("SdrJpeg")).IsChecked=true;
            WpfTestHost.PumpUntil(()=>!formatWindow.Busy);
            check(formatWindow.Job.Format==ExportFormat.SdrJpeg && Item(low).Id==sdrId && Item(low).CanSelect &&
                Item(high).Selected && Item(broken).ValidationError==brokenError && Item(missingLook).ValidationError==lookError,
                "Switching to SDR JPEG restores the same SDR row and preserves file and decode errors");
            var targets=(ListBox)formatWindow.FindName("Targets");
            var sdrRow=targets.Items.Cast<BatchRow>().Single(row=>row.Input==low);
            sdrRow.Selected=true;
            check(Item(low).Selected,"The restored SDR row can be checked in the batch list");
            ((RadioButton)formatWindow.FindName("HdrJpeg")).IsChecked=true;
            WpfTestHost.PumpUntil(()=>!formatWindow.Busy);
            check(!Item(low).CanSelect && Item(high).Selected && Item(broken).ValidationError==brokenError,
                "Switching back recomputes HDR compatibility and preserves the decode error");
            var oldDraft=formatWindow.Job.Copy();
            oldDraft.Items=oldDraft.Items.Select(item=>item with { HDRJpegIncompatible=null }).ToList();
            formatWindow.Close();
            formatJournal.Save(oldDraft);
            formatWindow=new BatchExportWindow(formatJournal.Load()!,formatJournal,_=>new RenderEngine(0,appPaths:paths),hdrPreparation:preparation);
            formatWindow.Show();
            ((RadioButton)formatWindow.FindName("SdrJpeg")).IsChecked=true;
            WpfTestHost.PumpUntil(()=>!formatWindow.Busy);
            check(Item(low).CanSelect && Item(broken).ValidationError==brokenError && Item(missingLook).ValidationError==lookError,
                "An older draft revalidates missing compatibility data when the format changes");
        } finally {formatWindow.Close();}

        var window=new BatchExportWindow(Job(hdr),journal,_=>new RenderEngine(0,appPaths:paths),hdrPreparation:preparation);
        try {
            window.Show();
            var adding=window.AddInputs([low,high]); WpfTestHost.PumpUntil(()=>adding.IsCompleted); adding.GetAwaiter().GetResult();
            check(window.Job.SelectedCount==2,"Unified ProRAW preflight accepts both saved target modes");
            var run=window.StartExecution(); WpfTestHost.PumpUntil(()=>run.IsCompleted); run.GetAwaiter().GetResult();
            var saved=journal.Load()!;
            check(saved.Mode==BatchJob.PerTargetFrozen && saved.SucceededCount==2,"Unified ProRAW exports both frozen targets: "+saved.Error);
            var lowSettings=saved.SnapshotFor(saved.Items.Single(item=>item.Input==low)).Settings.Restore();
            var highSettings=saved.SnapshotFor(saved.Items.Single(item=>item.Input==high)).Settings.Restore();
            check(!lowSettings.IsHDREditing && lowSettings[Parameter.Exposure]==.75 && lowSettings[Parameter.Temperature]==5200 &&
                lowSettings[Parameter.Tint]==9 && lowSettings.HDR==sdr.HDR,"Frozen SDR preserves mode, camera WB and dormant HDR settings");
            check(highSettings.IsHDREditing && highSettings[Parameter.Exposure]==.75,"Frozen HDR target keeps HDR mode");
            check(store.ReadState(low).SameAs(sdrRecord) && store.ReadState(high).SameAs(hdrRecord),"Batch leaves both edit records unchanged");
            store.Save(low,new Adjustments().Capture(),null);
            var resumed=journal.Load()!;
            check(resumed.SnapshotFor(resumed.Items.Single(item=>item.Input==low)).Settings.SameAs(lowSettings.Capture()),
                "Reloading the batch does not read later target edits");
            var collectionWindow=new BatchExportWindow(collection,collectionJournal,_=>new RenderEngine(0,appPaths:paths));
            try {
                collectionWindow.Show();
                var export=collectionWindow.StartExecution(); WpfTestHost.PumpUntil(()=>export.IsCompleted); export.GetAwaiter().GetResult();
                var published=collectionJournal.Load()!.Items.Single();
                check(published.Status==BatchStatus.Succeeded && published.Output!=null &&
                    PhotoInput.ProbeHDR(published.Output,out _)==HDRProbeState.Supported,
                    "Per-photo ProRAW collection publishes the HDR gain-map JPEG");
            } finally {collectionWindow.Close();}
        } finally {window.Close();}
    }

    internal static void RunCameraRaw(string repo, string fixture, Action<bool, string> check)
    {
        var root = Path.Combine(Path.GetFullPath(repo), "build", "camera-raw-hdr-workflow", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var source = Path.Combine(root, Path.GetFileName(fixture));
        File.Copy(fixture, source);
        string SourceHash()
        {
            using var stream = File.OpenRead(source);
            return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(stream));
        }
        var originalHash = SourceHash();
        Loc.Initialize("en");
        SessionCancellationAfterDisplayReset(root, source, check);
        var app = TestWindowState.CreateApplication();
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        MainWindow? window = null;
        void Open()
        {
            window = TestWindowState.CreateIsolatedWindow(root, lookLibraryDirectory: Path.Combine(root, "looks"), editDirectory: Path.Combine(root, "edits"));
            window.Show();
            window.OpenFile(source);
            Ready(window);
        }
        Adjustments Settings() => window!.Settings;
        RenderedImage Frame() => window!.CurrentResult!;
        void Toggle(bool enabled)
        {
            check(window!.HDREditMenu.IsEnabled, "Camera RAW offers the HDR edit switch");
            window.HDREditMenu.IsChecked = enabled;
            window.HDREditMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            WpfTestHost.PumpUntil(() => window.ExportPng.IsEnabled && Settings().IsHDREditing == enabled &&
                (Frame().HDR != null) == enabled);
            check(window.HDREditMenu.IsChecked == enabled, "HDR menu matches the rendered edit mode");
        }
        void EditExposure(double value)
        {
            var tools = window!.WorkspaceTools;
            tools[EditorAdjustmentTool.Exposure].Button.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            window!.OrdinaryParameter.Number.Text = value.ToString(System.Globalization.CultureInfo.InvariantCulture);
            check(window.OrdinaryParameter.Commit(), "Exposure commits through the visible adjustment");
            Ready(window);
            check(Settings()[Parameter.Exposure] == value, "Active mode receives the exposure edit");
        }
        void EditFbdd(int level)
        {
            var before = Frame().HDR!;
            Exception? error = null;
            window!.Dispatcher.BeginInvoke(DispatcherPriority.ContextIdle,new Action(() => {
                try {
                    var dialog = window.OwnedWindows.OfType<Window>().Single(w => AutomationProperties.GetAutomationId(w) == "hdr.camera");
                    var panel = (StackPanel)dialog.Content;
                    var fbdd = panel.Children.OfType<ComboBox>().Single(combo => AutomationProperties.GetAutomationId(combo) == "hdr.camera.fbdd");
                    check(fbdd.IsVisible && fbdd.IsEnabled,"Camera RAW FBDD control is reachable");
                    fbdd.SelectedIndex=level;
                    if (level == 2) Capture(dialog,Path.Combine(root,"camera-hdr-fbdd.png"));
                    WpfTestHost.Click(panel.Children.OfType<WrapPanel>().Single().Children.OfType<Button>().Single(
                        button => AutomationProperties.GetAutomationId(button) == "hdr.camera.apply"));
                } catch (Exception failure) {
                    error=failure;
                    foreach (var child in window.OwnedWindows.OfType<Window>().ToArray()) child.Close();
                }
            }));
            check(window.HDRCameraMenu.IsEnabled,"HDR RAW menu is available for Bayer");
            window.HDRCameraMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            if (error != null) throw error;
            WpfTestHost.PumpUntil(() => Settings().HDR?.CameraSettings.FbddLevel == level && Frame().HDR != before);
            Ready(window);
            check(Settings().HDR!.RecordVersion==8 && (level != 2 || !Frame().HDR!.HDR.RGB.SequenceEqual(before.HDR.RGB)),
                "HDR FBDD changes the decoded result and saves a camera development record");
        }
        void TransferFbdd()
        {
            T Control<T>(Window dialog,string id) where T:DependencyObject => WpfTestHost.Descendants<T>(dialog)
                .Single(item => AutomationProperties.GetAutomationId(item) == id);
            Exception? failure = null;
            window!.Dispatcher.BeginInvoke(DispatcherPriority.ContextIdle,new Action(() => {
                var dialog = window.OwnedWindows.OfType<Window>().FirstOrDefault(w => AutomationProperties.GetAutomationId(w) == "adjustment.copy");
                try {
                    if (dialog == null) throw new InvalidOperationException("Missing camera copy dialog");
                    Control<ComboBox>(dialog,"adjustment.copy.scope").SelectedIndex = 3;
                    dialog.UpdateLayout();
                    WpfTestHost.Click(Control<Button>(dialog,"adjustment.copy.clear"));
                    Control<CheckBox>(dialog,"adjustment.field.hdr.camera_development").IsChecked = true;
                    var copy = Control<Button>(dialog,"adjustment.copy.confirm");
                    check(copy.IsEnabled,"Camera HDR scope captures only HDR RAW");
                    WpfTestHost.Click(copy);
                } catch (Exception error) { failure=error; dialog?.Close(); }
            }));
            window.CopyAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            if (failure != null) throw failure;
            EditFbdd(1);
            var finished = false;
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(50) };
            timer.Tick += (_,_) => {
                var dialog = window.OwnedWindows.OfType<Window>().FirstOrDefault(w => AutomationProperties.GetAutomationId(w) == "adjustment.results");
                if (dialog == null) return;
                timer.Stop();
                try {
                    var apply = Control<Button>(dialog,"adjustment.results.apply");
                    check(apply.IsEnabled,"Bayer target passes camera paste native preflight");
                    WpfTestHost.Click(apply);
                    WpfTestHost.Click(Control<Button>(dialog,"adjustment.results.close"));
                    finished = true;
                } catch (Exception error) { failure=error; dialog.Close(); }
            };
            try {
                timer.Start();
                window.PasteAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                WpfTestHost.PumpUntil(() => finished || failure != null);
            } finally { timer.Stop(); }
            if (failure != null) throw failure;
            Ready(window);
            check(Settings().HDR?.CameraSettings.FbddLevel == 2 && Settings()[Parameter.Exposure] == 1.25,
                "Pasting HDR RAW restores the saved FBDD without changing other settings");
        }
        void Export(ExportFormat format, string output)
        {
            var task = window!.ExportPhoto(format, output);
            WpfTestHost.PumpUntil(() => task.IsCompleted);
            task.GetAwaiter().GetResult();
            check(File.Exists(output) && new FileInfo(output).Length > 100,
                $"Editor exports {format}: {window.Status.Text}");
        }
        try
        {
            Open();
            Capture(window!, Path.Combine(root, "camera-raw-sdr-editor.png"));
            check(!Settings().IsHDREditing && Frame().HDR == null, "Fresh camera RAW opens in SDR");
            EditExposure(.5);
            Toggle(true);
            if (System.Diagnostics.Process.GetCurrentProcess().SessionId == 0)
                check(!window!.ResultHDRSurface.Available, "HDR editing remains usable with the SDR canvas in Windows session 0");
            check(Settings()[Parameter.Exposure] == 0, "First HDR edit starts with independent exposure");
            EditExposure(1.25);
            var bayer = Settings().ProRAWDecodeVersion == null;
            if (bayer) { EditFbdd(2); TransferFbdd(); }
            Toggle(false);
            check(Settings()[Parameter.Exposure] == .5, "Switching to SDR restores the SDR exposure");
            Toggle(true);
            check(Settings()[Parameter.Exposure] == 1.25, "Switching back to HDR restores the HDR exposure");

            var closed = false;
            window!.Closed += (_, _) => closed = true;
            window.Close();
            WpfTestHost.PumpUntil(() => closed);
            Open();
            check(window.HDREditMenu.IsChecked && Settings().IsHDREditing && Frame().HDR != null &&
                Settings()[Parameter.Exposure] == 1.25, "Reopened editor restores the last mode and HDR exposure");
            if (bayer) check(Settings().HDR!.CameraSettings.FbddLevel == 2,"Reopening restores the saved HDR FBDD setting");
            Toggle(false);
            check(Settings()[Parameter.Exposure] == .5, "Reopened editor also restores the independent SDR exposure");
            Toggle(true);
            Capture(window!, Path.Combine(root, "camera-raw-hdr-editor.png"));

            var menu = window.ExportButton.ContextMenu!;
            menu.PlacementTarget = window.ExportButton;
            menu.IsOpen = true;
            WpfTestHost.PumpUntil(() => window.ExportHdrJpeg.IsVisible && window.ExportSdrJpeg.IsVisible);
            check(window.ExportHdrJpeg.IsEnabled && window.ExportSdrJpeg.IsEnabled,
                "Both JPEG exports are available in the HDR editor");
            menu.IsOpen = false;
            var frame = Frame();
            var hdr = Path.Combine(root, "hdr.jpg");
            var sdr = Path.Combine(root, "sdr.jpg");
            Export(ExportFormat.HdrJpeg, hdr);
            Ready(window);
            Export(ExportFormat.SdrJpeg, sdr);
            var sdrOptIn = Path.Combine(root, "sdr-optin.jpg");
            window.ExportIncludeLocation = true;
            window.ExportIncludeSerialNumbers = true;
            Export(ExportFormat.SdrJpeg, sdrOptIn);
            window.ExportIncludeLocation = false;
            window.ExportIncludeSerialNumbers = false;
            check(HDRNative.Probe(hdr, out var info) == HDRProbeState.Supported &&
                info!.Width == frame.NativeWidth && info.Height == frame.NativeHeight,
                "HDR JPEG contains a gain map and retains full rendered dimensions");
            check(HDRNative.Probe(sdr, out _) == HDRProbeState.NotHDR, "SDR JPEG has no HDR gain map");
            using (var stream = File.OpenRead(sdr))
            {
                var jpeg = new JpegBitmapDecoder(stream, BitmapCreateOptions.DelayCreation, BitmapCacheOption.None).Frames[0];
                check(jpeg.PixelWidth == frame.NativeWidth && jpeg.PixelHeight == frame.NativeHeight,
                    $"SDR JPEG decodes at full size ({jpeg.PixelWidth} × {jpeg.PixelHeight})");
            }
            check(SourceHash() == originalHash, "Camera RAW source remains byte-for-byte unchanged");
            if (Settings().ProRAWDecodeVersion == null) VerifyCameraRawBatch(root,source,Settings(),check);
        }
        catch
        {
            Console.Error.WriteLine($"Camera RAW HDR editor status: {window?.Status.Text}");
            throw;
        }
        finally
        {
            window?.Close();
        }
    }

    private static void VerifyCameraRawBatch(string root, string source, Adjustments hdr, Action<bool,string> check)
    {
        var extension = Path.GetExtension(source);
        var high = Path.Combine(root,"batch-hdr"+extension); File.Copy(source,high);
        var low = Path.Combine(root,"batch-sdr"+extension); File.Copy(source,low);
        var store = new EditStore(Path.Combine(root,"batch-edits"));
        var saved = hdr.Clone(); saved.Set(Parameter.Exposure,-.5);
        saved.HDR = saved.HDR!.WithRendition(new() { SdrExposureEV=-.75 });
        store.Save(high,saved.Capture(),null);
        var before = store.ReadState(high);
        var job = BatchJob.Create(source,hdr.Capture(),null,"HDR");
        job.SourceSupportsCameraHDR=true; job.OutputDirectory=root; job.Format=ExportFormat.SdrJpeg; job.LongEdge=64;
        var journal = new BatchJournal(Path.Combine(root,"camera-uniform"));
        var preparation = new BatchHDRPreparation(store,_ => null);
        var paths = TestWindowState.CreateIsolatedPaths(root);
        var batch = new BatchExportWindow(job,journal,_ => new RenderEngine(0,appPaths:paths),hdrPreparation:preparation);
        try {
            batch.Show();
            var adding=batch.AddInputs([high,low]); WpfTestHost.PumpUntil(()=>adding.IsCompleted); adding.GetAwaiter().GetResult();
            check(batch.Job.SelectedCount==2,"Camera RAW batch admits saved HDR and fresh SDR targets");
            var run=batch.StartExecution(); WpfTestHost.PumpUntil(()=>run.IsCompleted); run.GetAwaiter().GetResult();
            var completed=journal.Load()!;
            check(completed.Mode==BatchJob.PerTargetFrozen && completed.SucceededCount==2 &&
                  completed.Items[0].Frozen!.Settings.HDR?.Mode==HDRMode.Hdr &&
                  completed.Items[1].Frozen!.Settings.HDR?.Mode!=HDRMode.Hdr,"Unified camera RAW batch exports both frozen modes");
            check(store.ReadState(high).SameAs(before) && store.ReadState(low).Edit==null,
                "Uniform output keeps saved target records");
        } finally { batch.Close(); }
        var selection = new BatchSelectionSession(); selection.Add([high,low]);
        var collection = new BatchSelectionExport(store,new BatchJournal(Path.Combine(root,"camera-collection")),_=>null);
        var reviewed = collection.Prepare(selection,[],ExportFormat.HdrJpeg,64,root,_=>null);
        check(!reviewed.Ready && reviewed.Rows[0].Error==null && reviewed.Rows[1].Error!=null,
            "HDR JPEG collection preflight identifies the camera RAW still in SDR mode");
        var frozen = collection.Freeze(selection,collection.Prepare(selection,[],ExportFormat.SdrJpeg,64,root,_=>null),_=>null);
        check(frozen.HasCameraHDRSource && frozen.Items[0].Frozen!.Settings.HDR==saved.HDR &&
              frozen.Items[1].Frozen!.Settings.HDR?.Mode!=HDRMode.Hdr,"Collection freezes each RAW photo's own settings");
    }

    private static void SessionCancellationAfterDisplayReset(string root, string source, Action<bool, string> check)
    {
        static void WriteRaster(string path, byte value)
        {
            var pixels = Enumerable.Repeat(new byte[] { value, (byte)(value + 7), (byte)(value + 13) }, 16 * 16)
                .SelectMany(pixel => pixel).ToArray();
            var bitmap = BitmapSource.Create(16, 16, 96, 96, PixelFormats.Rgb24, null, pixels, 16 * 3);
            var encoder = new PngBitmapEncoder(); encoder.Frames.Add(BitmapFrame.Create(bitmap));
            using var output = File.Create(path); encoder.Save(output);
        }

        var first = Path.Combine(root, "cancel-reset-first.png");
        var second = Path.Combine(root, "cancel-reset-second.png");
        WriteRaster(first, 32); WriteRaster(second, 64);
        using var engine = new RenderEngine(0, appPaths: TestWindowState.CreateIsolatedPaths(root));
        using var cancellation = new CancellationTokenSource();
        engine.SetCancellation(cancellation.Token);
        engine.Render(first, new(), null, 32, statistics: false, clipping: false);
        engine.Render(second, new(), null, 32, statistics: false, clipping: false);
        check(PhotoInput.ProbeCameraRaw(source,out var info) == HDRProbeState.Supported && info != null,
            "Camera RAW fixture passes native HDR probing");
        var settings = new Adjustments();
        settings.SetHDRMode(true, sourceIsHDR: true, cameraRaw: true, proRAW: info!.IsProRAW);
        cancellation.Cancel();
        var cancelled = false;
        try { engine.Render(source, settings, null, 32, statistics: false, clipping: false); }
        catch (OperationCanceledException) { cancelled = true; }
        check(cancelled, "Cancellation remains bound after raster session replacement before camera HDR decode");
    }

    internal static void Run(string repo,string fixture,Action<bool,string> check)
    {
        var root=Path.Combine(Path.GetFullPath(repo),"build","hdr-workflow",Guid.NewGuid().ToString("N"));Directory.CreateDirectory(root);
        var source=Path.Combine(root,"phone"+Path.GetExtension(fixture));File.Copy(fixture,source);
        var hash=System.Security.Cryptography.SHA256.HashData(File.ReadAllBytes(source));
        Loc.Initialize("en");
        var app=TestWindowState.CreateApplication();SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        var window=TestWindowState.CreateIsolatedWindow(root,lookLibraryDirectory:Path.Combine(root,"looks"));
        try {
            window.Show();window.OpenFile(source);Ready(window);
            var exportMenu=window.ExportButton.ContextMenu!;
            exportMenu.PlacementTarget=window.ExportButton;exportMenu.IsOpen=true;
            WpfTestHost.PumpUntil(()=>window.ExportSdrJpeg.IsVisible);
            check(Equals(window.ExportSdrJpeg.Header,"Save SDR JPEG") && ExportFormat.SdrJpeg.Title()=="Save SDR JPEG",
                "Visible SDR JPEG export action and file filter use the English catalog");
            Capture(exportMenu,Path.Combine(root,"sdr-export-menu.png"));exportMenu.IsOpen=false;
            var settings=window.Settings;
            check(settings.IsHDREditing,"Fresh HDR phone photo opens with HDR editing enabled");
            check(window.AutoExposureButton.IsEnabled && window.MenuAutoExposure.IsEnabled,"HDR editing enables automatic exposure");
            window.MenuCompareSwipe.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));Ready(window);
            check(window.ReferenceCurrentForTests,
                "HDR comparison publishes a current neutral reference");
            window.MenuCompareOff.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));Ready(window);
            check(window.CapturePresetAdjustments(AdjustmentScope.All).Source.HdrProcessingVersion==1,
                "Fresh import can capture HDR preset before the first edit");
            var scopeEditor=new AdjustmentScopeEditor("hdr-test",true);
            var fields=scopeEditor.Fields;
            check(fields.ContainsKey(AdjustmentField.HdrTemperature) && fields.ContainsKey(AdjustmentField.HdrTint) &&
                !fields.ContainsKey(AdjustmentField.Temperature) && scopeEditor.SelectedScope.Fields!.SetEquals(AdjustmentFields.HDRCommon),
                "HDR scope offers relative WB and initializes only supported fields");
            var summaryDialog = new AdjustmentScopeDialog(window, source, _ => null, hdr:true,
                preview:window.PreviewAdjustmentPayload,lookName:window.AdjustmentSummaryLookName);
            summaryDialog.Show(); summaryDialog.UpdateLayout();
            T Summary<T>(string id) where T:DependencyObject => WpfTestHost.Descendants(summaryDialog).OfType<T>()
                .Single(value=>AutomationProperties.GetAutomationId(value)==id);
            check(Summary<TextBlock>("adjustment.copy.summary.count").Text.Contains("7"),
                "Native HDR default summary contains seven shared adjustments");
            Summary<Expander>("adjustment.copy.summary.group.color").IsExpanded=true; summaryDialog.UpdateLayout();
            check(Summary<TextBlock>("adjustment.copy.summary.value.hdr.relative_temperature").Text.Contains(Loc.Text("相对白平衡")),
                "Native HDR temperature summary states relative white balance");
            Capture(summaryDialog,Path.Combine(root,"hdr-summary.png"));
            Summary<ComboBox>("adjustment.copy.scope").SelectedIndex=1; summaryDialog.UpdateLayout();
            check(Summary<TextBlock>("adjustment.copy.summary.count").Text.Contains("17"),
                "Native HDR all summary includes geometry and no unsupported fields");
            Summary<ComboBox>("adjustment.copy.scope").SelectedIndex=2; summaryDialog.UpdateLayout();
            check(!Summary<Button>("adjustment.copy.confirm").IsEnabled &&
                Summary<TextBlock>("adjustment.copy.summary.empty").Text==Loc.Text("尚无已修改的调整。"),
                "Native neutral HDR modified scope is empty and cannot be copied");
            summaryDialog.Close();
            var beforeAutoExposure=window.Settings;
            var previousExposure=beforeAutoExposure[Parameter.Exposure];
            var dormantExposure=beforeAutoExposure.Capture().Values[(int)Parameter.Exposure];
            using (var hdrMeter=new RenderEngine(appPaths:window.Paths)) {
                var expected=hdrMeter.AutoExposure(source,beforeAutoExposure);
                check(expected!=previousExposure,"HDR workflow fixture produces an exposure correction");
                window.AutoExposureButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                WpfTestHost.PumpUntil(()=>!window.AutoExposing);Ready(window);
                var afterAutoExposure=window.Settings;
                check(afterAutoExposure[Parameter.Exposure]==expected &&
                    afterAutoExposure.Capture().Values[(int)Parameter.Exposure]==dormantExposure,
                    "Automatic exposure commits the HDR value without changing the dormant SDR value");
                window.MenuAutoExposure.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                WpfTestHost.PumpUntil(()=>!window.AutoExposing);Ready(window);
                window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));Ready(window);
                check(window.Settings[Parameter.Exposure]==previousExposure,
                    "One undo restores the HDR exposure after repeated automatic metering");
                window.RedoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));Ready(window);
                check(window.Settings[Parameter.Exposure]==expected,
                    "Redo restores the HDR automatic exposure");
                window.OpenFile(source);Ready(window);
                var reopened=window.Settings;
                check(reopened[Parameter.Exposure]==expected &&
                    reopened.Capture().Values[(int)Parameter.Exposure]==dormantExposure,
                    "Reopening preserves HDR automatic exposure and the dormant SDR value");
                var destination=Path.Combine(root,"hdr-auto-exposure.jpg");
                var export=window.ExportPhoto(ExportFormat.HdrJpeg,destination);
                WpfTestHost.PumpUntil(()=>export.IsCompleted);
                export.GetAwaiter().GetResult();
                check(File.Exists(destination) && HDRNative.Probe(destination,out _)==HDRProbeState.Supported,
                    "The reopened automatic exposure exports a readable HDR JPEG");
            }
            var tools=window.WorkspaceTools;
            foreach(var (tool,parameter,value) in new[] {
                (EditorAdjustmentTool.Exposure,Parameter.Exposure,.5),
                (EditorAdjustmentTool.Highlights,Parameter.Highlights,-20d),
                (EditorAdjustmentTool.Shadows,Parameter.Shadows,30d),
                (EditorAdjustmentTool.Contrast,Parameter.Contrast,25d),
                (EditorAdjustmentTool.Saturation,Parameter.Saturation,-10d)}) {
                var groupBtn = window.GroupButtons[EditorAdjustmentRules.GroupFor(tool)];
                if (window.ExpandedGroup != EditorAdjustmentRules.GroupFor(tool)) WpfTestHost.Click(groupBtn);
                window.UpdateLayout();
                var row = window.GetParameterRowForTests(tool);
                check(row.IsVisible && row.IsEnabled,"HDR inline row is enabled: "+tool);
                row.Number.Text=value.ToString(System.Globalization.CultureInfo.InvariantCulture);
                check(row.Commit(),"HDR parameter commits through the visible editor: "+tool);Ready(window);
                check(Math.Abs(window.Settings[parameter]-ParameterSpec.All[(int)parameter].ToCanonical(value))<1e-9,"HDR record receives the edited value: "+tool);
            }
            foreach (var (tool, parameter, value) in new[] {
                (EditorAdjustmentTool.BlackPoint, ToneControlParameter.BlackPoint, -25d),
                (EditorAdjustmentTool.WhitePoint, ToneControlParameter.WhitePoint, 50d)
            }) {
                var groupBtn = window.GroupButtons[EditorAdjustmentRules.GroupFor(tool)];
                if (window.ExpandedGroup != EditorAdjustmentRules.GroupFor(tool)) WpfTestHost.Click(groupBtn);
                window.UpdateLayout();
                var row = window.GetParameterRowForTests(tool);
                check(row.IsVisible && row.IsEnabled, "HDR inline tone row is enabled: " + tool);
                row.Number.Text = value.ToString(System.Globalization.CultureInfo.InvariantCulture);
                check(row.Commit(), "HDR tone commits through the visible editor: " + tool); Ready(window);
                var active = window.Settings;
                check(active.EditingToneValue(parameter) == value && active.ToneControls[parameter] == 0 &&
                    active.HDR!.ProcessingVersion == 2, "HDR tone changes the active record: " + tool);
            }
            tools[EditorAdjustmentTool.WhiteBalance].Button.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            foreach(var (field,row,value) in new[]{("temperature",window.WhiteBalanceEditor.TemperatureRow,7300d),("tint",window.WhiteBalanceEditor.TintRow,12d)}) {
                check(row.IsEnabled,"HDR relative WB row is enabled: "+field);
                row.Number.Text=value.ToString(System.Globalization.CultureInfo.InvariantCulture);
                check(row.Commit(),"HDR relative WB commits: "+field);Ready(window);
            }
            var edited=window.Settings;
            check(edited.HDR!.Temperature==7300 && edited.HDR.Tint==12,"Both HDR relative WB values reach the active record");
            tools[EditorAdjustmentTool.Exposure].Button.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            var rendered=window.CurrentResult!;
            check(rendered.HDR!=null && rendered.HDR.Statistics.Bins.Sum(x=>(long)x)==rendered.Image.PixelWidth*rendered.Image.PixelHeight,
                "HDR histogram counts floating-point luminance pixels");
            window.HDRFalseColorMenu.IsChecked=true;window.HDRFalseColorMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            WpfTestHost.PumpUntil(()=>window.HdrFalseColorCache.Count>0);
            Capture(window,Path.Combine(root,"hdr-false-color.png"));
            window.HDRFalseColorMenu.IsChecked=false;window.HDRFalseColorMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            ToggleHDRMode(window, false);
            check(!window.Settings.IsHDREditing && window.CurrentResult!.HDR==null,
                "HDR toggle produces the ordinary SDR editing frame");
            check(window.AutoExposureButton.IsEnabled && window.MenuAutoExposure.IsEnabled,"SDR editing restores automatic exposure controls");
            var lut=Path.Combine(root,"unknown.cube");File.WriteAllText(lut,"LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
            var draft=LUTCompatibility.Inspect(lut)!;
            using var previewWorker=new LUTPreviewWorker(lut,source);
            var preview=previewWorker.Render(null);
            check(Math.Max(preview.Width,preview.Height)<=512 && preview.Pixels.Length>0,
                "HDR source in SDR editing provides a bounded LUT wizard baseline");
            var dialog=new LUTCompatibilityDialog(window,lut,draft,source,[]);dialog.Show();
            WpfTestHost.PumpUntil(()=>dialog.Thumbnails.Values.Any(value=>value.Button.IsEnabled));
            var candidate=dialog.Thumbnails.Values.First(value=>value.Button.IsEnabled);
            candidate.Button.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            check(dialog.ConfirmButton.IsEnabled,"LUT wizard displays candidates and accepts a compatible SDR configuration");
            dialog.UpdateLayout();
            Capture(dialog,Path.Combine(root,"sdr-lut-wizard.png"));dialog.Close();
            ToggleHDRMode(window, true);
            check(window.Settings.IsHDREditing && window.CurrentResult!.HDR!=null,
                "Returning to HDR invalidates the SDR frame cache");
            Capture(window,Path.Combine(root,"hdr-editor.png"));

            CheckCollectionPreflight(root,source,check);
            HDRNative.Probe(source,out var sourceInfo);
            HDRSourceCache.Clear();
            using(var one=HDRSourceCache.Acquire(source,sourceInfo!,false,128))
            using(var two=HDRSourceCache.Acquire(source,sourceInfo!,false,64)) {
                check(ReferenceEquals(one.Owner,two.Owner) && HDRSourceCache.CachedBytes is >0 and <=128UL*1024*1024,
                    "Source cache shares one process budget across leases");
                HDRSourceCache.Clear();one.Dispose();
                check(HDRSourceCache.CachedBytes==0 && two.Owner.Pair.Hdr.Data!=IntPtr.Zero,
                    "Eviction preserves a concurrently active source lease");
            }
            using var engine=new RenderEngine(0,appPaths:window.Paths);
            var neutral=new Adjustments { HDR=new HDRSettings() };
            var sdr=neutral.Clone();sdr.SetHDRMode(false,true);
            var first=engine.RenderPreview(source,sdr,null,128,false,true,false);
            var next=engine.RenderPreview(source,neutral,null,128,false,true,false);
            check(first.Result.HDR==null && next.Result.HDR!=null && next.Neutral.HDR!=null,"Result and neutral caches include HDR mode");
            var native=engine.RenderPreview(source,neutral,null,0,false,true,false);
            check(ReferenceEquals(next,engine.RenderPreview(source,neutral,null,128,false,true,false)) &&
                ReferenceEquals(native,engine.RenderPreview(source,neutral,null,2000,false,true,false)),
                "HDR viewport sizes reuse completed frames and both requests for the 2000px limit share one frame");
            var adjusted=neutral.Clone();adjusted.Set(Parameter.Exposure,.5);
            var adjustedFrame=engine.RenderPreview(source,adjusted,null,2000,false,true,false);
            check(ReferenceEquals(native.Neutral,adjustedFrame.Neutral) && !ReferenceEquals(native.Result,adjustedFrame.Result),
                "HDR color edits reuse the matching neutral frame but regenerate the adjusted pixels");
            var meter=engine.AutoExposure(source,sdr);check(double.IsFinite(meter),"SDR HDR-source auto exposure completes on bounded input");
            engine.SetGpuMode(2);
            var forceRejected=false;
            try { engine.AutoExposure(source,neutral); }
            catch(HDRSourceException error) when(error.Reason==HDRNative.ReasonUnsupportedGpu) { forceRejected=true; }
            check(forceRejected,"HDR auto exposure respects GPU Force");
            engine.SetGpuMode(0);
            neutral.Geometry=new GeometrySettings { QuarterTurns=1,CropWidth=.75 };
            var geometry=engine.RenderPreview(source,neutral,null,128,false,false,false).Result;
            check(geometry.NativeWidth==geometry.HDR!.OutputNativeWidth && geometry.NativeHeight==geometry.HDR.OutputNativeHeight,
                "HDR geometry publishes the actual output dimensions to the viewport");
            foreach(var format in new[]{ExportFormat.HdrJpeg,ExportFormat.Jpeg,ExportFormat.Png,ExportFormat.RenderedDng}) {
                var output=Path.Combine(root,"export-"+format+"."+format.Suffix());
                engine.Render(source,neutral,null,128,output:output,longEdge:128,formatOverride:format,
                    outputSharpening:format == ExportFormat.RenderedDng ? OutputSharpening.Off : OutputSharpening.Standard);
                check(new FileInfo(output).Length>100,"Final output exists: "+format);
                if(format==ExportFormat.HdrJpeg)check(HDRNative.Probe(output,out var info)==HDRProbeState.Supported && Math.Max(info!.Width,info.Height)==Math.Min(128,Math.Max(geometry.NativeWidth,geometry.NativeHeight)),
                    "Final resized HDR JPEG retains its gain map and output dimensions");
                if(format==ExportFormat.Png)check(File.ReadAllBytes(output)[24]==16,"Explicit SDR PNG retains 16-bit channel depth");
            }
            var sdrOff = Path.Combine(root,"export-hdr-as-sdr-off.png");
            var sdrHigh = Path.Combine(root,"export-hdr-as-sdr-high.png");
            var sdrDng = Path.Combine(root,"export-hdr-as-sdr.dng");
            engine.Render(source,sdr,null,128,output:sdrOff,longEdge:128,formatOverride:ExportFormat.Png,outputSharpening:OutputSharpening.Off);
            engine.Render(source,sdr,null,128,output:sdrHigh,longEdge:128,formatOverride:ExportFormat.Png,outputSharpening:OutputSharpening.High);
            engine.Render(source,sdr,null,128,output:sdrDng,longEdge:128,formatOverride:ExportFormat.RenderedDng,outputSharpening:OutputSharpening.High);
            check(new FileInfo(sdrOff).Length>100 && new FileInfo(sdrHigh).Length>100 && new FileInfo(sdrDng).Length>100 &&
                  !File.ReadAllBytes(sdrOff).SequenceEqual(File.ReadAllBytes(sdrHigh)),
                "HDR-as-SDR export applies OutputSharpening for PNG and completes for RenderedDng");
            var v9State = System.Text.Json.Nodes.JsonNode.Parse(
                neutral.HDR!.ToCanonicalEditStateJson(outputSharpening: OutputSharpening.High))!.AsObject();
            var v9ParametricState = System.Text.Json.Nodes.JsonNode.Parse(
                neutral.HDR!.WithTone(neutral.HDR.ToneSettings with
                {
                    Curve = new ToneCurveSettings(ToneCurveMode.Custom, [new(0, 0), new(1, 1)],
                        parametric: new ToneCurveParametric(Shadows: 15))
                }).ToCanonicalEditStateJson(outputSharpening: OutputSharpening.High))!.AsObject();
            check(v9State["schema_version"]!.GetValue<int>() == 16 &&
                  v9State["processing"]!["version"]!.GetValue<int>() == 9 &&
                  v9State["output"]!["output_sharpening"]!.GetValue<string>() == "high" &&
                  v9State["edits"]!["tone"]!["curve"]!["parametric"] == null &&
                  v9ParametricState["edits"]!["tone"]!["curve"]!["parametric"]!["shadows"]!.GetValue<double>() == 15 &&
                  Math.Abs(v9ParametricState["edits"]!["tone"]!["curve"]!["parametric"]!["split_shadow"]!.GetValue<double>() - 0.25) < 1e-6 &&
                  Math.Abs(v9ParametricState["edits"]!["tone"]!["curve"]!["parametric"]!["split_midtone"]!.GetValue<double>() - 0.50) < 1e-6 &&
                  Math.Abs(v9ParametricState["edits"]!["tone"]!["curve"]!["parametric"]!["split_highlight"]!.GetValue<double>() - 0.75) < 1e-6,
                "HDR canonical JSON populates output_sharpening, processing v9, default omission, and parametric splits");
            var created=File.GetCreationTimeUtc(source);var modified=File.GetLastWriteTimeUtc(source);
            var originalBytes=File.ReadAllBytes(source);var invalidBytes=originalBytes.ToArray();invalidBytes[0]^=0xff;
            try {
                File.WriteAllBytes(source,invalidBytes);File.SetCreationTimeUtc(source,created);File.SetLastWriteTimeUtc(source,modified);
                var rejected=false;
                try {engine.RenderPreview(source,neutral,null,128,false,false,false);}catch(HDRSourceException){rejected=true;}
                check(rejected,"Fresh source fingerprint prevents a stale cached frame when file stamps are preserved");
            } finally {File.WriteAllBytes(source,originalBytes);File.SetCreationTimeUtc(source,created);File.SetLastWriteTimeUtc(source,modified);}
            check(hash.SequenceEqual(System.Security.Cryptography.SHA256.HashData(File.ReadAllBytes(source))),"Original phone photo remains unchanged");
            Console.WriteLine("HDR screenshots and outputs: "+root);
        } finally {window.Close();}
    }
    private static void CheckCollectionPreflight(string root,string source,Action<bool,string> check)
    {
        var other=Path.Combine(root,"sdr-mode"+Path.GetExtension(source));File.Copy(source,other);
        var store=new EditStore(Path.Combine(root,"preflight-edits"));store.Save(other,new Adjustments().Capture(),null);
        var selection=new BatchSelectionSession();selection.Add([source,other]);
        var journal=new BatchJournal(Path.Combine(root,"preflight-journal"));
        var exporter=new BatchSelectionExport(store,journal,_=>null);
        var review=exporter.Prepare(selection,[],ExportFormat.HdrJpeg,128,root,_=>null);
        check(!review.Ready && review.Rows.Count==2 && review.Rows.Count(row=>row.Error!=null)==1,
            "Mixed HDR/SDR-mode collection rejects HDR JPEG during preflight");
        var rejected=false;try {exporter.Freeze(selection,review,_=>null);}catch(InvalidOperationException){rejected=true;}
        check(rejected && journal.Load()==null,"Rejected collection does not freeze or partially publish outputs");
    }

    internal static void RunInlineLookAndProcessing(string repo, string fixture, Action<bool, string> check)
    {
        var root = Path.Combine(Path.GetFullPath(repo), "build", "windows-hdr-inline", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var source = Path.Combine(root, "source" + Path.GetExtension(fixture));
        var other = Path.Combine(root, "other" + Path.GetExtension(fixture));
        File.Copy(fixture, source);
        File.Copy(fixture, other);
        var silverSource = Path.Combine(AppContext.BaseDirectory, "BundledLooks", "HDR", "HDR Silver.cube");
        var silverDigest = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(File.ReadAllBytes(silverSource))).ToLowerInvariant();
        Loc.Initialize("en");
        var app = TestWindowState.CreateApplication();
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        var window = TestWindowState.CreateIsolatedWindow(root);
        Adjustments Settings() => window.Settings;
        HDRRenderedPair Frame() => window.CurrentResult!.HDR!;
        void ClickLookGroup()
        {
            var group = window.GroupButtons[EditorAdjustmentGroup.Looks];
            check(group.IsVisible && group.IsEnabled, "HDR Looks group button is reachable");
            WpfTestHost.Click(group);
            window.UpdateLayout();
        }
        void PumpDispatcherIdle() => window.Dispatcher.Invoke(() => { }, DispatcherPriority.ApplicationIdle);
        try
        {
            window.Show();
            WpfTestHost.ArrangeLayout(window, new Size(1024, 720));
            window.OpenFile(source);
            Ready(window);
            window.RefreshWorkspaceForTests();
            check(window.ToolbarOverflowButton.Visibility == Visibility.Visible &&
                  window.ToolbarOverflowButton.IsEnabled &&
                  window.OverflowClippingMenu.IsEnabled &&
                  window.OverflowInfoMenu.IsEnabled &&
                  window.ClippingButton.Visibility == Visibility.Collapsed &&
                  window.InfoButton.Visibility == Visibility.Collapsed,
                "Compact toolbar (1024px) enables overflow actions when a photo is loaded");
            window.OverflowClippingMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            window.UpdateLayout();
            check(window.OverflowClippingMenu.IsChecked &&
                  Equals(window.ToolbarOverflowButton.Tag, "selected"),
                "Overflow clipping toggle updates menu check state and compact button selection highlight");
            window.OverflowClippingMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            window.UpdateLayout();
            check(!window.OverflowClippingMenu.IsChecked &&
                  window.ToolbarOverflowButton.Tag == null,
                "Toggling overflow clipping off clears compact overflow highlight");
            WpfTestHost.ArrangeLayout(window, new Size(1440, 820));
            window.RefreshWorkspaceForTests();
            check(window.ClippingButton.Visibility == Visibility.Visible &&
                  window.InfoButton.Visibility == Visibility.Visible &&
                  window.ToolbarOverflowButton.Visibility == Visibility.Collapsed,
                "Wide toolbar (1440px) reveals inline clipping and info controls with a loaded photo");

            window.OpenFile(source);
            Ready(window);

            ClickLookGroup();
            check(window.HdrLookPanel.Visibility == Visibility.Visible &&
                  window.QuickPresetSurface.Visibility == Visibility.Visible &&
                  window.HdrLookImportButton.IsEnabled &&
                  window.HdrLookSilverButton.IsEnabled &&
                  window.HdrLookSilverMasterButton.IsEnabled &&
                  !window.HdrLookClearButton.IsEnabled &&
                  !window.HdrLookStrengthRow.IsEnabled &&
                  window.HdrLookNotice.Visibility == Visibility.Collapsed,
                "Inline HDR Looks panel appears inside inspector with default controls enabled");

            var beforeLook = Frame();
            WpfTestHost.Click(window.HdrLookSilverButton);
            WpfTestHost.PumpUntil(() => window.HdrLookClearButton.IsEnabled);
            Ready(window);
            check(Settings().HDR!.LookSettings == new HDRLookSettings(silverDigest, "HDR Silver", 1) &&
                  window.HdrLookName.Text == "HDR Silver" &&
                  window.HdrLookStrengthRow.IsEnabled &&
                  !Frame().HDR.RGB.SequenceEqual(beforeLook.HDR.RGB) &&
                  !Frame().SDR.RGB.SequenceEqual(beforeLook.SDR.RGB),
                "Inline HDR Silver applies look and updates both renditions");

            var fullStrengthFrame = Frame();
            window.HdrLookStrengthRow.Number.Text = "65";
            check(window.HdrLookStrengthRow.Commit(), "Inline HDR look strength slider commits 65%");
            Ready(window);
            check(Math.Abs(Settings().HDR!.LookSettings.Strength - 0.65) < 1e-9 &&
                  !Frame().HDR.RGB.SequenceEqual(fullStrengthFrame.HDR.RGB),
                "Inline HDR look strength adjustment updates settings and rendered HDR frame");

            WpfTestHost.Click(window.HdrLookClearButton);
            Ready(window);
            check(Settings().HDR!.LookSettings.IsDefault &&
                  !window.HdrLookClearButton.IsEnabled &&
                  !window.HdrLookStrengthRow.IsEnabled &&
                  Frame().HDR.RGB.SequenceEqual(beforeLook.HDR.RGB),
                "Inline Neutral button clears HDR look back to baseline");

            WpfTestHost.Click(window.HdrLookSilverMasterButton);
            WpfTestHost.PumpUntil(() => window.HdrLookClearButton.IsEnabled);
            Ready(window);
            var master = Settings().HDR!;
            check(master.LookSettings.Sha256 == silverDigest &&
                  master.ToneSettings.BlackPoint == -8 &&
                  Math.Abs(master.ToneSettings.CurveStrength - 14) < 1e-9 &&
                  master.EffectSettings.GrainAmount == 14,
                "Inline HDR Silver Master applies look, curve, and grain in one edit");

            window.UndoAdjustmentMenu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
            Ready(window);
            check(Settings().HDR!.LookSettings.IsDefault, "Undo reverts inline HDR Silver Master");

            var customCube = Path.Combine(root, "custom-inline.cube");
            File.Copy(silverSource, customCube);
            var validImport = window.ImportInlineHDRLookForTestsAsync(customCube);
            WpfTestHost.PumpUntil(() => validImport.IsCompleted);
            validImport.GetAwaiter().GetResult();
            Ready(window);
            check(Settings().HDR!.LookSettings.Sha256 == silverDigest &&
                  Settings().HDR!.LookSettings.Name == "custom-inline" &&
                  window.HdrLookName.Text == "custom-inline" &&
                  window.HdrLookNotice.Visibility == Visibility.Collapsed,
                "Inline HDR cube import stores and applies custom look without error notice");

            WpfTestHost.Click(window.HdrLookClearButton);
            Ready(window);

            var badCube = Path.Combine(root, "invalid-inline.cube");
            File.WriteAllText(badCube, "not a valid 3d lut\n");
            var invalidImport = window.ImportInlineHDRLookForTestsAsync(badCube);
            WpfTestHost.PumpUntil(() => invalidImport.IsCompleted);
            invalidImport.GetAwaiter().GetResult();
            check(window.HdrLookNotice.Visibility == Visibility.Visible &&
                  window.HdrLookNotice.Text == Loc.Text("无法读取外观文件。") &&
                  window.HdrLookSilverButton.IsEnabled &&
                  Settings().HDR!.LookSettings.IsDefault,
                "Invalid inline HDR cube shows localized inline error without mutating active HDR look");

            var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            window.InlineHdrLookPrepared = () => { entered.TrySetResult(); return release.Task; };
            WpfTestHost.Click(window.HdrLookSilverButton);
            WpfTestHost.PumpUntil(() => entered.Task.IsCompleted);
            check(!window.HdrLookSilverButton.IsEnabled && !window.HdrLookImportButton.IsEnabled,
                "Loading state disables inline HDR look buttons while look import runs");

            window.OpenFile(other);
            Ready(window);
            check(window.HdrLookSilverButton.IsEnabled &&
                  window.HdrLookNotice.Visibility == Visibility.Collapsed &&
                  Settings().HDR!.LookSettings.IsDefault,
                "Switching photos mid-load resets inline look loading flag and error notice immediately");

            release.TrySetResult();
            PumpDispatcherIdle();
            window.InlineHdrLookPrepared = null;
            check(Settings().HDR!.LookSettings.IsDefault && window.HdrLookSilverButton.IsEnabled,
                "Completing stale inline look load after photo switch does not mutate the new photo");

            window.OpenFile(source);
            Ready(window);
            check(Settings().HDR!.LookSettings.IsDefault,
                "Stale inline look load was discarded without mutating the original photo");

            check(window.HdrProcessingPanel.Visibility == Visibility.Visible &&
                  window.SdrProcessingPanel.Visibility == Visibility.Collapsed &&
                  window.ProcessingHdrMonitoringPanel.Visibility == Visibility.Visible &&
                  window.ProcessingHdrEditCheck.IsChecked == true &&
                  window.ProcessingHdrAutoRadio.IsChecked == true &&
                  window.ProcessingHdrSdrRadio.IsChecked == false &&
                  window.ProcessingHdrFalseColorCheck.IsChecked == false,
                "Processing popup displays synced HDR editing and monitoring controls");

            window.ProcessingHdrSdrRadio.IsChecked = true;
            WpfTestHost.Click(window.ProcessingHdrSdrRadio);
            check(window.HDRSdrPreviewMenu.IsChecked && !window.HDRPreviewMenu.IsChecked,
                "Processing popup SDR compatibility radio syncs with menu state");

            window.ProcessingHdrAutoRadio.IsChecked = true;
            WpfTestHost.Click(window.ProcessingHdrAutoRadio);
            check(window.HDRPreviewMenu.IsChecked && !window.HDRSdrPreviewMenu.IsChecked,
                "Processing popup Auto HDR radio restores automatic HDR preview state");

            window.ProcessingHdrFalseColorCheck.IsChecked = true;
            WpfTestHost.Click(window.ProcessingHdrFalseColorCheck);
            check(window.HDRFalseColorMenu.IsChecked, "Processing popup HDR false color checkbox syncs to menu");
            window.ProcessingHdrFalseColorCheck.IsChecked = false;
            WpfTestHost.Click(window.ProcessingHdrFalseColorCheck);
            check(!window.HDRFalseColorMenu.IsChecked, "Disabling false color in processing popup syncs back");

            ClickLookGroup();
            check(window.HdrLookPanel.Visibility == Visibility.Visible,
                "Looks group opens inline HDR look panel before toggling HDR editing off");
            window.ProcessingHdrEditCheck.IsChecked = false;
            WpfTestHost.Click(window.ProcessingHdrEditCheck);
            WaitForHDRMode(window, false);
            check(!Settings().IsHDREditing &&
                  window.SdrProcessingPanel.Visibility == Visibility.Visible &&
                  window.ProcessingHdrMonitoringPanel.Visibility == Visibility.Collapsed &&
                  window.HdrLookPanel.Visibility == Visibility.Collapsed,
                "Turning off HDR edit in processing popup reveals SDR controls and collapses inline HDR look panel");

            window.ProcessingHdrEditCheck.IsChecked = true;
            WpfTestHost.Click(window.ProcessingHdrEditCheck);
            WaitForHDRMode(window, true);
            check(Settings().IsHDREditing &&
                  window.SdrProcessingPanel.Visibility == Visibility.Collapsed &&
                  window.ProcessingHdrMonitoringPanel.Visibility == Visibility.Visible,
                "Turning HDR edit back on in processing popup restores HDR monitoring controls");
        }
        finally
        {
            window.InlineHdrLookPrepared = null;
            window.Close();
        }
    }
    private static void Capture(FrameworkElement element,string path)
    {
        element.UpdateLayout();
        var bitmap=new RenderTargetBitmap((int)Math.Ceiling(element.ActualWidth),(int)Math.Ceiling(element.ActualHeight),96,96,PixelFormats.Pbgra32);
        bitmap.Render(element);var encoder=new PngBitmapEncoder();encoder.Frames.Add(BitmapFrame.Create(bitmap));
        using var file=File.Create(path);encoder.Save(file);
    }
}
