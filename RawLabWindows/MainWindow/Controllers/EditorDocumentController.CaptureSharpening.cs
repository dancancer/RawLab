namespace RawLab.Windows;

internal sealed partial class EditorDocumentController
{
    private CaptureSharpeningPreferenceStore captureSharpeningPreferenceStore = null!;
    private CaptureSharpeningDefaults captureSharpeningDefaults = new();
    private CaptureSharpeningSettings openBaselineCaptureSharpening = CaptureSharpeningSettings.Default;

    internal CaptureSharpeningSettings OpenBaselineCaptureSharpening
    {
        get => openBaselineCaptureSharpening;
        set => openBaselineCaptureSharpening = value ?? CaptureSharpeningSettings.Default;
    }

    internal CaptureSharpeningPreferenceStore CaptureSharpeningPreferenceStore
    {
        get => captureSharpeningPreferenceStore;
        set
        {
            captureSharpeningPreferenceStore = value ?? throw new ArgumentNullException(nameof(value));
            captureSharpeningDefaults = captureSharpeningPreferenceStore.Read();
        }
    }

    internal CaptureSharpeningDefaults CaptureSharpeningDefaults
    {
        get => captureSharpeningDefaults;
        set
        {
            var normalized = (value ?? new CaptureSharpeningDefaults()).Normalized();
            captureSharpeningDefaults = normalized;
            captureSharpeningPreferenceStore.Save(normalized);
        }
    }

    private void InitCaptureSharpeningPreferences(AppPaths paths)
    {
        captureSharpeningPreferenceStore = new CaptureSharpeningPreferenceStore(paths.CaptureSharpeningPreferencesPath);
        captureSharpeningDefaults = captureSharpeningPreferenceStore.Read();
    }

    private Adjustments PrepareNewPhotoDefaultSettings(string path) =>
        PhotoInput.PrepareDefaultSettings(path, captureSharpeningDefaults);

    internal Adjustments PrepareOpenBaselineDefaultSettings(string path)
    {
        var defaults = PrepareNewPhotoDefaultSettings(path);
        if (!PhotoInput.IsRaster(path) && !PhotoInput.IsX3f(path) && defaults.Processing.SupportsRawFrontEndV4)
            defaults.CaptureSharpening = openBaselineCaptureSharpening;
        return defaults;
    }

    internal static CaptureSharpeningSettings ResolveOpenBaselineCaptureSharpening(
        string path,
        SavedEdit? restored,
        Adjustments candidate,
        CaptureSharpeningSettings configuredDefault)
    {
        if (PhotoInput.IsRaster(path) || PhotoInput.IsX3f(path) || !candidate.Processing.SupportsRawFrontEndV4)
            return CaptureSharpeningSettings.Default;
        if (restored != null)
        {
            var restoredCs = restored.Settings.EffectiveCaptureSharpening;
            if (restoredCs.IsLegacyV4Default || restoredCs.IsLegacyV4SimpleOff)
                return CaptureSharpeningSettings.Default;
        }
        return configuredDefault;
    }
}
