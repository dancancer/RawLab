using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow
{
    private readonly DispatcherTimer photoFolderRefresh = new() { Interval = TimeSpan.FromMilliseconds(200) };
    private Gallery[] galleries = [];

    internal sealed record WorkspacePhotoRow(IReadOnlyList<LibraryEntry> Photos, int Columns, double RowHeight);

    private sealed class Gallery(ListBox view, bool contactSheet)
    {
        internal ListBox View { get; } = view;
        internal bool ContactSheet { get; } = contactSheet;
        internal Dictionary<string, string> Anchors { get; } = new(StringComparer.OrdinalIgnoreCase);
        internal IReadOnlyList<LibraryEntry> Photos = [];
        internal int Columns;
        internal bool Restoring;
        internal double RowHeight => ContactSheet ? 144 : 108;
    }

    private void ObservePhotoFolder(LibraryEntry? folder) =>
        workspaceController.ObservePhotoFolder(
            folder,
            () => documentController.Closing,
            action => Dispatcher.BeginInvoke(action),
            () => { photoFolderRefresh.Stop(); photoFolderRefresh.Start(); },
            () => photoFolderRefresh.Stop());

    private EditedPhotoPreviews? PhotoPreviews()
    {
        if (documentController.EditStore is not { } editStore) return null;
        var photoPreviews = workspaceController.PhotoPreviewsInstance;
        if (photoPreviews != null && ReferenceEquals(photoPreviews.Store, editStore)) return photoPreviews;
        if (photoPreviews != null)
        {
            photoPreviews.Store.Changed -= PhotoEditChanged;
            photoPreviews.Ready -= PhotoPreviewReady;
            photoPreviews.AIPreparationChanged -= PhotoPreviewAIPreparationChanged;
            _ = photoPreviews.DisposeAsync();
        }
        photoPreviews = new EditedPhotoPreviews(editStore, workspaceController.PhotoPreviewCacheDirectory, documentController.Paths);
        photoPreviews.Store.Changed += PhotoEditChanged;
        photoPreviews.Ready += PhotoPreviewReady;
        photoPreviews.AIPreparationChanged += PhotoPreviewAIPreparationChanged;
        photoPreviews.SetPaused(previewController.Scheduler.Busy || documentController.Exporting || workspaceController.AiJob.State.IsRunning);
        workspaceController.PhotoPreviewsInstance = photoPreviews;
        return photoPreviews;
    }

    private void PhotoPreviewAIPreparationChanged(bool _)
    {
        if (Dispatcher.HasShutdownStarted) return;
        Dispatcher.BeginInvoke(new Action(() => { if (!documentController.Closing) RefreshAIControls(); }));
    }

    private void PhotoEditChanged(PhotoEditState state) => PhotoPreviewReady(state.Identity.Path);

    private void PhotoPreviewReady(string path)
    {
        Dispatcher.BeginInvoke(new Action(() =>
        {
            if (documentController.Closing) return;
            var previews = PhotoPreviews();
            foreach (var entry in workspaceController.VisibleThumbnails.Where(entry =>
                path.Length == 0 || StringComparer.OrdinalIgnoreCase.Equals(entry.Path, path)))
                _ = entry.LoadThumbnail(previews, ResolveLook, RequestedAIBackend, workspaceController.AiPreference.DeviceID, refresh: true);
        }));
    }

    private void CacheCurrentPhotoPreview(string resources)
    {
        if (!LookAvailable || previewController.LookDegraded ||
            !documentController.ExactReady || previewController.Result is not { } result ||
            documentController.CurrentEditRecord?.Edit is not { } edit ||
            canvasController.HslAcceptedSettings is not { } acceptedSettings ||
            canvasController.HslAcceptedWork?.Source?.SameFile(edit.Identity) != true ||
            !edit.Settings.WithAsShotCalibration(documentController.Settings.AsShot).SameAs(acceptedSettings) ||
            edit.Look != CurrentLookIdentity() || PhotoPreviews() is not { } previews) return;
        _ = Cache();
        async Task Cache()
        {
            try { await previews.AcceptAsync(documentController.CurrentEditRecord.Copy(), result.Image, documentController.Lut, resources, RequestedAIBackend, workspaceController.AiPreference.DeviceID); }
            catch { /* 缩略图缓存不能影响编辑结果。 */ }
        }
    }

    private void InitializeWorkspaceBrowser()
    {
        galleries = [new(SidebarGallery, false), new(SelectionGallery, true)];
        photoFolderRefresh.Tick += (_, _) =>
        {
            if (workspaceController.ReadingFolder) return;
            photoFolderRefresh.Stop();
            if (!documentController.Closing && workspaceController.BrowsedFolder is { } folder) _ = BrowseFolder(folder, reload: true);
        };
        Files.ItemsSource = workspaceController.Library.Roots;
        Files.PreviewKeyDown += FilesContextKeyDown;
        workspaceController.Library.Roots.CollectionChanged += (_, _) => ReconcileFolders();
        LibraryBody.SizeChanged += (_, _) => SizeFolderTree();
        Files.AddHandler(TreeViewItem.CollapsedEvent, new RoutedEventHandler((_, _) => RefreshCollapseButton()));
        foreach (var gallery in galleries)
        {
            gallery.View.AddHandler(ScrollViewer.ScrollChangedEvent, new ScrollChangedEventHandler((_, e) =>
            {
                if (e.VerticalChange != 0) RememberGalleryAnchor(gallery, e.VerticalOffset);
                QueueThumbnailRefresh();
            }));
            gallery.View.SizeChanged += (_, _) => RefreshGallery(gallery);
            gallery.View.IsVisibleChanged += (_, _) =>
            {
                if (gallery.View.IsVisible) RestoreGalleryAnchor(gallery);
                QueueThumbnailRefresh();
            };
        }
        ReconcileFolders();
    }

    private void RefreshWorkspaceBrowserLayout()
    {
        if (galleries.Length == 0) return;
        var selecting = workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection;
        var headingHost = selecting ? SelectionHeadingHost : SidebarHeadingHost;
        if (headingHost.Child == null)
        {
            (selecting ? SidebarHeadingHost : SelectionHeadingHost).Child = null;
            headingHost.Child = BrowserHeading;
        }
        SidebarPhotos.Visibility = selecting ? Visibility.Collapsed : Visibility.Visible;
        FolderTreeRow.Height = selecting ? new(1, GridUnitType.Star) : GridLength.Auto;
        SizeFolderTree();
        RefreshFolderHeading();
        QueueThumbnailRefresh();
    }

    private void SizeFolderTree() => Files.MaxHeight = workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection
        ? double.PositiveInfinity
        : Math.Min(220, LibraryBody.ActualHeight * .34);

    private void ReconcileFolders()
    {
        var folder = workspaceController.BrowsedFolder;
        while (folder?.Parent is { } parent && !parent.Folders.Contains(folder)) folder = parent;
        if (folder != null)
        {
            var root = folder;
            while (root.Parent is { } parent) root = parent;
            if (!workspaceController.Library.Roots.Contains(root)) folder = null;
        }
        _ = BrowseFolder(folder ?? workspaceController.Library.Roots.FirstOrDefault());
        RefreshCollapseButton();
    }

    private async Task BrowseFolder(LibraryEntry? folder, bool reload = false)
    {
        if (documentController.Closing || (ReferenceEquals(folder, workspaceController.BrowsedFolder) && !reload)) return;
        var revision = ++workspaceController.BrowseRevision;
        workspaceController.BrowsedFolder = folder;
        ObservePhotoFolder(folder);
        ForgetSelectionRange();
        workspaceController.ReadingFolder = folder != null;
        workspaceController.FolderError = null;
        RefreshFolderHeading();
        foreach (var gallery in galleries) RefreshGallery(gallery);
        try
        {
            if (folder != null)
            {
                if (reload) await folder.Reload();
                else await folder.Load();
            }
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            if (revision == workspaceController.BrowseRevision) workspaceController.FolderError = error;
        }
        finally
        {
            if (!documentController.Closing && revision == workspaceController.BrowseRevision)
            {
                workspaceController.ReadingFolder = false;
                RefreshFolderHeading();
                WorkspacePhotoOpened();
                foreach (var gallery in galleries) RefreshGallery(gallery);
            }
        }
    }

    private void RefreshFolderHeading()
    {
        var folder = workspaceController.BrowsedFolder;
        var readingFolder = workspaceController.ReadingFolder;
        var folderError = workspaceController.FolderError;
        var notice = readingFolder ? Loc.Text("正在读取目录…") : folderError != null
            ? Loc.Format("无法读取目录：{0}", folderError.Message)
            : folder != null && folder.Photos.Count == 0 ? Loc.Text("无照片") : "";
        SidebarGalleryNotice.Text = SelectionGalleryNotice.Text = notice;
        SelectionAddDirectory.Visibility = folder == null ? Visibility.Visible : Visibility.Collapsed;
        RetryFolderButton.Visibility = folderError == null ? Visibility.Collapsed : Visibility.Visible;
        BrowserHeading.Visibility = folder == null ? Visibility.Collapsed : Visibility.Visible;
        FolderPhotoCount.Text = folder == null || readingFolder || folderError != null
            ? ""
            : Loc.Format("{0} 张照片", folder.Photos.Count);
        FolderBreadcrumb.Text = folder?.Parent is { } parent ? parent.Name + " / " + folder.Name : folder?.Name ?? "";
        FolderBreadcrumb.ToolTip = folder?.Path;
        UpFolderButton.IsEnabled = folder?.Parent != null;
        RevealFolderButton.IsEnabled = folder != null;
        RefreshSelectionCount();
    }

    private void RefreshGallery(Gallery gallery)
    {
        var photos = !workspaceController.ReadingFolder && workspaceController.FolderError == null &&
            workspaceController.BrowsedFolder is { } folder ? folder.Photos : [];
        var columns = gallery.ContactSheet ? Math.Max(1, (int)((gallery.View.ActualWidth - 22) / 145)) : 2;
        if (ReferenceEquals(photos, gallery.Photos) && columns == gallery.Columns) return;
        gallery.Photos = photos;
        gallery.Columns = columns;
        gallery.Restoring = true;
        gallery.View.ItemsSource = photos.Chunk(columns)
            .Select(row => new WorkspacePhotoRow(row, columns, gallery.RowHeight)).ToArray();
        RestoreGalleryAnchor(gallery);
    }

    private void RememberGalleryAnchor(Gallery gallery, double offset)
    {
        if (gallery.Restoring || !gallery.View.IsVisible || workspaceController.BrowsedFolder == null || gallery.Photos.Count == 0) return;
        var index = Math.Clamp((int)(offset / gallery.RowHeight) * gallery.Columns, 0, gallery.Photos.Count - 1);
        gallery.Anchors[workspaceController.BrowsedFolder.Path] = gallery.Photos[index].Path;
    }

    private void RestoreGalleryAnchor(Gallery gallery)
    {
        var items = gallery.View.ItemsSource;
        var folder = workspaceController.BrowsedFolder;
        gallery.Restoring = true;
        Dispatcher.InvokeAsync(() =>
        {
            if (documentController.Closing || folder != workspaceController.BrowsedFolder || !ReferenceEquals(items, gallery.View.ItemsSource)) return;
            if (gallery.View.IsVisible && Descendant<ScrollViewer>(gallery.View) is { } scroll)
            {
                var index = 0;
                if (folder != null && gallery.Anchors.TryGetValue(folder.Path, out var anchor))
                    while (index < gallery.Photos.Count && !StringComparer.OrdinalIgnoreCase.Equals(gallery.Photos[index].Path, anchor)) index++;
                var offset = index < gallery.Photos.Count ? index / gallery.Columns * gallery.RowHeight : 0;
                if (scroll.VerticalOffset != offset)
                {
                    scroll.ScrollToVerticalOffset(offset);
                    scroll.UpdateLayout();
                }
            }
            gallery.Restoring = false;
            QueueThumbnailRefresh();
        }, DispatcherPriority.Loaded);
    }

    private static T? Descendant<T>(DependencyObject root) where T : DependencyObject
    {
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            if (child is T target) return target;
            if (Descendant<T>(child) is { } nested) return nested;
        }
        return null;
    }

    private async void FolderExpanded(object sender, RoutedEventArgs e)
    {
        if (e.OriginalSource is not TreeViewItem { DataContext: LibraryEntry { IsFolder: true } entry }) return;
        RefreshCollapseButton();
        try { await entry.Load(); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            if (entry != workspaceController.BrowsedFolder) SetStatus(() => Loc.Format("无法读取目录：{0}", error.Message), true);
        }
    }

    private void FolderSelected(object sender, RoutedPropertyChangedEventArgs<object> e)
    {
        if (workspaceController.RevealingFolder || e.NewValue is not LibraryEntry { IsFolder: true } folder) return;
        // TreeView selects the collapsed ancestor when it hides the selected child.
        for (var parent = (e.OldValue as LibraryEntry)?.Parent; parent != null; parent = parent.Parent)
            if (parent == folder && !folder.IsExpanded) return;
        _ = BrowseFolder(folder);
    }

    private async void BrowseFolderClicked(object sender, RoutedEventArgs e)
    {
        if (sender is Button { DataContext: LibraryEntry { IsFolder: true } folder })
        {
            if (FindParent<TreeViewItem>((Button)sender) is { } item) item.IsSelected = true;
            await BrowseFolder(folder);
        }
    }

    private void CollapseFoldersClicked(object sender, RoutedEventArgs e)
    {
        workspaceController.RevealingFolder = true;
        try { foreach (var folder in FolderNodes(workspaceController.Library.Roots)) folder.IsExpanded = false; }
        finally { workspaceController.RevealingFolder = false; }
        Descendant<ScrollViewer>(Files)?.ScrollToTop();
        RefreshCollapseButton();
    }

    private void RefreshCollapseButton() =>
        CollapseFoldersButton.IsEnabled = FolderNodes(workspaceController.Library.Roots).Any(folder => folder.IsExpanded);

    private static IEnumerable<LibraryEntry> FolderNodes(IEnumerable<LibraryEntry> roots)
    {
        foreach (var folder in roots)
        {
            if (!folder.IsFolder) continue;
            yield return folder;
            foreach (var child in FolderNodes(folder.Folders)) yield return child;
        }
    }

    private async void UpFolderClicked(object sender, RoutedEventArgs e)
    {
        if (workspaceController.BrowsedFolder?.Parent is { } parent)
        {
            await BrowseFolder(parent);
            if (parent == workspaceController.BrowsedFolder && LibraryPanel.IsVisible) RevealBrowsedFolder();
        }
    }

    private async void RetryFolderClicked(object sender, RoutedEventArgs e) =>
        await BrowseFolder(workspaceController.BrowsedFolder, reload: true);

    private void RevealFolderClicked(object sender, RoutedEventArgs e)
    {
        if (!LibraryPanel.IsVisible) LibraryToggle(sender, e);
        RevealBrowsedFolder();
    }

    private void RevealBrowsedFolder()
    {
        if (workspaceController.BrowsedFolder == null) return;
        var path = new Stack<LibraryEntry>();
        for (var entry = workspaceController.BrowsedFolder; entry != null; entry = entry.Parent) path.Push(entry);
        workspaceController.RevealingFolder = true;
        try
        {
            ItemsControl host = Files;
            while (path.TryPop(out var entry))
            {
                host.ApplyTemplate();
                host.UpdateLayout();
                if (host.ItemContainerGenerator.ContainerFromItem(entry) == null &&
                    Descendant<ItemsPresenter>(host) is { } presenter &&
                    Descendant<VirtualizingPanel>(presenter) is { } panel)
                {
                    var index = host.Items.IndexOf(entry);
                    if (index >= 0) panel.BringIndexIntoViewPublic(index);
                }
                if (host.ItemContainerGenerator.ContainerFromItem(entry) is not TreeViewItem item) break;
                item.BringIntoView();
                if (path.Count == 0) item.IsSelected = true;
                else { item.IsExpanded = true; host = item; }
            }
        }
        finally { workspaceController.RevealingFolder = false; }
        RefreshCollapseButton();
    }

    private void QueueThumbnailRefresh()
    {
        if (documentController.Closing) return;
        thumbnailRefresh.Stop();
        thumbnailRefresh.Start();
    }

    private void ThumbnailLoaded(object sender, RoutedEventArgs e) => QueueThumbnailRefresh();
    private void ThumbnailUnloaded(object sender, RoutedEventArgs e) => QueueThumbnailRefresh();

    internal void RefreshVisibleThumbnails()
    {
        var visible = new HashSet<LibraryEntry>();
        foreach (var gallery in galleries)
        {
            if (!gallery.View.IsVisible || Descendant<ScrollContentPresenter>(gallery.View) is not { } viewport) continue;
            var clip = new Rect(viewport.RenderSize);
            Visit(viewport, viewport, clip);
        }
        foreach (var entry in workspaceController.VisibleThumbnails.Except(visible)) entry.ReleaseThumbnail();
        foreach (var entry in visible.Except(workspaceController.VisibleThumbnails))
            _ = entry.LoadThumbnail(PhotoPreviews(), ResolveLook, RequestedAIBackend, workspaceController.AiPreference.DeviceID);
        workspaceController.VisibleThumbnails.Clear();
        workspaceController.VisibleThumbnails.UnionWith(visible);

        void Visit(DependencyObject node, FrameworkElement viewport, Rect clip)
        {
            if (node is Image { DataContext: LibraryEntry entry } image &&
                VisualTreeHelper.GetParent(image) is FrameworkElement tile && tile.RenderSize.Width > 0 &&
                clip.IntersectsWith(tile.TransformToAncestor(viewport).TransformBounds(new Rect(tile.RenderSize))))
                visible.Add(entry);
            for (var i = 0; i < VisualTreeHelper.GetChildrenCount(node); i++)
                Visit(VisualTreeHelper.GetChild(node, i), viewport, clip);
        }
    }
}
