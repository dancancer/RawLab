using RawLab.Windows;
using System.Runtime.InteropServices;

static class BatchSelectionChecks
{
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool CreateHardLink(string link, string existing, IntPtr unused);
    static void Check(bool condition,string message) { if(!condition)throw new Exception(message); }
    static void Rejected(Action action,string message) { try { action(); }catch { return; }throw new Exception(message); }
    // 在独立的非线程池线程上执行并转抛异常，让线程归属断言不受测试宿主所在线程影响。
    static void RunOnDedicatedThread(Action action) => RunOnDedicatedThread(()=>{ action(); return 0; });
    static T RunOnDedicatedThread<T>(Func<T> func)
    {
        System.Runtime.ExceptionServices.ExceptionDispatchInfo? failure=null;
        T result=default!;
        var thread=new Thread(()=>{ try { result=func(); } catch(Exception error) { failure=System.Runtime.ExceptionServices.ExceptionDispatchInfo.Capture(error); } }){IsBackground=true,Name="BatchSelectionChecks freeze anchor"};
        thread.Start();
        thread.Join();
        failure?.Throw();
        return result;
    }
    public static void Run()
    {
        var root=Path.Combine(Path.GetTempPath(),"rawlab-collection-"+Guid.NewGuid());Directory.CreateDirectory(root);
        try {
            var source=Path.Combine(root,"same.raw");var other=Path.Combine(root,"other");Directory.CreateDirectory(other);
            var target=Path.Combine(other,"same.raw");File.WriteAllText(source,"source");File.WriteAllText(target,"target");
            var alias=source;
            if(OperatingSystem.IsWindows()) {
                alias=Path.Combine(root,"alias.raw");
                Check(CreateHardLink(alias,source,IntPtr.Zero),"Create source hardlink fixture");
            } else Console.WriteLine("SKIP Windows physical alias fixture on non-Windows; continue identity and export checks");
            var selection=new BatchSelectionSession();selection.Add([alias,source,target,target],source);
            Check(selection.Photos.Count==2 && selection.Photos[0].Path==source,"Stable identity deduplicates aliases and retains current record path");
            var sourceKey=selection.Photos[0].ID;var targetKey=selection.Photos[1].ID;
            Check(selection.SynchronizationTargets(sourceKey).Single().Path==target,"Source is excluded even when selected with alias and same basename");
            selection.BeginEditing(targetKey);selection.ReturnToCollection();
            Check(selection.CurrentID==null && selection.ReturnPosition==1 && selection.Selected.Count==2,"Micro-edit return retains selection and position");
            var sync=Guid.NewGuid();selection.RecordSynchronization(sync,true);selection.RecordSynchronization(Guid.NewGuid(),false);
            Check(selection.LastSynchronization==sync,"Unchanged operation does not replace collection history");
            var store=new EditStore(Path.Combine(root,"edits"));var settings=new Adjustments();settings.Set(Parameter.Exposure,.5);
            store.Save(source,settings.Capture(),null);settings.Set(Parameter.Exposure,1);settings.Set(Parameter.Contrast,1.2);
            var look=Path.Combine(root,"look.cube");File.WriteAllText(look,"original look");store.Save(target,settings.Capture(),look);
            var transfer=new AdjustmentTransferSession(store);
            var payload=AdjustmentTransfer.Capture(AdjustmentScope.Custom(new HashSet<AdjustmentField>{AdjustmentField.Exposure}),
                store.ReadState(source).Edit!,new(source,true));
            var clipboard=transfer.Copy(AdjustmentScope.Custom(new HashSet<AdjustmentField>{AdjustmentField.Contrast}),
                store.ReadState(target).Edit!,new(target,true));
            AdjustmentTransferTarget Descriptor(string path)=>new(path,new(OriginalIdentity.Read(path),new Adjustments().Capture(),null),new(path,true));
            var synchronized=transfer.Prepare(payload,[Descriptor(alias),Descriptor(source),Descriptor(target),Descriptor(target)],
                AdjustmentHistoryAction.Synchronize,OriginalIdentity.Read(source));
            Check(synchronized.Targets.Count==1 && synchronized.Targets[0].ID==target,"Session excludes source hardlinks and duplicate targets");
            var sourceRecord=store.ReadState(source);
            Check(transfer.Apply(synchronized).Single().Status==AdjustmentStatus.Applied,"Scoped synchronization writes target only");
            Check(store.ReadState(source).SameAs(sourceRecord) && store.Find(target)!.Settings.Restore()[Parameter.Contrast]==1.2,"Synchronization preserves source and target micro-edits");
            Check(ReferenceEquals(transfer.Clipboard,clipboard),"Synchronization retains independent clipboard");
            var sourcePrepared=transfer.Prepare(payload,[Descriptor(source)]).Targets.Single();
            Check(transfer.Apply(synchronized with{ID=Guid.NewGuid(),Targets=new[]{sourcePrepared}}).Single().Status==AdjustmentStatus.Blocked,
                "Write boundary refuses a forged source target");
            transfer.UndoTransaction(synchronized.ID);
            var journal=new BatchJournal(Path.Combine(root,"batch"));var output=Path.Combine(root,"output");Directory.CreateDirectory(output);
            var exporter=new BatchSelectionExport(store,journal,edit=>edit.Look,editGeneration:transfer.EditGeneration);
            string? Draft(string id)=>id==targetKey ? "Save, discard or skip" : null;
            var blocked=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,Draft);
            Check(!blocked.Ready,"All selected target drafts are preflighted");
            var skipped=exporter.Prepare(selection,[targetKey],ExportFormat.Png,1024,output,Draft);
            Check(skipped.Ready && skipped.Rows.Count==1 && selection.Selected.Count==2,"Skip affects only the operation");
            Check(!exporter.Prepare(selection,[sourceKey,targetKey],ExportFormat.Png,1024,output,_=>null).Ready,"Empty export has no confirmation");
            var review=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
            review.Rows[0].Settings!.Values[(int)Parameter.Exposure]=3;
            var mutableJob=exporter.Freeze(selection,review,_=>null);
            Check(mutableJob.Items[0].Frozen!.Settings.Values[(int)Parameter.Exposure]==3,
                "Batch freeze preserves the exact settings shown in the confirmation snapshot");
            journal.Discard(mutableJob);
            review=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
            settings.Set(Parameter.Contrast,1.3);
            var targetBeforeEdit=store.ReadState(target);
            Check(transfer.CommitEdit(targetBeforeEdit,new(targetBeforeEdit.Identity,settings.Capture(),look)).Status==AdjustmentStatus.Applied,
                "A later local target edit advances its in-memory generation");
            Rejected(()=>exporter.Freeze(selection,review,_=>null),"Late committed edit expires the confirmation snapshot");
            review=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
            Rejected(()=>exporter.Freeze(selection,review,Draft),"Late active draft invalidates confirmation");
            File.WriteAllText(look,"changed look");Rejected(()=>exporter.Freeze(selection,review,_=>null),"Look checksum invalidates confirmation");
            review=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
            selection.Select(sourceKey,false);Rejected(()=>exporter.Freeze(selection,review,_=>null),"Late selection invalidates confirmation");selection.Select(sourceKey,true);
            var job=exporter.Freeze(selection,review,_=>null);
            Rejected(()=>exporter.Freeze(selection,review,_=>null),"Pending task is preserved until explicitly discarded");
            Check(job.Mode==BatchJob.PerTargetFrozen && job.Items[1].Frozen!.Settings.Restore()[Parameter.Contrast]==1.3,"Each item keeps its own micro-edit");
            journal.Discard(job);

            var sharpReview=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null,OutputSharpening.Standard);
            Check(sharpReview.OutputSharpening==OutputSharpening.Standard,"Collection export review keeps OutputSharpening for PNG");
            var sharpJob=exporter.Freeze(selection,sharpReview,_=>null);
            Check(sharpJob.OutputSharpening==OutputSharpening.Standard &&
                  sharpJob.Items.All(item=>item.Frozen!.OutputSharpening==OutputSharpening.Standard),
                "Frozen collection export propagates OutputSharpening to job and per-target frozen items");
            journal.Discard(sharpJob);

            var dngReview=exporter.Prepare(selection,[],ExportFormat.RenderedDng,null,output,_=>null,OutputSharpening.High);
            Check(dngReview.OutputSharpening==OutputSharpening.Off,"RenderedDng forces collection export OutputSharpening to Off");
            var dngJob=exporter.Freeze(selection,dngReview,_=>null);
            Check(dngJob.EffectiveOutputSharpening==OutputSharpening.Off &&
                  dngJob.Items.All(item=>item.Frozen!.OutputSharpening==OutputSharpening.Off),
                "Frozen collection RenderedDng forces Off sharpening");
            journal.Discard(dngJob);

            review=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
            job=exporter.Freeze(selection,review,_=>null);
            // 线程锚点：冻结核心（前后双遍全集重验 + look 副本拷贝）整体离开调用线程（异步路径经 Task.Run 调度同一核心）。
            // 撤掉修复（Freeze 在调用线程内联完成重验与拷贝）时派发用例记录的线程 ID 等于调用线程，断言必红；内联用例防止探针恒真假绿。
            // xUnit 自身在线程池线程上执行：调用线程若是池线程，内联用例的 IsThreadPoolThread 也为 true（假红），
            // Task.Run 的任务还可能被等待方内联到同一池线程（假绿）。因此两段都放到独立的非池线程上，并同时比对线程 ID。
            RunOnDedicatedThread(()=>{
                var callerThread=Environment.CurrentManagedThreadId;
                Check(!Thread.CurrentThread.IsThreadPoolThread,"Freeze thread anchors run on a dedicated non-pool thread");
                var dispatchedStages=new System.Collections.Concurrent.ConcurrentQueue<(string Stage,bool Pool,int Thread)>();
                var dispatchedReview=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
                var dispatchedIDs=selection.SelectedPhotos.Select(photo=>photo.ID).ToList();
                string dispatchedLookCopy;
                {
                    using var dispatched=Task.Run(()=>exporter.FreezeCore(dispatchedReview,dispatchedIDs,_=>null,2,"",
                        stage=>dispatchedStages.Enqueue((stage,Thread.CurrentThread.IsThreadPoolThread,Environment.CurrentManagedThreadId)))).GetAwaiter().GetResult();
                    Check(dispatchedStages.Count(entry=>entry.Stage=="revalidate")==2 && dispatchedStages.Any(entry=>entry.Stage=="copy") &&
                        dispatchedStages.All(entry=>entry.Pool && entry.Thread!=callerThread),"Collection freeze revalidates twice and copies looks on the dispatched worker thread");
                    Check(dispatched.Job.Items.Count==2 && dispatched.StagedLookCopyCount==1,"Dispatched freeze returns the frozen job with task-owned look copies");
                    dispatchedLookCopy=dispatched.Job.Items[1].Frozen!.Look!;
                    Check(File.Exists(dispatchedLookCopy),"Dispatched staged look copy exists before dispose");
                }
                Check(!File.Exists(dispatchedLookCopy),"Disposing uncommitted dispatched frozen export removes staged look copy automatically");
                var inlineStages=new System.Collections.Concurrent.ConcurrentQueue<(string Stage,bool Pool,int Thread)>();
                string inlineLookCopy;
                {
                    using var inline=exporter.FreezeCore(dispatchedReview,dispatchedIDs,_=>null,2,"",
                        stage=>inlineStages.Enqueue((stage,Thread.CurrentThread.IsThreadPoolThread,Environment.CurrentManagedThreadId)));
                    Check(inlineStages.Count==3 && inlineStages.All(entry=>!entry.Pool && entry.Thread==callerThread),"Inline freeze stays on the calling thread");
                    Check(inline.StagedLookCopyCount==1,"Inline freeze stages task-owned look copy");
                    inlineLookCopy=inline.Job.Items[1].Frozen!.Look!;
                    Check(File.Exists(inlineLookCopy),"Inline staged look copy exists before dispose");
                }
                Check(!File.Exists(inlineLookCopy),"Disposing uncommitted inline frozen export removes staged look copy automatically");
            });
            settings.Set(Parameter.Exposure,3);store.Save(target,settings.Capture(),look);File.Delete(look);
            var exposures=new List<double>();BatchRunner.Run(journal.Load()!,journal,false,CancellationToken.None,(_,_)=>{},(_,edit,_,path)=>{
                exposures.Add(edit[Parameter.Exposure]);File.WriteAllText(path,"rendered");
            });
            Check(exposures.SequenceEqual([.5,1]),"Runner never reads live editor or deleted library look");
            var owned=job.Items[1].Frozen!.Look!;Check(File.Exists(owned),"Task owns copied look");
            journal.Discard(job);Check(!File.Exists(owned) && File.Exists(source) && File.Exists(target),"Cleanup preserves original photos");
            var aiSettings=new Adjustments { AIDenoiseEnabled=true };store.Save(source,aiSettings.Capture(),null);
            var capabilityChecks=0;var capabilityAvailable=true;
            var aiExporter=new BatchSelectionExport(store,journal,edit=>edit.Look,_=>{
                capabilityChecks++;if(!capabilityAvailable)throw new InvalidOperationException("GPU unavailable");
            },transfer.EditGeneration);
            var aiReview=aiExporter.Prepare(selection,[targetKey],ExportFormat.Png,512,output,_=>null);
            Check(aiReview.Ready && capabilityChecks==1 && aiReview.Rows[0].Settings!.AIDenoiseEnabled,
                "RAW collection preflight checks AI capability and retains enabled AI without preparing pixels");
            capabilityAvailable=false;
            Rejected(()=>aiExporter.Freeze(selection,aiReview,_=>null),"AI becoming unavailable invalidates collection confirmation");
            capabilityAvailable=true;
            var aiJob=aiExporter.Freeze(selection,aiReview,_=>null,3,"selected-gpu");
            Check(journal.Load() is {AIBackend:3,AIDeviceID:"selected-gpu"},"Collection GPU choice is persisted before the export window opens");
            Check(aiJob.Items.Single().Frozen!.Settings.AIDenoiseEnabled,"Collection freeze retains AI for export-stage preparation");
            journal.Discard(aiJob);
            var unavailable=new BatchSelectionExport(store,journal,edit=>edit.Look,_=>throw new InvalidOperationException("GPU unavailable"),transfer.EditGeneration);
            Check(!unavailable.Prepare(selection,[targetKey],ExportFormat.Png,512,output,_=>null).Ready,"Collection preflight reports unavailable AI capability");
            File.Delete(target);selection.RefreshFailures();Check(selection.Failures.ContainsKey(targetKey),"Missing input remains marked per photo");

            // P2-20 Low-Med: Re-adding an existing photo reconciles only its own failure status in place
            // without running a full O(N) RefreshFailures() sweep across unrelated collection items.
            var extraA=Path.Combine(root,"extra-a.raw");var extraB=Path.Combine(root,"extra-b.raw");
            var extraBackup=Path.Combine(root,"extra-a.bak");
            var initiallyMissing=Path.Combine(root,"missing-first.raw");
            File.WriteAllText(extraA,"extra-a");File.WriteAllText(extraB,"extra-b");
            var scoped=new BatchSelectionSession();
            scoped.Add([extraA,extraB,initiallyMissing]);
            var keyA=scoped.Photos[0].ID;var keyB=scoped.Photos[1].ID;var keyMissing=scoped.Photos[2].ID;
            Check(scoped.Failures.ContainsKey(keyMissing),"Missing incoming photo records failure");

            // 1) Delete B quietly, delete A via move-aside, then Add([extraA]):
            //    A is marked failed in place with no duplicate row; B stays untouched (no full RefreshFailures).
            File.Delete(extraB);
            File.Move(extraA,extraBackup);
            scoped.Add([extraA]);
            Check(scoped.Photos.Count==3 && scoped.Failures.ContainsKey(keyA) && !scoped.Failures.ContainsKey(keyB),
                "Add reconciles missing existing photo in place without full collection scan or duplicate rows");

            // 2) Move exact same file back to extraA, then Add([extraA]): clears failure for keyA in place.
            File.Move(extraBackup,extraA);
            scoped.Add([extraA]);
            Check(scoped.Photos.Count==3 && !scoped.Failures.ContainsKey(keyA),
                "Add clears recovered failure for existing photo in place");

            // 3) Overwrite extraA in place with changed size, then Add([extraA]): marks PhotoChangedException failure.
            File.WriteAllText(extraA,"extra-a-modified-longer-payload");
            scoped.Add([extraA]);
            Check(scoped.Photos.Count==3 && scoped.Failures.ContainsKey(keyA),
                "Add marks content-replaced existing photo as failed in place");

            // 4) Recreate initially-missing photo and re-add: upgrades sentinel row in place and clears failure.
            File.WriteAllText(initiallyMissing,"now-present");
            scoped.Add([initiallyMissing]);
            var upgraded=scoped.Photos.Single(p=>StringComparer.OrdinalIgnoreCase.Equals(p.Path,Path.GetFullPath(initiallyMissing)));
            Check(scoped.Photos.Count==3 && !scoped.Failures.ContainsKey(keyMissing) && !scoped.Failures.ContainsKey(upgraded.ID),
                "Add upgrades previously-missing sentinel entry in place and clears failure");

            RunCommitRollbackChecks();
        }finally{Directory.Delete(root,true);}
        Console.WriteLine("PASS: collection identity, navigation, in-memory generation guards and frozen export");
    }

    static void RunCommitRollbackChecks()
    {
        var root=Path.Combine(Path.GetTempPath(),"rawlab-collection-rollback-"+Guid.NewGuid());
        Directory.CreateDirectory(root);
        try {
            var photoA=Path.Combine(root,"a.raw");
            var photoB=Path.Combine(root,"b.raw");
            var oldLook=Path.Combine(root,"old.cube");
            var newLook=Path.Combine(root,"new.cube");
            var output=Path.Combine(root,"output");
            Directory.CreateDirectory(output);
            File.WriteAllText(photoA,"photo-a");
            File.WriteAllText(photoB,"photo-b");
            File.WriteAllText(oldLook,"old-look-content");
            File.WriteAllText(newLook,"new-look-content");

            var store=new EditStore(Path.Combine(root,"edits"));
            var transfer=new AdjustmentTransferSession(store);
            var journal=new BatchJournal(Path.Combine(root,"batch"));
            var exporter=new BatchSelectionExport(store,journal,edit=>edit.Look,editGeneration:transfer.EditGeneration);

            var oldSettings=new Adjustments();oldSettings.Set(Parameter.Exposure,0.25);
            store.Save(photoA,oldSettings.Capture(),oldLook);
            var oldSelection=new BatchSelectionSession();oldSelection.Add([photoA]);
            var oldReview=exporter.Prepare(oldSelection,[],ExportFormat.Png,512,output,_=>null);
            var oldJob=exporter.Freeze(oldSelection,oldReview,_=>null);
            BatchRunner.Run(oldJob,journal,false,CancellationToken.None,(_,_)=>{},(_,_,_,path)=>File.WriteAllText(path,"rendered"));
            var persistedOld=journal.Load();
            Check(persistedOld!=null && persistedOld.Id==oldJob.Id && persistedOld.SelectedCount==1 && persistedOld.SucceededCount==1,
                "Completed previous batch job is persisted in journal");
            var oldLookCopy=oldJob.Items[0].Frozen!.Look!;
            var oldLookBytes=File.ReadAllBytes(oldLookCopy);
            var jobPath=Path.Combine(journal.DirectoryPath,"job.json");
            var expectedOldFiles=Directory.GetFiles(journal.DirectoryPath).Select(Path.GetFullPath)
                .OrderBy(path=>path,StringComparer.OrdinalIgnoreCase).ToArray();
            Check(expectedOldFiles.Contains(Path.GetFullPath(jobPath),StringComparer.OrdinalIgnoreCase) &&
                  expectedOldFiles.Contains(Path.GetFullPath(oldLookCopy),StringComparer.OrdinalIgnoreCase),
                "Baseline completed batch journal directory contains job.json and frozen look file");

            var newSettingsA=new Adjustments();newSettingsA.Set(Parameter.Exposure,1.0);
            var newSettingsB=new Adjustments();newSettingsB.Set(Parameter.Contrast,1.2);
            store.Save(photoA,newSettingsA.Capture(),newLook);
            store.Save(photoB,newSettingsB.Capture(),newLook);
            var selection=new BatchSelectionSession();selection.Add([photoA,photoB]);
            var review=exporter.Prepare(selection,[],ExportFormat.Png,1024,output,_=>null);
            var selectionIDs=selection.SelectedPhotos.Select(photo=>photo.ID).ToList();
            Check(review.Ready && review.Rows.Count==2,"New 2-photo review with look copies is ready");

            // Case 1: FreezeAsync fails validateBeforeCommit before saving journal.
            var aborted=false;
            try {
                exporter.FreezeAsync(review,selectionIDs,_=>null,
                    validateBeforeCommit:()=>throw new InvalidOperationException("aborted")).GetAwaiter().GetResult();
            }catch(InvalidOperationException error) when (error.Message=="aborted") {
                aborted=true;
            }
            Check(aborted,"FreezeAsync propagates validateBeforeCommit failure");
            var afterAbort=journal.Load();
            Check(afterAbort!=null && afterAbort.Id==oldJob.Id && afterAbort.SelectedCount==afterAbort.SucceededCount,
                "Failed validateBeforeCommit preserves the previous completed job");
            Check(File.Exists(oldLookCopy) && File.ReadAllBytes(oldLookCopy).SequenceEqual(oldLookBytes),
                "Failed validateBeforeCommit preserves the previous job's frozen look file");
            var filesAfterAbort=Directory.GetFiles(journal.DirectoryPath).Select(Path.GetFullPath)
                .OrderBy(path=>path,StringComparer.OrdinalIgnoreCase).ToArray();
            Check(filesAfterAbort.SequenceEqual(expectedOldFiles,StringComparer.OrdinalIgnoreCase),
                "Failed validateBeforeCommit leaves zero newly copied look files in journal directory");

            // Case 2: job.json marked ReadOnly causes journal.Save inside Commit to fail.
            File.SetAttributes(jobPath,FileAttributes.ReadOnly);
            try {
                var saveFailed=false;
                try {
                    exporter.Freeze(selection,review,_=>null);
                }catch(Exception error) when (error is UnauthorizedAccessException or IOException) {
                    saveFailed=true;
                }
                Check(saveFailed,"Read-only job.json fails journal.Save during Freeze commit");
            }finally {
                if(File.Exists(jobPath))File.SetAttributes(jobPath,FileAttributes.Normal);
            }
            var afterSaveFailure=journal.Load();
            Check(afterSaveFailure!=null && afterSaveFailure.Id==oldJob.Id && afterSaveFailure.SelectedCount==afterSaveFailure.SucceededCount,
                "Failed journal.Save preserves the previous completed job");
            Check(File.Exists(oldLookCopy) && File.ReadAllBytes(oldLookCopy).SequenceEqual(oldLookBytes),
                "Failed journal.Save preserves the previous job's frozen look file");
            var filesAfterSaveFailure=Directory.GetFiles(journal.DirectoryPath).Select(Path.GetFullPath)
                .OrderBy(path=>path,StringComparer.OrdinalIgnoreCase).ToArray();
            Check(filesAfterSaveFailure.SequenceEqual(expectedOldFiles,StringComparer.OrdinalIgnoreCase),
                "Failed journal.Save leaves zero newly copied look files in journal directory");

            // Transaction guards: Disposed rejects Commit; duplicate Commit rejects; successful FreezeAsync commits new job and releases old look copy.
            var disposedTransaction=exporter.FreezeCore(review,selectionIDs,_=>null);
            disposedTransaction.Dispose();
            var threwDisposed=false;
            try { disposedTransaction.Commit(); }catch(ObjectDisposedException) { threwDisposed=true; }
            Check(threwDisposed,"Disposed FrozenCollectionExport rejects Commit");

            // 生产路径锚点同样放到独立非池线程：xUnit 池线程上等待时 Task.Run 可能被内联到调用线程而假绿。
            var stages=new System.Collections.Concurrent.ConcurrentQueue<(string Stage,bool Pool,int Thread)>();
            var (committedJob,freezeCaller)=RunOnDedicatedThread(()=>(exporter.FreezeAsync(review,selectionIDs,_=>null,
                observeStage:stage=>stages.Enqueue((stage,Thread.CurrentThread.IsThreadPoolThread,Environment.CurrentManagedThreadId))).GetAwaiter().GetResult(),
                Environment.CurrentManagedThreadId));
            Check(stages.Count(entry=>entry.Stage=="revalidate")==2 && stages.Any(entry=>entry.Stage=="copy") &&
                stages.All(entry=>entry.Pool && entry.Thread!=freezeCaller),"FreezeAsync runs FreezeCore stages on a thread-pool thread");
            Check(journal.Load()?.Id==committedJob.Id && !File.Exists(oldLookCopy),
                "Successful FreezeAsync persists the new job and releases the previous completed job's look file");
            var expectedNewList=committedJob.Items.Select(item=>item.Frozen!.Look!).Append(jobPath).ToList();
            if(Native.IsNativeLibraryAvailable()) {
                expectedNewList.Add(Path.Combine(journal.DirectoryPath,$"{committedJob.Id:D}.json"));
                expectedNewList.Add(Path.Combine(journal.DirectoryPath,$"{committedJob.Id:D}.rows"));
                var lockPath=Path.Combine(journal.DirectoryPath,".batch.lock");
                if(File.Exists(lockPath)) expectedNewList.Add(lockPath);
            }
            var expectedNewFiles=expectedNewList
                .Select(Path.GetFullPath).OrderBy(path=>path,StringComparer.OrdinalIgnoreCase).ToArray();
            var filesAfterCommit=Directory.GetFiles(journal.DirectoryPath).Select(Path.GetFullPath)
                .OrderBy(path=>path,StringComparer.OrdinalIgnoreCase).ToArray();
            Check(filesAfterCommit.SequenceEqual(expectedNewFiles,StringComparer.OrdinalIgnoreCase),
                "Successful FreezeAsync retains only the new job's journal and look copies");
            journal.Discard(committedJob);

            using var singleCommitTx=exporter.FreezeCore(review,selectionIDs,_=>null);
            var singleCommitJob=singleCommitTx.Commit();
            var threwDuplicateCommit=false;
            try { singleCommitTx.Commit(); }catch(InvalidOperationException) { threwDuplicateCommit=true; }
            Check(threwDuplicateCommit,"Committed FrozenCollectionExport rejects duplicate Commit");
            journal.Discard(singleCommitJob);
        }finally {
            Directory.Delete(root,true);
        }
    }
}
