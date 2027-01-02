using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;

namespace RawLab.Windows;

/// <summary>
/// 三按钮自适应布局：够宽时三者一行；放不下时前两个（选择主体、选择背景）一行、第三个（选择物体）下一行；
/// 再窄时各占一行。所有按钮始终按自然宽度排版，不截断文字。
/// </summary>
internal sealed class ThreeTierButtonPanel : Panel
{
    private const double HorizontalGap = 6;
    private const double VerticalGap = 4;

    protected override Size MeasureOverride(Size availableSize)
    {
        var visible = VisibleChildren();
        if (visible.Count == 0) return default;
        var unconstrained = new Size(double.PositiveInfinity, double.PositiveInfinity);
        foreach (var child in visible) child.Measure(unconstrained);

        var availW = availableSize.Width;
        if (visible.Count == 3)
        {
            var (s0, s1, s2) = (visible[0].DesiredSize, visible[1].DesiredSize, visible[2].DesiredSize);
            var oneRowW = s0.Width + HorizontalGap + s1.Width + HorizontalGap + s2.Width;
            if (double.IsInfinity(availW) || oneRowW <= availW)
                return new Size(oneRowW, Math.Max(s0.Height, Math.Max(s1.Height, s2.Height)));

            var firstTwoW = s0.Width + HorizontalGap + s1.Width;
            if (firstTwoW <= availW)
                return new Size(Math.Max(firstTwoW, s2.Width), Math.Max(s0.Height, s1.Height) + VerticalGap + s2.Height);

            return new Size(
                Math.Max(s0.Width, Math.Max(s1.Width, s2.Width)),
                s0.Height + VerticalGap + s1.Height + VerticalGap + s2.Height);
        }

        var rowW = visible.Sum(c => c.DesiredSize.Width) + HorizontalGap * (visible.Count - 1);
        if (double.IsInfinity(availW) || rowW <= availW)
            return new Size(rowW, visible.Max(c => c.DesiredSize.Height));

        return new Size(
            visible.Max(c => c.DesiredSize.Width),
            visible.Sum(c => c.DesiredSize.Height) + VerticalGap * (visible.Count - 1));
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        var visible = VisibleChildren();
        if (visible.Count == 0) return finalSize;
        var availW = finalSize.Width;

        if (visible.Count == 3)
        {
            var (s0, s1, s2) = (visible[0].DesiredSize, visible[1].DesiredSize, visible[2].DesiredSize);
            var oneRowW = s0.Width + HorizontalGap + s1.Width + HorizontalGap + s2.Width;
            if (oneRowW <= availW)
            {
                visible[0].Arrange(new Rect(0, 0, s0.Width, s0.Height));
                visible[1].Arrange(new Rect(s0.Width + HorizontalGap, 0, s1.Width, s1.Height));
                visible[2].Arrange(new Rect(s0.Width + HorizontalGap + s1.Width + HorizontalGap, 0, s2.Width, s2.Height));
                return finalSize;
            }

            var firstTwoW = s0.Width + HorizontalGap + s1.Width;
            if (firstTwoW <= availW)
            {
                visible[0].Arrange(new Rect(0, 0, s0.Width, s0.Height));
                visible[1].Arrange(new Rect(s0.Width + HorizontalGap, 0, s1.Width, s1.Height));
                visible[2].Arrange(new Rect(0, Math.Max(s0.Height, s1.Height) + VerticalGap, s2.Width, s2.Height));
                return finalSize;
            }

            var y = 0.0;
            foreach (var child in visible)
            {
                child.Arrange(new Rect(0, y, child.DesiredSize.Width, child.DesiredSize.Height));
                y += child.DesiredSize.Height + VerticalGap;
            }
            return finalSize;
        }

        var totalW = visible.Sum(c => c.DesiredSize.Width) + HorizontalGap * (visible.Count - 1);
        if (totalW <= availW)
        {
            var x = 0.0;
            foreach (var child in visible)
            {
                child.Arrange(new Rect(x, 0, child.DesiredSize.Width, child.DesiredSize.Height));
                x += child.DesiredSize.Width + HorizontalGap;
            }
            return finalSize;
        }

        var cy = 0.0;
        foreach (var child in visible)
        {
            child.Arrange(new Rect(0, cy, child.DesiredSize.Width, child.DesiredSize.Height));
            cy += child.DesiredSize.Height + VerticalGap;
        }
        return finalSize;
    }

    private List<UIElement> VisibleChildren()
    {
        var list = new List<UIElement>(InternalChildren.Count);
        foreach (UIElement child in InternalChildren)
        {
            if (child.Visibility != Visibility.Collapsed) list.Add(child);
        }
        return list;
    }
}

/// <summary>
/// 蒙版类型按钮的自适应网格：放得下时三列，放不下时降为两列；若个别长标签在两列里仍放不下，
/// 该按钮独占一行，其余仍保持两列，保证所有语言在任意宽度下不截断且不浪费纵向空间。
/// </summary>
internal sealed class AdaptiveButtonGrid : Panel
{
    private const double HorizontalGap = 4;
    private const double VerticalGap = 4;

    internal int ResolvedColumns { get; private set; } = 3;

    private List<List<UIElement>> BuildRows(double availableWidth, double maxChildWidth, out int columns)
    {
        var rows = new List<List<UIElement>>();
        if (InternalChildren.Count == 0)
        {
            columns = 3;
            return rows;
        }
        if (double.IsInfinity(availableWidth) || maxChildWidth <= 0 ||
            3 * maxChildWidth + 2 * HorizontalGap <= availableWidth)
        {
            columns = 3;
            for (var i = 0; i < InternalChildren.Count; i += 3)
            {
                var row = new List<UIElement>(3);
                for (var j = 0; j < 3 && i + j < InternalChildren.Count; j++)
                    row.Add(InternalChildren[i + j]);
                rows.Add(row);
            }
            return rows;
        }

        columns = 2;
        var col2W = (availableWidth - HorizontalGap) / 2.0;
        List<UIElement>? pending = null;
        foreach (UIElement child in InternalChildren)
        {
            if (child.DesiredSize.Width > col2W)
            {
                if (pending != null)
                {
                    rows.Add(pending);
                    pending = null;
                }
                rows.Add([child]);
            }
            else
            {
                pending ??= new List<UIElement>(2);
                pending.Add(child);
                if (pending.Count == 2)
                {
                    rows.Add(pending);
                    pending = null;
                }
            }
        }
        if (pending != null) rows.Add(pending);
        return rows;
    }

    protected override Size MeasureOverride(Size availableSize)
    {
        if (InternalChildren.Count == 0) return default;
        var unconstrained = new Size(double.PositiveInfinity, double.PositiveInfinity);
        double maxW = 0, maxH = 0;
        foreach (UIElement child in InternalChildren)
        {
            child.Measure(unconstrained);
            if (child.DesiredSize.Width > maxW) maxW = child.DesiredSize.Width;
            if (child.DesiredSize.Height > maxH) maxH = child.DesiredSize.Height;
        }
        var rows = BuildRows(availableSize.Width, maxW, out var cols);
        ResolvedColumns = cols;
        var totalH = rows.Count * maxH + Math.Max(0, rows.Count - 1) * VerticalGap;
        var minW = cols == 3 ? 3 * maxW + 2 * HorizontalGap : maxW;
        var targetW = double.IsInfinity(availableSize.Width) ? minW : Math.Max(availableSize.Width, maxW);
        return new Size(targetW, totalH);
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        if (InternalChildren.Count == 0) return finalSize;
        double maxW = 0, maxH = 0;
        foreach (UIElement child in InternalChildren)
        {
            if (child.DesiredSize.Width > maxW) maxW = child.DesiredSize.Width;
            if (child.DesiredSize.Height > maxH) maxH = child.DesiredSize.Height;
        }
        var rows = BuildRows(finalSize.Width, maxW, out var cols);
        ResolvedColumns = cols;
        var colW = (finalSize.Width - HorizontalGap * (cols - 1)) / cols;
        var y = 0.0;
        foreach (var row in rows)
        {
            if (row.Count == 1 && row[0].DesiredSize.Width > colW)
            {
                row[0].Arrange(new Rect(0, y, Math.Max(finalSize.Width, row[0].DesiredSize.Width), maxH));
            }
            else
            {
                for (var c = 0; c < row.Count; c++)
                    row[c].Arrange(new Rect(c * (colW + HorizontalGap), y, Math.Max(colW, row[c].DesiredSize.Width), maxH));
            }
            y += maxH + VerticalGap;
        }
        return finalSize;
    }
}

/// <summary>图层行“⋯”菜单、右键菜单以及“只看这一层”的横幅与行标记。</summary>
public sealed partial class MaskPanel
{
    private static readonly Brush IsolationBannerBackground = FrozenBrush(Color.FromArgb(40, 245, 158, 11));
    private static readonly Brush IsolationBannerBorder = FrozenBrush(Color.FromArgb(145, 245, 158, 11));
    private static readonly Brush IsolationBadgeBackground = FrozenBrush(Color.FromArgb(56, 245, 158, 11));
    private static readonly Brush IsolationBadgeBorder = FrozenBrush(Color.FromArgb(170, 245, 158, 11));

    private readonly Border isolationBanner = new()
    {
        Margin = new Thickness(0, 0, 0, 6),
        Padding = new Thickness(8, 6, 8, 6),
        CornerRadius = new CornerRadius(6),
        BorderThickness = new Thickness(1),
        Background = IsolationBannerBackground,
        BorderBrush = IsolationBannerBorder,
        Visibility = Visibility.Collapsed
    };
    private readonly TextBlock isolationBannerText = new()
    {
        TextWrapping = TextWrapping.Wrap,
        FontSize = 11.5,
        VerticalAlignment = VerticalAlignment.Center
    };
    private readonly Button isolationShowAllButton = new()
    {
        Padding = new Thickness(8, 2, 8, 2),
        Margin = new Thickness(8, 0, 0, 0),
        VerticalAlignment = VerticalAlignment.Center
    };

    private string? isolatedLayerId;
    private bool canDuplicateLayer = true;
    private string? duplicateDisabledReason;

    internal event Action<int, bool>? DuplicateLayerRequested;
    internal event Action<string>? ToggleIsolateLayerRequested;
    internal event Action? ExitIsolationRequested;

    private static SolidColorBrush FrozenBrush(Color color)
    {
        var brush = new SolidColorBrush(color);
        brush.Freeze();
        return brush;
    }

    private Border BuildIsolationBanner()
    {
        AutomationProperties.SetAutomationId(isolationBanner, "mask.isolate.banner");
        AutomationProperties.SetAutomationId(isolationBannerText, "mask.isolate.bannerText");
        AutomationProperties.SetAutomationId(isolationShowAllButton, "mask.isolate.showAll");
        isolationShowAllButton.Click += (_, _) => ExitIsolationRequested?.Invoke();

        var dock = new DockPanel();
        DockPanel.SetDock(isolationShowAllButton, Dock.Right);
        dock.Children.Add(isolationShowAllButton);
        dock.Children.Add(isolationBannerText);
        isolationBanner.Child = dock;
        return isolationBanner;
    }

    internal void SetLayerActionState(string? activeIsolatedLayerId, bool canDuplicate, string? duplicateReason)
    {
        var changed = !string.Equals(isolatedLayerId, activeIsolatedLayerId, StringComparison.Ordinal) ||
            canDuplicateLayer != canDuplicate ||
            !string.Equals(duplicateDisabledReason, duplicateReason, StringComparison.Ordinal);
        isolatedLayerId = activeIsolatedLayerId;
        canDuplicateLayer = canDuplicate;
        duplicateDisabledReason = duplicateReason;
        if (changed && !refreshing)
            Refresh(stack, sourceIdentity, isHdr);
    }

    internal void SelectLayerAndComponentSilently(int layerIndex, int componentIndex)
    {
        selectedLayerIndex = layerIndex;
        selectedComponentIndex = componentIndex;
    }

    private bool IsLayerIsolated(LocalMaskLayer layer) =>
        !isHdr && !string.IsNullOrEmpty(isolatedLayerId) &&
        string.Equals(layer.Id, isolatedLayerId, StringComparison.Ordinal);

    private bool HasActiveIsolation =>
        !isHdr && !string.IsNullOrEmpty(isolatedLayerId) &&
        stack.Layers.Any(l => string.Equals(l.Id, isolatedLayerId, StringComparison.Ordinal));

    private string DisplayLayerName(LocalMaskLayer layer, int index) =>
        string.IsNullOrEmpty(layer.Name) ? Loc.Format("图层 {0}", index + 1) : layer.Name;

    private void LocalizeLayerActions()
    {
        isolationShowAllButton.Content = Loc.Text("显示全部");
        RefreshIsolationBanner();
    }

    private void RefreshIsolationBanner()
    {
        if (isHdr || string.IsNullOrEmpty(isolatedLayerId))
        {
            isolationBanner.Visibility = Visibility.Collapsed;
            return;
        }
        var idx = -1;
        for (var i = 0; i < stack.Layers.Count; i++)
        {
            if (string.Equals(stack.Layers[i].Id, isolatedLayerId, StringComparison.Ordinal))
            {
                idx = i;
                break;
            }
        }
        if (idx < 0)
        {
            isolationBanner.Visibility = Visibility.Collapsed;
            return;
        }
        isolationBannerText.Text = Loc.Format("只显示“{0}”这一层的效果", DisplayLayerName(stack.Layers[idx], idx));
        isolationShowAllButton.Content = Loc.Text("显示全部");
        isolationBanner.Visibility = Visibility.Visible;
    }

    internal ContextMenu BuildLayerContextMenu(LocalMaskLayer layer, int index)
    {
        var menu = new ContextMenu();
        var allowDuplicate = !isHdr && canDuplicateLayer && stack.Layers.Count < LocalMaskLimits.MaxLayers;
        var reason = isHdr
            ? Loc.Text("HDR 模式暂不支持局部蒙版与污点修复")
            : stack.Layers.Count >= LocalMaskLimits.MaxLayers
                ? Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。")
                : duplicateDisabledReason;

        var dupItem = new MenuItem
        {
            Header = Loc.Text("复制图层"),
            IsEnabled = allowDuplicate,
            ToolTip = allowDuplicate ? null : reason
        };
        ToolTipService.SetShowOnDisabled(dupItem, true);
        AutomationProperties.SetAutomationId(dupItem, $"mask.layer.duplicate.{index}");
        dupItem.Click += (_, _) => DuplicateLayerRequested?.Invoke(index, false);

        var dupInvertItem = new MenuItem
        {
            Header = Loc.Text("复制并反转"),
            IsEnabled = allowDuplicate,
            ToolTip = allowDuplicate ? null : reason
        };
        ToolTipService.SetShowOnDisabled(dupInvertItem, true);
        AutomationProperties.SetAutomationId(dupInvertItem, $"mask.layer.duplicateInvert.{index}");
        dupInvertItem.Click += (_, _) => DuplicateLayerRequested?.Invoke(index, true);

        var isolated = IsLayerIsolated(layer);
        var canIsolate = !isHdr && !string.IsNullOrEmpty(layer.Id);
        var isolateItem = new MenuItem
        {
            Header = Loc.Text("只看这一层"),
            IsCheckable = true,
            IsChecked = isolated,
            IsEnabled = canIsolate,
            ToolTip = isHdr ? Loc.Text("HDR 模式暂不支持局部蒙版与污点修复") : null
        };
        ToolTipService.SetShowOnDisabled(isolateItem, true);
        AutomationProperties.SetAutomationId(isolateItem, $"mask.layer.isolate.{index}");
        isolateItem.Click += (_, _) => ToggleIsolateLayerRequested?.Invoke(layer.Id);

        menu.Items.Add(dupItem);
        menu.Items.Add(dupInvertItem);
        menu.Items.Add(new Separator());
        menu.Items.Add(isolateItem);
        return menu;
    }

    private Button CreateMoreLayerActionsButton(LocalMaskLayer layer, int index)
    {
        var moreLabel = Loc.Text("更多图层操作");
        var moreBtn = new Button
        {
            Content = "⋯",
            Padding = new Thickness(5, 1, 5, 1),
            Margin = new Thickness(2, 0, 0, 0),
            IsEnabled = !isHdr,
            ToolTip = isHdr ? Loc.Text("HDR 模式暂不支持局部蒙版与污点修复") : moreLabel
        };
        ToolTipService.SetShowOnDisabled(moreBtn, true);
        AutomationProperties.SetName(moreBtn, moreLabel);
        AutomationProperties.SetAutomationId(moreBtn, $"mask.layer.more.{index}");
        moreBtn.Click += (_, e) =>
        {
            e.Handled = true;
            var menu = BuildLayerContextMenu(layer, index);
            menu.PlacementTarget = moreBtn;
            menu.Placement = PlacementMode.Bottom;
            moreBtn.ContextMenu = menu;
            menu.IsOpen = true;
        };
        return moreBtn;
    }

    private UIElement CreateIsolatedBadge(int index)
    {
        var badge = new Border
        {
            Margin = new Thickness(6, 0, 0, 0),
            Padding = new Thickness(5, 1, 5, 1),
            CornerRadius = new CornerRadius(3),
            BorderThickness = new Thickness(1),
            Background = IsolationBadgeBackground,
            BorderBrush = IsolationBadgeBorder,
            VerticalAlignment = VerticalAlignment.Center,
            ToolTip = Loc.Text("只看这一层"),
            Child = new TextBlock
            {
                Text = Loc.Text("只看这一层"),
                FontSize = 10,
                VerticalAlignment = VerticalAlignment.Center
            }
        };
        AutomationProperties.SetAutomationId(badge, $"mask.layer.isolatedBadge.{index}");
        return badge;
    }

    private void ApplyLayerRowIsolationAndMenu(Border row, LocalMaskLayer layer, int index, bool selected)
    {
        var isolated = IsLayerIsolated(layer);
        var dimmed = HasActiveIsolation && !isolated;
        row.Opacity = dimmed ? 0.52 : 1.0;
        if (isolated && !selected)
        {
            row.Background = IsolationBannerBackground;
            row.BorderBrush = IsolationBannerBorder;
        }
        AutomationProperties.SetAutomationId(row, $"mask.layer.row.{index}");
        row.ContextMenu = BuildLayerContextMenu(layer, index);
        row.ContextMenuOpening += (_, _) => row.ContextMenu = BuildLayerContextMenu(layer, index);
    }
}
