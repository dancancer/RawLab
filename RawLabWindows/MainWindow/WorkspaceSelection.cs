using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void ForgetSelectionRange() => workspaceController.ForgetSelectionRange();

    private void WorkspacePhotoOpened()
    {
        workspaceController.SyncFolderPhotoOrder();
        RefreshPhotoMarks();
    }

    private void RefreshPhotoMarks()
    {
        workspaceController.RefreshPhotoMarks(documentController.File);
        RefreshSelectionCount();
    }

    private void RefreshSelectionCount()
    {
        var count = workspaceController.WorkspaceSelection.Marks.Count;
        SelectionActions.Visibility = count == 0 ? Visibility.Collapsed : Visibility.Visible;
        SelectionActions.IsEnabled = !CollectionBusy;
        WorkspaceSelectionCount.Text = Loc.Format("已选 {0} 张", count);
    }

    private async void PhotoSelected(object sender, RoutedEventArgs e)
    {
        if (sender is not Button { DataContext: LibraryEntry entry } ||
            documentController.Exporting || documentController.Closing || UpdateInstallationActive) return;
        if (workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection)
        {
            workspaceController.WorkspaceSelection.Toggle(
                entry.Path,
                workspaceController.FolderPhotoOrder,
                (Keyboard.Modifiers & ModifierKeys.Shift) != 0);
            RefreshPhotoMarks();
        }
        else
        {
            CancelParameterInputs();
            CancelViewingInput();
            if (!ResolveTransformDraft() || !await FlushSaveEditsOrConfirmSwitchPhotoAsync()) return;
            if (documentController.Exporting || documentController.Closing || UpdateInstallationActive) return;
            OpenFile(entry.Path, entry.Thumbnail);
        }
    }

    private async void PhotoTilePressed(object sender, MouseButtonEventArgs e)
    {
        if (workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Selection || e.ClickCount != 2 ||
            sender is not Button { DataContext: LibraryEntry entry } ||
            documentController.Exporting || documentController.Closing || UpdateInstallationActive) return;
        e.Handled = true;
        workspaceController.WorkspaceSelection.BeforeOpening(entry.Path);
        RefreshPhotoMarks();
        CancelParameterInputs();
        CancelViewingInput();
        if (!ResolveTransformDraft() || !await FlushSaveEditsOrConfirmSwitchPhotoAsync()) return;
        if (documentController.Exporting || documentController.Closing || UpdateInstallationActive) return;
        OpenFile(entry.Path, entry.Thumbnail);
    }

    private async void OpenLibraryPhotoClicked(object sender, RoutedEventArgs e)
    {
        if (ResolveContextEntry(sender) is { IsFolder: false } photo)
        {
            CancelParameterInputs();
            CancelViewingInput();
            if (!ResolveTransformDraft() || !await FlushSaveEditsOrConfirmSwitchPhotoAsync()) return;
            if (documentController.Exporting || documentController.Closing || UpdateInstallationActive) return;
            OpenFile(photo.Path, photo.Thumbnail);
        }
    }

    private void ClearWorkspaceSelectionClicked(object sender, RoutedEventArgs e)
    {
        workspaceController.WorkspaceSelection.Clear();
        RefreshPhotoMarks();
    }

    private void AddWorkspaceSelectionClicked(object sender, RoutedEventArgs e)
    {
        if (CollectionBusy || workspaceController.WorkspaceSelection.Marks.Count == 0 ||
            !CommitCollectionInputs() || !ResolveTransformDraft() || !SaveEdits()) return;
        AddCollectionPhotos(workspaceController.WorkspaceSelection.Marks);
        var accepted = Collection.Photos.Where(photo =>
            workspaceController.WorkspaceSelection.Marks.Contains(photo.Path) &&
            !Collection.Failures.ContainsKey(photo.ID)).ToArray();
        foreach (var photo in accepted) Collection.Select(photo.ID, true);
        workspaceController.WorkspaceSelection.Remove(accepted.Select(photo => photo.Path));
        RefreshPhotoMarks();
        Collection.ReturnToCollection();
        ShowCollection();
    }
}
