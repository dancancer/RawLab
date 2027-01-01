using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using Microsoft.Win32;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void OpenClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.Exporting || IsAgentTakeoverLocked) return;
        var dialog = new OpenFileDialog { Title = Loc.Text("打开照片"), Filter = Loc.Text("照片|") + LibraryEntry.ImageFilter + Loc.Text("|所有文件|*.*") };
        if (dialog.ShowDialog(this) == true) OpenFile(dialog.FileName);
    }

    private async void ImportClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.Exporting || IsAgentTakeoverLocked || !ResolveTransformDraft()) return;
        var baseFilter = Loc.Text("胶片外观|*.cube;*.vlt;*.rlook;*.dcp|CUBE / VLT LUT|*.cube;*.vlt|RawLab RLOOK 外观|*.rlook|DCP 外观|*.dcp");
        var dialog = new OpenFileDialog
        {
            Title = Loc.Text("导入外观"),
            Multiselect = true,
            Filter = baseFilter.Replace("*.cube;*.vlt;*.rlook;*.dcp", "*.cube;*.vlt;*.rlook;*.dcp;*.xmp", StringComparison.Ordinal) + "|Adobe XMP (*.xmp)|*.xmp"
        };
        if (dialog.ShowDialog(this) != true) return;
        var errors = await ImportLookFiles(dialog.FileNames);
        if (errors.Count > 0 && !documentController.Closing)
            MessageBox.Show(this, string.Join("\n\n", errors), Loc.Text("导入外观"), MessageBoxButton.OK, MessageBoxImage.Warning);
    }

    internal async Task<IReadOnlyList<string>> ImportLookFiles(IEnumerable<string> paths)
    {
        if (documentController.Exporting || documentController.ForegroundBusy || canvasController.Transform.Active) return [];
        CancelAutoAdjust();
        var input = documentController.File;
        var library = inspectorController.LookLibrary;
        var libraryLoadError = inspectorController.LookLibraryLoadError;
        var selected = paths.Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        documentController.ForegroundBusy = true;
        RefreshControls();
        SetStatus(() => Loc.Text("正在显影…"));
        var errors = new List<string>();
        var accepted = new List<(string Path, string Name, bool AppearanceUnverified, int CompatibilityMode)>();
        XmpPresetImportDraft? routedPresetDraft = null;
        try
        {
            foreach (var path in selected)
            {
                if (documentController.Closing) break;
                try
                {
                    if (Path.GetExtension(path).Equals(".xmp", StringComparison.OrdinalIgnoreCase))
                    {
                        var inspection = await Task.Run(() => XmpImporter.InspectFile(path));
                        if (documentController.Closing) break;
                        switch (inspection.Report.Kind)
                        {
                            case XmpImportKind.EnhancedProfile:
                            {
                                var conversion = await Task.Run(() => XmpImporter.ConvertEnhancedProfileFile(path));
                                if (documentController.Closing) break;
                                var dialog = new XmpEnhancedProfileDialog(this, path, conversion);
                                if (dialog.ShowDialog() == true)
                                {
                                    if (library == null) throw libraryLoadError ?? new LookLibraryException(LookLibraryError.InvalidRegistry);
                                    var imported = await Task.Run(() => library.ImportEnhancedProfileXmp(path, conversion, confirmed: true));
                                    accepted.Add((imported.Path, imported.Name, imported.AppearanceUnverified, imported.CompatibilityMode));
                                }
                                break;
                            }
                            case XmpImportKind.ParametricPreset:
                            {
                                if (inspection.Report.PresetPayload == null)
                                    throw new XmpImportException(XmpImportErrorKind.NothingMappable);
                                var dialog = new XmpParametricRoutingDialog(this, path, inspection);
                                if (dialog.ShowDialog() == true)
                                    routedPresetDraft = new XmpPresetImportDraft(path, inspection);
                                break;
                            }
                            default:
                                throw new XmpImportException(XmpImportErrorKind.NothingMappable);
                        }
                        if (documentController.Closing) break;
                        continue;
                    }
                    try { accepted.Add(await ImportOne(path, null)); }
                    catch (DcpCompileException error) when (error.Reason is DcpErrorReason.MissingToneCurve or DcpErrorReason.AutomaticBlack)
                    {
                        var imported = await ImportDcpWithOptions(path, error);
                        if (imported is { } value) accepted.Add(value);
                    }
                    catch (LookLibraryException error) when (error.Error is LookLibraryError.MissingColor or LookLibraryError.MissingReference)
                    {
                        var draft = await Task.Run(() => LUTCompatibility.Inspect(path));
                        if (documentController.Closing) break;
                        if (draft == null) throw;
                        var dialog = new LUTCompatibilityDialog(this, path, draft, input, workspaceController.Library.Roots.Select(entry => entry.Path).ToArray());
                        if (dialog.ShowDialog() == true) accepted.Add(await ImportOne(path, dialog.Draft));
                    }
                }
                catch (Exception error) { errors.Add(Path.GetFileName(path) + ": " + error.Message); }
            }
            if (!documentController.Closing && accepted.Count > 0)
            {
                foreach (var look in accepted)
                {
                    if (!inspectorController.Films.Any(f => StringComparer.OrdinalIgnoreCase.Equals(f.Path, look.Path)))
                        inspectorController.Films.Add(new(look.Name, look.Path, null, AppearanceUnverified: look.AppearanceUnverified, CompatibilityMode: look.CompatibilityMode));
                    InvalidateFilmLookPreview(look.Path);
                }
                try
                {
                    documentController.Settings.ClearMasterRecipe(documentController.File == null || PhotoInput.IsRaw(documentController.File));
                    documentController.Lut = accepted[^1].Path;
                    previewController.PreviewDeferred = true;
                    MarkEdited();
                }
                finally { BuildFilms(); }
            }
        }
        catch (Exception error) { errors.Add(error.Message); }
        finally
        {
            documentController.ForegroundBusy = false;
            RefreshControls();
            if (documentController.Closing) FinishClose();
            else ResumePreview();
        }
        if (!documentController.Closing && routedPresetDraft != null)
            ShowXmpPresetImport(routedPresetDraft);
        return errors;

        async Task<(string Path, string Name, bool AppearanceUnverified, int CompatibilityMode)?> ImportDcpWithOptions(string path, DcpCompileException failure)
        {
            DcpImportOptions? options = null;
            var current = failure;
            while (!documentController.Closing)
            {
                var dialog = new DcpImportOptionsDialog(this, path, current, options);
                if (dialog.ShowDialog() != true) return null;
                var confirmed = dialog.Options;
                options = confirmed;
                try { return await ImportOne(path, null, confirmed); }
                catch (DcpCompileException error) when (error.Reason == DcpErrorReason.AutomaticBlack && !confirmed.OmitAutomaticBlack)
                {
                    current = error;
                }
            }
            return null;
        }

        Task<(string Path, string Name, bool AppearanceUnverified, int CompatibilityMode)> ImportOne(string path, LUTCompatibility? compatibility, DcpImportOptions? dcpOptions = null) => Task.Run(() =>
        {
            var suffix = Path.GetExtension(path).ToLowerInvariant();
            if (compatibility != null || dcpOptions != null || suffix is ".dcp" or ".vlt" || (suffix == ".cube" && Native.InspectLutColor(path) is 4 or 7 or 8))
            {
                if (library == null) throw libraryLoadError ?? new LookLibraryException(LookLibraryError.InvalidRegistry);
                var imported = library.ImportLook(path, compatibility, dcpOptions);
                return (imported.Path, imported.Name, imported.AppearanceUnverified, imported.CompatibilityMode);
            }
            _ = LookLibrary.ValidateExternal(path);
            if (input is not null)
            {
                using var validator = CreateRenderEngine(0);
                validator.Render(input, new Adjustments(), path, 64, statistics: false, clipping: false, viewportPreview: true);
            }
            return (path, library?.DisplayName(path, Path.GetFileNameWithoutExtension(path)) ?? Path.GetFileNameWithoutExtension(path), false, 0);
        });
    }

    private async void RenameImportedLook(string path)
    {
        if (documentController.Exporting || documentController.ForegroundBusy ||
            canvasController.Transform.Active || inspectorController.LookLibrary is not { } lookLibrary) return;
        var current = inspectorController.Films.FirstOrDefault(f => StringComparer.OrdinalIgnoreCase.Equals(f.Path, path));
        if (current == null) return;
        var dialog = new LookRenameDialog(this, current.Name);
        if (dialog.ShowDialog() != true) return;
        var newName = dialog.LookName;
        documentController.ForegroundBusy = true;
        RefreshControls();
        try
        {
            await Task.Run(() => lookLibrary.RenamePath(path, newName));
            for (var index = 0; index < inspectorController.Films.Count; index++)
            {
                if (StringComparer.OrdinalIgnoreCase.Equals(inspectorController.Films[index].Path, path))
                    inspectorController.Films[index] = inspectorController.Films[index] with { Name = lookLibrary.DisplayName(path, newName) };
            }
            InvalidateFilmLookPreview(path);
            BuildFilms();
        }
        catch (Exception error) { Report(error); }
        finally
        {
            documentController.ForegroundBusy = false;
            RefreshControls();
            if (documentController.Closing) FinishClose();
        }
    }

    private async void RemoveUnreadableLook(UnreadableLook bad)
    {
        if (documentController.Exporting || documentController.ForegroundBusy ||
            canvasController.Transform.Active || inspectorController.LookLibrary is not { } lookLibrary) return;
        documentController.ForegroundBusy = true;
        RefreshControls();
        try
        {
            await Task.Run(() => lookLibrary.RemoveUnreadable(bad));
            if (!string.IsNullOrEmpty(bad.FileName))
                InvalidateFilmLookPreview(Path.Combine(documentController.Paths.LooksDirectory, bad.FileName));
            BuildFilms();
        }
        catch (Exception error) { Report(error); }
        finally
        {
            documentController.ForegroundBusy = false;
            RefreshControls();
            if (documentController.Closing) FinishClose();
        }
    }

    private void AddFolderClicked(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFolderDialog { Title = Loc.Text("添加照片目录"), Multiselect = true };
        if (dialog.ShowDialog(this) == true)
        {
            try { foreach (var path in dialog.FolderNames) workspaceController.Library.Add(path); }
            catch (Exception ex) { Report(ex); }
        }
    }

    private void FilesContextKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Apps && !(e.Key == Key.F10 && Keyboard.Modifiers == ModifierKeys.Shift)) return;
        var button = FindParent<Button>(Keyboard.FocusedElement as DependencyObject);
        workspaceController.ContextEntry = button?.DataContext as LibraryEntry ?? Files.SelectedItem as LibraryEntry;
        if (workspaceController.ContextEntry == null) return;
        var menu = button?.ContextMenu ?? FileTreeContextMenu;
        menu.PlacementTarget = (UIElement?)button ?? Files;
        menu.IsOpen = true;
        e.Handled = true;
    }

    private static T? FindParent<T>(DependencyObject? element) where T : DependencyObject
    {
        while (element != null)
        {
            if (element is T match) return match;
            element = element is Visual ? VisualTreeHelper.GetParent(element) : LogicalTreeHelper.GetParent(element);
        }
        return null;
    }

    private LibraryEntry? ResolveContextEntry(object sender)
    {
        if (sender is MenuItem { Parent: ContextMenu menu } && menu.PlacementTarget is FrameworkElement target && target.DataContext is LibraryEntry entry)
            return entry;
        return workspaceController.ContextEntry;
    }

    private void FilesPreviewMouseRightButtonDown(object sender, MouseButtonEventArgs e)
    {
        var source = (DependencyObject)e.OriginalSource;
        workspaceController.ContextEntry = null;
        if (FindParent<TreeViewItem>(source) is { DataContext: LibraryEntry entry })
        {
            workspaceController.ContextEntry = entry;
            FileTreeContextMenu.PlacementTarget = Files;
            FileTreeContextMenu.IsOpen = true;
            e.Handled = true;
        }
    }

    private void PhotoTileContextPressed(object sender, MouseButtonEventArgs e)
    {
        if (sender is not Button { ContextMenu: { } menu } tile) return;
        workspaceController.ContextEntry = tile.DataContext as LibraryEntry;
        menu.PlacementTarget = tile;
        menu.IsOpen = true;
        e.Handled = true;
    }

    private void FileTreeContextMenuOpened(object sender, RoutedEventArgs e)
    {
        var contextEntry = workspaceController.ContextEntry;
        var isRoot = contextEntry != null && workspaceController.Library.Roots.Contains(contextEntry);
        RemoveRootMenu.IsEnabled = isRoot;
        RefreshRootMenu.IsEnabled = contextEntry is { IsFolder: true };
        ApplyTreeEntryMenu.IsEnabled = CanApplyCurrentSettings;
    }

    private bool CanApplyCurrentSettings =>
        documentController.File != null && previewController.Result != null && !AIBlocksOutput &&
        documentController.ExactReady && !previewController.Scheduler.Busy && !previewResize.IsEnabled &&
        !documentController.Exporting && LookAvailable;

    private string[] ResolvePhotoContextTargets(LibraryEntry entry)
    {
        if (workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection &&
            entry.IsMarked &&
            workspaceController.WorkspaceSelection.Marks.Count > 1)
        {
            return workspaceController.WorkspaceSelection.Marks.ToArray();
        }
        return [entry.Path];
    }

    private void PhotoContextMenuOpened(object sender, RoutedEventArgs e)
    {
        if (sender is not ContextMenu menu) return;
        var entry = (menu.PlacementTarget as FrameworkElement)?.DataContext as LibraryEntry ?? workspaceController.ContextEntry;
        var isActive = entry != null && !string.IsNullOrEmpty(documentController.File) &&
            StringComparer.OrdinalIgnoreCase.Equals(entry.Path, documentController.File);
        var targets = entry is { IsFolder: false } ? ResolvePhotoContextTargets(entry) : [];
        var hasNonActiveTarget = targets.Any(path => !StringComparer.OrdinalIgnoreCase.Equals(path, documentController.File));
        var canTransfer = documentController.File != null && !documentController.Exporting && !documentController.Closing &&
            !workspaceController.AiJob.State.IsRunning;
        var canPaste = !documentController.Exporting && !documentController.Closing &&
            !workspaceController.AiJob.State.IsRunning && documentController.AdjustmentSession?.Clipboard != null &&
            targets.Length > 0;
        var canAdd = !CollectionBusy && targets.Length > 0 && !documentController.Exporting && !documentController.Closing;

        foreach (var item in menu.Items.OfType<MenuItem>())
        {
            var header = item.Header?.ToString();
            if (string.Equals(header, Loc.Text("打开照片"), StringComparison.Ordinal))
                item.IsEnabled = entry is { IsFolder: false } && (!isActive || workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection);
            else if (string.Equals(header, Loc.Text("复制调整…"), StringComparison.Ordinal))
                item.IsEnabled = isActive && canTransfer && LookAvailable;
            else if (string.Equals(header, Loc.Text("粘贴到所选照片…"), StringComparison.Ordinal))
                item.IsEnabled = canPaste;
            else if (string.Equals(header, Loc.Text("应用当前设置"), StringComparison.Ordinal))
                item.IsEnabled = CanApplyCurrentSettings && hasNonActiveTarget;
            else if (string.Equals(header, Loc.Text("加入选片集合"), StringComparison.Ordinal))
                item.IsEnabled = canAdd;
        }
    }

    private async void PasteContextPhotosClicked(object sender, RoutedEventArgs e)
    {
        var entry = ResolveContextEntry(sender);
        if (entry is not { IsFolder: false }) return;
        if (!await PrepareAdjustmentCommandAsync()) return;
        if (TransferSession.Clipboard is not { } payload)
        {
            SetStatus(() => Loc.Text("尚未复制调整。请先从一张照片复制所需范围。"), true);
            return;
        }
        var targets = ResolvePhotoContextTargets(entry);
        if (targets.Length == 0) return;
        await ShowAdjustmentPreflight(payload, targets);
    }

    private void AddContextPhotoToCollectionClicked(object sender, RoutedEventArgs e)
    {
        var entry = ResolveContextEntry(sender);
        if (entry is not { IsFolder: false }) return;
        if (CollectionBusy || !CommitCollectionInputs() || !ResolveTransformDraft()) return;
        if (documentController.File != null && !SaveEdits()) return;
        var targets = ResolvePhotoContextTargets(entry);
        if (targets.Length == 0) return;
        AddCollectionPhotos(targets);
        var accepted = Collection.Photos.Where(photo =>
            targets.Contains(photo.Path, StringComparer.OrdinalIgnoreCase) &&
            !Collection.Failures.ContainsKey(photo.ID)).ToArray();
        foreach (var photo in accepted) Collection.Select(photo.ID, true);
        workspaceController.WorkspaceSelection.Remove(accepted.Select(photo => photo.Path));
        RefreshPhotoMarks();
        Collection.ReturnToCollection();
        ShowCollection();
    }

    private async void OpenInExplorerClicked(object sender, RoutedEventArgs e)
    {
        var entry = ResolveContextEntry(sender);
        if (entry == null || string.IsNullOrEmpty(entry.Path)) return;
        try
        {
            if (entry.IsFolder)
                Process.Start(new ProcessStartInfo(entry.Path) { UseShellExecute = true });
            else
            {
                var item = await Task.Run(() =>
                {
                    Marshal.ThrowExceptionForHR(SHParseDisplayName(entry.Path, IntPtr.Zero, out var parsed, 0, out _));
                    return parsed;
                });
                try { Marshal.ThrowExceptionForHR(SHOpenFolderAndSelectItems(item, 0, IntPtr.Zero, 0)); }
                finally { Marshal.FreeCoTaskMem(item); }
                await EnsureExplorerSelection(entry.Path);
            }
        }
        catch (Exception error) { Report(error); }
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern int SHParseDisplayName(string name, IntPtr bindContext, out IntPtr item, uint attributes, out uint resultAttributes);

    [DllImport("shell32.dll")]
    private static extern int SHOpenFolderAndSelectItems(IntPtr item, uint count, IntPtr children, uint flags);

    private static async Task EnsureExplorerSelection(string path)
    {
        var parent = Path.GetDirectoryName(path)!;
        dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("Shell.Application")!)!;
        try
        {
            var watch = Stopwatch.StartNew();
            var stable = 0;
            // RAW 目录首次加载可能丢失 Shell 的初始选择，视图就绪后再明确选中。
            while (watch.Elapsed < TimeSpan.FromSeconds(10))
            {
                stable = SelectExplorerItem(shell, parent, path) ? stable + 1 : 0;
                if (stable >= 3) return;
                await Task.Delay(100);
            }
            throw new IOException(Loc.Text("资源管理器已打开，但未能选中照片。"));
        }
        finally { Marshal.ReleaseComObject(shell); }
    }

    private static bool SelectExplorerItem(dynamic shell, string parent, string path)
    {
        object? windows = null;
        try
        {
            windows = shell.Windows();
            for (var index = 0; index < (int)((dynamic)windows).Count; index++)
            {
                object? window = null, view = null, folder = null, self = null, item = null, selected = null, selection = null;
                try
                {
                    window = ((dynamic)windows).Item(index);
                    view = ((dynamic)window).Document;
                    folder = ((dynamic)view).Folder;
                    self = ((dynamic)folder).Self;
                    if (!StringComparer.OrdinalIgnoreCase.Equals((string)((dynamic)self).Path, parent)) continue;
                    selected = ((dynamic)view).SelectedItems();
                    if ((int)((dynamic)selected).Count == 1)
                    {
                        selection = ((dynamic)selected).Item(0);
                        if (StringComparer.OrdinalIgnoreCase.Equals((string)((dynamic)selection).Path, path)) return true;
                    }
                    item = ((dynamic)folder).ParseName(Path.GetFileName(path));
                    if (item != null) ((dynamic)view).SelectItem(item, 1 | 4 | 8 | 16);
                }
                catch (COMException) { }
                catch (Microsoft.CSharp.RuntimeBinder.RuntimeBinderException) { }
                finally
                {
                    foreach (var value in new[] { selection, selected, item, self, folder, view, window })
                        if (value != null && Marshal.IsComObject(value)) Marshal.ReleaseComObject(value);
                }
            }
            return false;
        }
        finally { if (windows != null) Marshal.ReleaseComObject(windows); }
    }

    private async void ApplyCurrentSettingsClicked(object sender, RoutedEventArgs e)
    {
        var entry = ResolveContextEntry(sender);
        if (entry == null || string.IsNullOrEmpty(entry.Path)) return;
        if (documentController.File == null) { SetStatus(() => Loc.Text("请先打开一张照片作为调整来源。"), true); return; }
        if (AIBlocksOutput || documentController.Exporting || previewController.Scheduler.Busy ||
            previewResize.IsEnabled || !documentController.ExactReady || previewController.Result == null ||
            canvasController.Transform.Active)
        {
            SetStatus(() => Loc.Text("精确显影完成后才能应用当前设置。"), true);
            return;
        }
        if (!LookAvailable) { SetStatus(() => Loc.Text("当前外观不可用，不能应用设置。"), true); return; }
        if (!PrepareAdjustmentCommand()) return;
        var source = documentController.File;
        var revision = documentController.EditRevision;
        var opened = documentController.OpenRevision;
        try
        {
            var payload = AdjustmentTransfer.Capture(AdjustmentScope.Standard, CaptureCurrentEdit(), CurrentTransferContext());
            LibraryEntry[] targets;
            if (entry.IsFolder)
            {
                targets = await Task.Run(() => new DirectoryInfo(entry.Path).EnumerateFiles()
                    .Where(child => (child.Attributes & (FileAttributes.Hidden | FileAttributes.ReparsePoint)) == 0)
                    .Where(child => LibraryEntry.IsDirectoryImageCandidate(child.FullName))
                    .Select(child => new LibraryEntry(child.FullName, false)).ToArray());
            }
            else
            {
                var resolvedPaths = ResolvePhotoContextTargets(entry);
                targets = resolvedPaths.Where(LibraryEntry.IsImage).Select(p => new LibraryEntry(p, false)).ToArray();
            }
            if (documentController.File != source || documentController.OpenRevision != opened || documentController.EditRevision != revision) return;
            var paths = targets.Select(target => target.Path).Where(path => !StringComparer.OrdinalIgnoreCase.Equals(path, source)).ToArray();
            if (paths.Length == 0) { SetStatus(() => Loc.Text("此目录没有其他照片。"), true); return; }
            await ShowAdjustmentPreflight(payload, paths);
        }
        catch (Exception error) { Report(error); }
    }

    private void RemoveFolderClicked(object sender, RoutedEventArgs e)
    {
        var entry = ResolveContextEntry(sender) ?? Files.SelectedItem as LibraryEntry;
        if (entry != null && workspaceController.Library.Roots.Contains(entry))
        {
            try { workspaceController.Library.Remove(entry); }
            catch (Exception ex) { Report(ex); }
        }
    }

    private async void RefreshFolderClicked(object sender, RoutedEventArgs e)
    {
        if ((ResolveContextEntry(sender) ?? Files.SelectedItem as LibraryEntry) is not { IsFolder: true } entry) return;
        if (entry == workspaceController.BrowsedFolder) { await BrowseFolder(entry, reload: true); return; }
        try
        {
            await entry.Reload();
            ReconcileFolders();
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        { SetStatus(() => Loc.Format("无法读取目录：{0}", error.Message), true); }
    }

    internal DragDropEffects HandleLibraryDragOver(IDataObject data, DragDropEffects allowedEffects) =>
        workspaceController.HandleLibraryDragOver(data, allowedEffects, documentController.Exporting, documentController.Closing);

    internal DragDropEffects HandleLibraryDrop(IDataObject data, DragDropEffects allowedEffects) =>
        workspaceController.HandleLibraryDrop(data, allowedEffects, documentController.Exporting, documentController.Closing, path => OpenFile(path), Report);

    internal DragDropEffects HandleFilesDrop(IDataObject data, DragDropEffects allowedEffects) =>
        workspaceController.HandleFilesDrop(data, allowedEffects, documentController.Exporting, documentController.Closing, path => OpenFile(path), Report);

    private void LibraryDragOver(object sender, DragEventArgs e)
    {
        e.Handled = true;
        e.Effects = HandleLibraryDragOver(e.Data, e.AllowedEffects);
    }

    private void LibraryDropped(object sender, DragEventArgs e)
    {
        e.Handled = true;
        e.Effects = HandleLibraryDrop(e.Data, e.AllowedEffects);
    }

    private void FilesDropped(object sender, DragEventArgs e)
    {
        e.Handled = true;
        e.Effects = HandleFilesDrop(e.Data, e.AllowedEffects);
    }
}
