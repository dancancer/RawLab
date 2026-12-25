namespace RawLab.Windows;

/// <summary>识别主体用的模型，每档一个包，各占一个目录，用到哪档下载哪档。</summary>
internal sealed class SubjectMaskModels(IReadOnlyList<AIModelPackageStore> stores)
{
    internal static SubjectMaskModels Create(string root) =>
        new([.. Enum.GetValues<SubjectMaskLevel>().Select(level =>
        {
            var key = SubjectMaskNative.CatalogKey(level) ?? $"unavailable-{(int)level}";
            return new AIModelPackageStore(Path.Combine(root, key), AIModelCatalog.BundledDescriptor(key), resumeDownloads: true);
        })]);

    /// <summary>按档位给出已装好的目录，没有下载的为 null。</summary>
    internal IReadOnlyList<string?> Directories() => [.. stores.Select(store => store.InstalledPackageDirectory())];

    internal ulong DownloadBytes(SubjectMaskLevel level) => stores[(int)level].Descriptor?.ArchiveBytes ?? 0;

    internal Task DownloadAsync(SubjectMaskLevel level, CancellationToken token, Action<AIModelInstallPhase> onProgress) =>
        stores[(int)level].DownloadAndInstallAsync(token, onProgress);

    internal long UsedBytes() => stores.Sum(store => store.UsedBytes());

    internal void Remove()
    {
        foreach (var store in stores) store.RemoveInstalledPackages();
    }
}
