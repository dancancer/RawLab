using System.Windows;
using System.Windows.Controls;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void LoadRecentLooks() => inspectorController.LoadRecentLooks();

    private void RecordRecentLook(string? before, string? after)
    {
        if (inspectorController.RecordRecentLook(before, after))
            BuildFilms();
    }

    private void RefreshLookCategories()
    {
        inspectorController.UpdatingLookCategories = true;
        try
        {
            LookCategory.Items.Clear();
            foreach (var category in Enum.GetValues<LookBrowserCategory>())
                LookCategory.Items.Add(new ComboBoxItem { Content = Loc.Text(LookBrowser.Title(category)), Tag = category });
            LookCategory.SelectedIndex = (int)inspectorController.LookCategory;
        }
        finally { inspectorController.UpdatingLookCategories = false; }
    }

    private void LookCategoryChanged(object sender, SelectionChangedEventArgs e)
    {
        if (inspectorController.UpdatingLookCategories || LookCategory.SelectedItem is not ComboBoxItem { Tag: LookBrowserCategory category }) return;
        inspectorController.LookCategory = category;
        BuildFilms();
        RefreshControls();
    }

    private void LookSearchChanged(object sender, TextChangedEventArgs e)
    {
        if (FilmStrip == null) return;
        inspectorController.LookQuery = LookSearch.Text;
        BuildFilms();
        RefreshControls();
    }

    private void ClearLookSearch(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(LookSearch.Text))
        {
            inspectorController.LookCategory = LookBrowserCategory.All;
            RefreshLookCategories();
            BuildFilms();
            RefreshControls();
        }
        else
        {
            LookSearch.Clear();
        }
    }
}
