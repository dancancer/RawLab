using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private string LookTitle => inspectorController.LookTitle(documentController.Settings, documentController.Lut);

    private void RefreshMasterRecipePanel(Adjustments settings, string? file, bool effectiveBlocked, bool recipeSelected)
    {
        MasterRecipePanel.Visibility = recipeSelected ? Visibility.Visible : Visibility.Collapsed;
        MasterRecipeCategory.Tag = recipeSelected ? "selected" : null;
        MasterRecipeCategoryRing.Selected = recipeSelected;
        MasterRecipeCategoryRing.Progress = settings.MasterRecipeID == null ? 0 : 1;
        MasterRecipeCategoryRing.InvalidateVisual();
        var isRaw = file == null || PhotoInput.IsRaw(file);
        ApplyRecipeFromOriginalButton.IsEnabled = file != null && !effectiveBlocked && !canvasController.Transform.Active &&
            settings.CanApplyMasterRecipeFromOriginal(isRaw);
        foreach (var pair in toolPaletteBuilder.RecipeButtons)
        {
            var selected = pair.Key == (settings.MasterRecipeID ?? "");
            pair.Value.Tag = selected ? "selected" : null;
            System.Windows.Automation.AutomationProperties.SetItemStatus(pair.Value, selected ? Loc.Text("已应用") : "");
        }
    }

    private void ApplyRecipeFromOriginalClicked(object sender, RoutedEventArgs e) =>
        _ = ApplyMasterRecipeFromOriginal();

    internal bool ApplyMasterRecipeFromOriginal()
    {
        if (documentController.File == null || documentController.Exporting || documentController.Closing ||
            inspectorController.PendingAllReset != null || documentController.Settings.IsHDREditing ||
            !ResolveTransformDraft())
            return false;
        var isRaw = PhotoInput.IsRaw(documentController.File);
        if (!documentController.Settings.ApplyCurrentMasterRecipeFromOriginal(isRaw))
            return false;
        CancelParameterInputs();
        CancelEditGesture();
        documentController.Lut = documentController.Settings.Recipe?.LutPathForVersion(documentController.Settings.MasterRecipeSettingsVersion);
        MarkEdited();
        RefreshControls();
        Schedule();
        return true;
    }

    private void BuildMasterRecipes()
    {
        toolPaletteBuilder.BuildMasterRecipes(
            RecipeStrip,
            FindResource,
            recipe =>
            {
                if (documentController.Exporting || !ResolveTransformDraft() ||
                    (recipe == null && documentController.Settings.MasterRecipeID == null)) return;
                var isRaw = documentController.File == null || PhotoInput.IsRaw(documentController.File);
                if (recipe != null)
                {
                    documentController.Settings.ApplyMasterRecipe(recipe, isRaw);
                    documentController.Lut = recipe.LutPathForVersion(recipe.SettingsVersion);
                }
                else
                {
                    try { documentController.Settings.ClearMasterRecipe(isRaw); }
                    catch (Exception error) { Report(error); return; }
                    documentController.Lut = null;
                }
                MarkEdited();
                RefreshControls();
                Schedule();
            });
        lookPreviews?.ReapplyCachedPreviews(LookPreviewDomain.MasterRecipe);
    }

    private void MasterRecipeCategoryClicked(object sender, RoutedEventArgs e) =>
        SelectTool(EditorAdjustmentTool.MasterRecipe);
}
