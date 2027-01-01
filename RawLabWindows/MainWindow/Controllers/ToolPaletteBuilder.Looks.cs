using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class ToolPaletteBuilder
{
    private sealed record LookTileArtwork(Image Image, ImageSource? FallbackSource, EditorIcon? FallbackIcon);

    private readonly Dictionary<string, LookTileArtwork> filmArtwork = new(StringComparer.OrdinalIgnoreCase);
    private readonly List<string> orderedFilmIds = [];

    internal IReadOnlyList<string> OrderedFilmIds => orderedFilmIds;

    internal bool SetLookPreview(LookPreviewItemId item, ImageSource? livePreview) =>
        item.Domain == LookPreviewDomain.MasterRecipe
            ? SetMasterRecipePreview(item.ItemId, livePreview)
            : SetFilmPreview(item.ItemId, livePreview);

    internal void ResetLookPreviews(LookPreviewDomain domain)
    {
        if (domain == LookPreviewDomain.MasterRecipe)
            ResetMasterRecipePreviews();
        else
            ResetFilmPreviews();
    }

    internal bool SetMasterRecipePreview(string recipeId, ImageSource? livePreview)
    {
        if (string.IsNullOrEmpty(recipeId) || !recipeArtwork.TryGetValue(recipeId, out var entry))
            return false;
        ApplyTilePreview(entry, livePreview);
        return true;
    }

    internal void ResetMasterRecipePreviews()
    {
        foreach (var entry in recipeArtwork.Values)
            RestoreFallbackArtwork(entry);
    }

    internal bool SetFilmPreview(string filmId, ImageSource? livePreview)
    {
        if (!filmArtwork.TryGetValue(filmId, out var entry))
            return false;
        ApplyTilePreview(entry, livePreview);
        return true;
    }

    internal void ResetFilmPreviews()
    {
        foreach (var entry in filmArtwork.Values)
            RestoreFallbackArtwork(entry);
    }

    internal Image? TryGetMasterRecipeImage(string recipeId) =>
        recipeArtwork.TryGetValue(recipeId, out var entry) ? entry.Image : null;

    internal ImageSource? TryGetMasterRecipeFallbackArtwork(string recipeId) =>
        recipeArtwork.TryGetValue(recipeId, out var entry) ? entry.FallbackSource : null;

    internal Image? TryGetFilmImage(string filmId) =>
        filmArtwork.TryGetValue(filmId, out var entry) ? entry.Image : null;

    internal ImageSource? TryGetFilmFallbackArtwork(string filmId) =>
        filmArtwork.TryGetValue(filmId, out var entry) ? entry.FallbackSource : null;

    private static (LookPreviewFrame Frame, Grid Grid, LookTileArtwork Artwork) CreateLookPreviewBox(
        ImageSource? fallbackSource,
        string fallbackIconKind)
    {
        var grid = new Grid { ClipToBounds = true };
        EditorIcon? fallbackIcon = null;
        if (fallbackSource == null)
        {
            fallbackIcon = new EditorIcon
            {
                Kind = fallbackIconKind,
                Width = LookTileLayout.FallbackIconWidth,
                Height = LookTileLayout.FallbackArtworkSize,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
            grid.Children.Add(fallbackIcon);
        }

        var image = new Image
        {
            Source = fallbackSource,
            Width = LookTileLayout.FallbackArtworkSize,
            Height = LookTileLayout.FallbackArtworkSize,
            Stretch = Stretch.Uniform,
            ClipToBounds = true,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
            Visibility = fallbackSource != null ? Visibility.Visible : Visibility.Collapsed
        };
        RenderOptions.SetBitmapScalingMode(image, BitmapScalingMode.HighQuality);
        grid.Children.Add(image);

        var frame = new LookPreviewFrame { Child = grid };
        return (frame, grid, new LookTileArtwork(image, fallbackSource, fallbackIcon));
    }

    private static void ApplyTilePreview(LookTileArtwork entry, ImageSource? livePreview)
    {
        if (livePreview != null)
        {
            entry.Image.Source = livePreview;
            entry.Image.Width = double.NaN;
            entry.Image.Height = double.NaN;
            entry.Image.HorizontalAlignment = HorizontalAlignment.Stretch;
            entry.Image.VerticalAlignment = VerticalAlignment.Stretch;
            entry.Image.Stretch = Stretch.UniformToFill;
            entry.Image.Visibility = Visibility.Visible;
            if (entry.FallbackIcon != null)
                entry.FallbackIcon.Visibility = Visibility.Collapsed;
        }
        else
        {
            RestoreFallbackArtwork(entry);
        }
    }

    private static void RestoreFallbackArtwork(LookTileArtwork entry)
    {
        entry.Image.Source = entry.FallbackSource;
        entry.Image.Width = LookTileLayout.FallbackArtworkSize;
        entry.Image.Height = LookTileLayout.FallbackArtworkSize;
        entry.Image.HorizontalAlignment = HorizontalAlignment.Center;
        entry.Image.VerticalAlignment = VerticalAlignment.Center;
        entry.Image.Stretch = Stretch.Uniform;
        entry.Image.Visibility = entry.FallbackSource != null ? Visibility.Visible : Visibility.Collapsed;
        if (entry.FallbackIcon != null)
            entry.FallbackIcon.Visibility = entry.FallbackSource == null ? Visibility.Visible : Visibility.Collapsed;
    }

    private static ImageSource? LoadStaticArtwork(string? artworkPath)
    {
        if (string.IsNullOrEmpty(artworkPath) || !File.Exists(artworkPath))
            return null;
        try
        {
            var bitmap = new BitmapImage();
            bitmap.BeginInit();
            bitmap.CacheOption = BitmapCacheOption.OnLoad;
            bitmap.UriSource = new Uri(artworkPath, UriKind.Absolute);
            bitmap.EndInit();
            bitmap.Freeze();
            return bitmap;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException or FormatException or ArgumentException)
        {
            return null;
        }
    }
}
