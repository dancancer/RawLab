namespace RawLab.Windows;

internal sealed partial class EditorDocumentController
{
    private CaptureSharpeningPreferenceStore captureSharpeningPreferenceStore = null!;
    private CaptureSharpeningDefaults captureSharpeningDefaults = new();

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
}
