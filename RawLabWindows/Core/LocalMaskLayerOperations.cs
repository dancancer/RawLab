using System.Globalization;
using System.Text;

namespace RawLab.Windows;

public enum LocalMaskDuplicateFailure
{
    LayerNotFound,
    LayerLimitReached,
    StackBudgetExceeded
}

public sealed record LocalMaskDuplicateResult(
    LocalMaskStackSettings Stack,
    LocalMaskLayer Layer,
    int Index);

/// <summary>蒙版图层复制、副本命名与临时单层隔离逻辑，规则与 Shared/RawLabKit/LocalMaskLayerOperations.swift 一致。</summary>
public static class LocalMaskLayerOperations
{
    /// <summary>清理控制字符与首尾空白，并按 UTF-8 字节上限截断，保证不拆断字符。</summary>
    public static string ClampedName(string raw, int maxBytes = LocalMaskLimits.MaxNameUtf8Bytes)
    {
        if (string.IsNullOrEmpty(raw) || maxBytes <= 0) return "";
        var strippedBuilder = new StringBuilder(raw.Length);
        foreach (var c in raw)
        {
            if (!char.IsControl(c)) strippedBuilder.Append(c);
        }
        var stripped = strippedBuilder.ToString().Trim();
        if (Encoding.UTF8.GetByteCount(stripped) <= maxBytes) return stripped;

        var result = new StringBuilder(stripped.Length);
        var bytes = 0;
        var enumerator = StringInfo.GetTextElementEnumerator(stripped);
        while (enumerator.MoveNext())
        {
            var element = enumerator.GetTextElement();
            var len = Encoding.UTF8.GetByteCount(element);
            if (bytes + len > maxBytes) break;
            result.Append(element);
            bytes += len;
        }
        return result.ToString().Trim();
    }

    /// <summary>生成复制图层名称（例如“主体 副本”、“Subject copy”）；超出长度上限时截断原名，尽量保留后缀。</summary>
    public static string DuplicatedName(
        string baseName,
        string suffix,
        int maxBytes = LocalMaskLimits.MaxNameUtf8Bytes)
    {
        var cleanSuffix = ClampedName(suffix, maxBytes);
        var cleanBase = ClampedName(baseName, maxBytes);
        if (string.IsNullOrEmpty(cleanSuffix)) return cleanBase;
        if (string.IsNullOrEmpty(cleanBase)) return cleanSuffix;
        var joined = $"{cleanBase} {cleanSuffix}";
        if (Encoding.UTF8.GetByteCount(joined) <= maxBytes) return joined;
        var tail = $" {cleanSuffix}";
        var maxBaseBytes = maxBytes - Encoding.UTF8.GetByteCount(tail);
        if (maxBaseBytes <= 0) return cleanSuffix;
        var truncatedBase = ClampedName(cleanBase, maxBaseBytes);
        return string.IsNullOrEmpty(truncatedBase) ? cleanSuffix : truncatedBase + tail;
    }

    /// <summary>按图层编号复制并紧跟原图层插入。</summary>
    public static bool TryDuplicateLayer(
        this LocalMaskStackSettings stack,
        string id,
        bool invert,
        string copySuffix,
        out LocalMaskDuplicateResult? result,
        out LocalMaskDuplicateFailure failure,
        Func<int, string>? fallbackName = null,
        Func<string>? makeId = null)
    {
        if (!string.IsNullOrEmpty(id))
        {
            for (var i = 0; i < stack.Layers.Count; i++)
            {
                if (string.Equals(stack.Layers[i].Id, id, StringComparison.Ordinal))
                    return stack.TryDuplicateLayerAt(i, invert, copySuffix, out result, out failure, fallbackName, makeId);
            }
        }
        result = null;
        failure = LocalMaskDuplicateFailure.LayerNotFound;
        return false;
    }

    /// <summary>按图层索引复制并紧跟原图层插入；invert 为 true 时反转状态取反、局部调整清零、数量重置为 100%。</summary>
    public static bool TryDuplicateLayerAt(
        this LocalMaskStackSettings stack,
        int index,
        bool invert,
        string copySuffix,
        out LocalMaskDuplicateResult? result,
        out LocalMaskDuplicateFailure failure,
        Func<int, string>? fallbackName = null,
        Func<string>? makeId = null)
    {
        result = null;
        if (index < 0 || index >= stack.Layers.Count)
        {
            failure = LocalMaskDuplicateFailure.LayerNotFound;
            return false;
        }
        if (stack.Layers.Count >= LocalMaskLimits.MaxLayers)
        {
            failure = LocalMaskDuplicateFailure.LayerLimitReached;
            return false;
        }

        var nextId = makeId ?? (() => Guid.NewGuid().ToString("N")[..12]);
        var original = stack.Layers[index];
        var newLayerId = nextId();
        var baseName = string.IsNullOrEmpty(original.Name) ? (fallbackName?.Invoke(index) ?? "") : original.Name;
        var duplicatedName = DuplicatedName(baseName, copySuffix);
        var copiedComponents = original.Components.Select(c => c.With(id: nextId())).ToArray();
        var copy = original.With(
            id: newLayerId,
            name: duplicatedName,
            inverted: invert ? !original.Inverted : original.Inverted,
            amount: invert ? 100.0 : original.Amount,
            components: copiedComponents,
            adjustments: invert ? new LocalMaskAdjustments() : original.Adjustments);

        var nextLayers = stack.Layers.ToList();
        var insertIndex = index + 1;
        nextLayers.Insert(insertIndex, copy);
        var nextStack = new LocalMaskStackSettings(nextLayers);
        if (!nextStack.IsValid)
        {
            failure = LocalMaskDuplicateFailure.StackBudgetExceeded;
            return false;
        }

        failure = default;
        result = new LocalMaskDuplicateResult(nextStack, copy, insertIndex);
        return true;
    }

    /// <summary>临时“只看这一层”：仅保留该图层并在预览中当作启用；图层不存在时返回 null。</summary>
    public static LocalMaskStackSettings? IsolatingLayer(this LocalMaskStackSettings stack, string? id)
    {
        if (string.IsNullOrEmpty(id)) return null;
        var layer = stack.Layers.FirstOrDefault(l => string.Equals(l.Id, id, StringComparison.Ordinal));
        return layer == null ? null : new LocalMaskStackSettings([layer.With(enabled: true)]);
    }

    /// <summary>生成“只看这一层”的临时预览参数；保留全部全局调整，HDR 模式或找不到图层时原样返回。</summary>
    public static Adjustments IsolatingMaskLayer(this Adjustments settings, string? id)
    {
        if (settings.IsHDREditing || string.IsNullOrEmpty(id)) return settings;
        if (settings.LocalMasks.IsolatingLayer(id) is not { } isolated) return settings;
        var copy = settings.Clone();
        copy.LocalMasks = isolated;
        return copy;
    }
}
