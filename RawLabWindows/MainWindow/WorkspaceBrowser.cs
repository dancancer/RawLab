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
            LibraryEntry.SharedThumbnailCache.InvalidateAdjusted(path.Length == 0 ? null : path);
            foreach (var folder in FolderNodes(workspaceController.Library.Roots))
            {
                foreach (var photo in folder.Photos)
                {
                    if (path.Length == 0 || StringComparer.OrdinalIgnoreCase.Equals(photo.Path, path))
                        photo.MarkEditStateDirty();
                }
            }
            if (workspaceController.BrowsedFolder is { } browsed)
            {
                foreach (var photo in browsed.Photos)
                {
                    if (path.Length == 0 || StringComparer.OrdinalIgnoreCase.Equals(photo.Path, path))
                        photo.MarkEditStateDirty();
                }
            }
            var previews = PhotoPreviews();
            var generation = ++workspaceController.ThumbnailRefreshGeneration;
            var order = 0;
            foreach (var entry in workspaceController.VisibleThumbnails.Where(entry =>
                path.Length == 0 || StringComparer.OrdinalIgnoreCase.Equals(entry.Path, path)))
                _ = entry.LoadThumbnail(previews, ResolveLook, RequestedAIBackend, workspaceController.AiPreference.DeviceID,
                    refresh: true, priority: ThumbnailPriority.Visible, generation: generation, orderInBatch: order++);
        }));
    }

    private void CacheCurrentPhotoPreview(string resources)
    {
        if (ActiveIsolatedMaskLayerId != null || previewController.ResultIsMaskIsolated ||
            !LookAvailable || previewController.LookDegraded ||
            !documentController.ExactReady || previewController.Result is not { } result ||
            documentController.CurrentEditRecord?.Edit is not { } edit ||
            canvasController.HslAcceptedSettings is not { } acceptedSettings ||
            canvasController.HslAcceptedWork?.Source?.SameFile(edit.Identity) != true ||
            !edit.Settings.WithAsShotCalibration(documentController.Settings.AsShot).RendersSamePixels(acceptedSettings) ||
            edit.Look != CurrentLookIdentity() || PhotoPreviews() is not { } previews) return;
        _ = Cache();
        async Task Cache()
        {
            try { await previews.AcceptAsync(documentController.CurrentEditRecord.Copy(), result.Image, documentController.Lut, resources, RequestedAIBackend, workspaceController.AiPreference.DeviceID); }
            catch (Exception ex) when (ex is OperationCanceledException or AdjustmentOperationExpiredException or IOException or UnauthorizedAccessException) { }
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
        if (!thumbnailRefresh.IsEnabled) thumbnailRefresh.Start();
    }

    private void ThumbnailLoaded(object sender, RoutedEventArgs e) => QueueThumbnailRefresh();
    private void ThumbnailUnloaded(object sender, RoutedEventArgs e) => QueueThumbnailRefresh();

    internal void RefreshVisibleThumbnails()
    {
        var visibleOrdered = new List<(LibraryEntry Entry, double Top, double Left)>();
        var visible = new HashSet<LibraryEntry>();
        var prefetchOrdered = new List<LibraryEntry>();
        var active = new HashSet<LibraryEntry>();

        foreach (var gallery in galleries)
        {
            if (!gallery.View.IsVisible || Descendant<ScrollContentPresenter>(gallery.View) is not { } viewport) continue;
            var galleryStart = visibleOrdered.Count;
            var clip = new Rect(viewport.RenderSize);
            Visit(viewport, viewport, clip);
            visibleOrdered.Sort(galleryStart, visibleOrdered.Count - galleryStart,
                Comparer<(LibraryEntry Entry, double Top, double Left)>.Create(static (a, b) =>
                {
                    var top = a.Top.CompareTo(b.Top);
                    return top != 0 ? top : a.Left.CompareTo(b.Left);
                }));

            if (gallery.Photos.Count > 0 && gallery.Columns > 0 && gallery.RowHeight > 0 &&
                Descendant<ScrollViewer>(gallery.View) is { } scroll)
            {
                var viewportHeight = scroll.ViewportHeight > 0 ? scroll.ViewportHeight : viewport.RenderSize.Height;
                if (viewportHeight > 0)
                {
                    var totalRows = (gallery.Photos.Count + gallery.Columns - 1) / gallery.Columns;
                    var firstRow = Math.Clamp((int)Math.Floor(scroll.VerticalOffset / gallery.RowHeight), 0, Math.Max(0, totalRows - 1));
                    var lastRow = Math.Clamp((int)Math.Floor(Math.Max(0, scroll.VerticalOffset + viewportHeight - 1) / gallery.RowHeight), firstRow, Math.Max(0, totalRows - 1));
                    var visibleSpan = Math.Max(1, lastRow - firstRow + 1);
                    var columns = Math.Max(1, gallery.Columns);
                    var aheadRows = Math.Clamp(visibleSpan * 2, Math.Max(2, 12 / columns), Math.Max(2, 32 / columns));
                    var behindRows = Math.Clamp(visibleSpan, Math.Max(1, 8 / columns), Math.Max(1, 16 / columns));

                    void AddPrefetchRow(int row)
                    {
                        var start = row * gallery.Columns;
                        var end = Math.Min(gallery.Photos.Count, start + gallery.Columns);
                        for (var idx = start; idx < end; idx++)
                        {
                            var photo = gallery.Photos[idx];
                            if (active.Add(photo)) prefetchOrdered.Add(photo);
                        }
                    }

                    for (var row = firstRow; row <= lastRow; row++) AddPrefetchRow(row);
                    for (var step = 1; step <= aheadRows && lastRow + step < totalRows; step++) AddPrefetchRow(lastRow + step);
                    for (var step = 1; step <= behindRows && firstRow - step >= 0; step++) AddPrefetchRow(firstRow - step);
                }
            }
        }

        foreach (var entry in workspaceController.ActiveThumbnails)
        {
            if (!active.Contains(entry)) entry.DeactivateThumbnail();
        }

        var generation = ++workspaceController.ThumbnailRefreshGeneration;
        var previews = PhotoPreviews();
        var order = 0;
        foreach (var (entry, _, _) in visibleOrdered)
        {
            _ = entry.LoadThumbnail(previews, ResolveLook, RequestedAIBackend, workspaceController.AiPreference.DeviceID,
                priority: ThumbnailPriority.Visible, generation: generation, orderInBatch: order++);
        }
        foreach (var entry in prefetchOrdered)
        {
            _ = entry.LoadThumbnail(previews, ResolveLook, RequestedAIBackend, workspaceController.AiPreference.DeviceID,
                priority: ThumbnailPriority.Prefetch, generation: generation, orderInBatch: order++);
        }

        workspaceController.VisibleThumbnails.Clear();
        workspaceController.VisibleThumbnails.UnionWith(visible);
        workspaceController.ActiveThumbnails.Clear();
        workspaceController.ActiveThumbnails.UnionWith(active);

        void Visit(DependencyObject node, FrameworkElement viewport, Rect clip)
        {
            if (node is Image { DataContext: LibraryEntry entry } image &&
                VisualTreeHelper.GetParent(image) is FrameworkElement tile && tile.RenderSize.Width > 0)
            {
                var bounds = tile.TransformToAncestor(viewport).TransformBounds(new Rect(tile.RenderSize));
                if (clip.IntersectsWith(bounds) && visible.Add(entry))
                {
                    active.Add(entry);
                    visibleOrdered.Add((entry, bounds.Top, bounds.Left));
                }
            }
            for (var i = 0; i < VisualTreeHelper.GetChildrenCount(node); i++)
                Visit(VisualTreeHelper.GetChild(node, i), viewport, clip);
        }
    }
}
