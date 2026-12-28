namespace RawLab.Windows;

internal sealed partial class EditorDocumentController
{
    /// <summary>设置整份换掉后调用：和换之前相比，照片只有蒙版可能不同。</summary>
    internal bool OnlyMasksChangedFrom(Adjustments previous, string? previousLut) =>
        lut == previousLut && settings.Capture().SameExceptLocalMasks(previous.Capture());

    internal void StopExternalStoreWatcher()
    {
        externalStoreWatcher?.Dispose();
        externalStoreWatcher = null;
    }
}
