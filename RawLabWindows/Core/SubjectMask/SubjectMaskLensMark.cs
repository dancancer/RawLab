namespace RawLab.Windows;

/// <summary>
/// 畸变校正会移动画面内容，而冻结的蒙版不跟着动，主体边缘可能错开。生成蒙版时的镜头设置记在 source 末尾，
/// 跟着蒙版复制、保存和撤销；与现在的不同就提醒重新选择。
/// </summary>
internal static class SubjectMaskLensMark
{
    private const string Prefix = ";lens=";

    internal static string Of(Adjustments settings, string path) =>
        SubjectMaskNative.LensMark(settings.Lens, !PhotoInput.IsRaster(path) && !PhotoInput.IsNormalX3f(path, settings));

    /// <summary>没有记录的蒙版无从判断，不参与；只要有一个蒙版与当前镜头设置相符就不提醒。</summary>
    internal static bool IsMisaligned(LocalMaskStackSettings stack, string mark)
    {
        var made = Marks(stack).ToList();
        return made.Count > 0 && !made.Contains(mark);
    }

    /// <summary>加上记录后 source 超出长度上限时保持原样：蒙版本身可用，只是以后不再提醒。</summary>
    internal static LocalMaskRasterParams AddTo(LocalMaskRasterParams raster, string mark)
    {
        var marked = new LocalMaskRasterParams(raster.Width, raster.Height, raster.Data, raster.Source + mark, raster.Feather);
        return marked.IsValid ? marked : raster;
    }

    internal static bool HasMark(LocalMaskStackSettings stack) => Marks(stack).Any();

    private static IEnumerable<string> Marks(LocalMaskStackSettings stack)
    {
        foreach (var source in stack.Layers.SelectMany(l => l.Components).Select(c => c.Raster?.Source))
        {
            var start = source?.LastIndexOf(Prefix, StringComparison.Ordinal) ?? -1;
            if (start < 0) continue;
            // 别的工具也可能写出相似的 source，格式不完全相符的不当作记录。
            var value = source![(start + Prefix.Length)..];
            if (value == "off" || (value.Length == 8 && value.All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f')))
                yield return source[start..];
        }
    }
}
