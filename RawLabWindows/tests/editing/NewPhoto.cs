namespace RawLab.Windows.Tests;

/// <summary>没有编辑记录的 RAW 打开时的样子；空白的 <see cref="Adjustments"/> 不带默认彩色降噪，会被当成改过。</summary>
internal static class NewPhoto
{
    internal static Adjustments Raw() => new() { Denoise = DenoiseSettings.Baseline(ProcessingIdentity.Current.Version, "photo.arw") };
}
