using System.Text.Json;

namespace RawLab.Windows;

public sealed partial class AdjustmentPayload
{
    internal static Dictionary<string, object?> SerializeRecipeContext(AdjustmentRecipeContext recipe)
    {
        var obj = new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["id"] = recipe.ID,
            ["strength"] = recipe.Strength,
            ["settings_version"] = recipe.SettingsVersion
        };
        if (recipe.RecipeOverlay is { } ov)
            obj["recipe_overlay"] = ov.ToCanonicalJsonObject();
        return obj;
    }

    private static AdjustmentRecipeContext ParseRecipeContext(JsonElement r)
    {
        Keys(r, "id", "strength", "settings_version", "recipe_overlay");
        RecipeOverlay? overlay = null;
        if (r.TryGetProperty("recipe_overlay", out var ovEl) && ovEl.ValueKind != JsonValueKind.Null)
            overlay = RecipeOverlay.ParseCanonical(ovEl);
        return new(
            r.GetProperty("id").GetString()!,
            r.GetProperty("strength").GetDouble(),
            r.GetProperty("settings_version").GetInt32(),
            overlay);
    }

    private void ValidateRecipeContext(AdjustmentRecipeContext recipe)
    {
        if (string.IsNullOrEmpty(recipe.ID) || !double.IsFinite(recipe.Strength) ||
            recipe.Strength is < 0 or > 2 || recipe.SettingsVersion is not (2 or 3 or 4 or 5 or 6))
            throw Invalid("recipe");
        if (recipe.SettingsVersion >= 6)
        {
            if (recipe.RecipeOverlay is not { } ov || !string.Equals(ov.Id, recipe.ID, StringComparison.Ordinal))
                throw Invalid("recipe.recipe_overlay");
            try { ov.Validate(); } catch (System.IO.InvalidDataException) { throw Invalid("recipe.recipe_overlay"); }
        }
        else if (recipe.RecipeOverlay != null)
        {
            throw Invalid("recipe.recipe_overlay");
        }
        if (Number(this[AdjustmentField.Strength]) is { } strength && strength != recipe.Strength)
            throw Invalid("recipe.strength");
    }
}
