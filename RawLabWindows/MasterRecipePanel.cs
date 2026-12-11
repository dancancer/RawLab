using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private string LookTitle => inspectorController.LookTitle(documentController.Settings, documentController.Lut);

    private void BuildMasterRecipes()
    {
        toolPaletteBuilder.BuildMasterRecipes(
            RecipeStrip,
            FindResource,
            recipe =>
            {
                if (documentController.Exporting || !ResolveTransformDraft() ||
                    (recipe == null && documentController.Settings.MasterRecipeID == null)) return;
                if (recipe != null)
                {
                    documentController.Settings.ApplyMasterRecipe(recipe);
                    documentController.Lut = recipe.LutPathForVersion(recipe.SettingsVersion);
                }
                else
                {
                    try { documentController.Settings.ClearMasterRecipe(documentController.File == null || PhotoInput.IsRaw(documentController.File)); }
                    catch (Exception error) { Report(error); return; }
                    documentController.Lut = null;
                }
                MarkEdited();
                RefreshControls();
                Schedule();
            });
    }

    private void MasterRecipeCategoryClicked(object sender, RoutedEventArgs e) =>
        SelectTool(EditorAdjustmentTool.MasterRecipe);
}
