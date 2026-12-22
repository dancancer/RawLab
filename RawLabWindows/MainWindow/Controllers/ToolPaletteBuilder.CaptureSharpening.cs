using System.Collections;
using System.Windows;

namespace RawLab.Windows;

internal sealed partial class ToolPaletteBuilder
{
    private FrameworkElement? captureSharpeningCard;
    private bool captureSharpeningCardEligible;

    internal void SetCaptureSharpeningCard(FrameworkElement? card) =>
        captureSharpeningCard = card;

    internal void SetCaptureSharpeningCardEligible(bool eligible) =>
        captureSharpeningCardEligible = eligible;

    private void InsertCaptureSharpeningBeforeDenoise(IList target, EditorAdjustmentTool tool)
    {
        if (tool != EditorAdjustmentTool.Denoise || captureSharpeningCard == null)
            return;
        if (target is System.Windows.Controls.UIElementCollection && captureSharpeningCard.Parent != null)
            DetachFromParent(captureSharpeningCard);
        if (!target.Contains(captureSharpeningCard))
            target.Add(captureSharpeningCard);
    }

    private void AppendGroupHeaderAccessoryMulti(
        IList<UIElement> desired,
        EditorAdjustmentGroup group,
        bool hdrEditing,
        FrameworkElement hdrLookPanel,
        FrameworkElement lookStrengthRow)
    {
        if (group == EditorAdjustmentGroup.Looks)
        {
            if (hdrEditing)
            {
                hdrLookPanel.Visibility = Visibility.Visible;
                desired.Add(hdrLookPanel);
            }
            else
            {
                lookStrengthRow.Visibility = Visibility.Visible;
                desired.Add(lookStrengthRow);
            }
        }
        else if (group == EditorAdjustmentGroup.Detail && captureSharpeningCard != null && captureSharpeningCardEligible)
        {
            captureSharpeningCard.Visibility = Visibility.Visible;
            desired.Add(captureSharpeningCard);
        }
    }

    private void SyncCaptureSharpeningMultiVisibility(bool detailExpanded)
    {
        if (captureSharpeningCard == null) return;
        captureSharpeningCard.Visibility = detailExpanded && captureSharpeningCardEligible
            ? Visibility.Visible
            : Visibility.Collapsed;
    }

    private void SyncCaptureSharpeningExclusiveVisibility(
        EditorAdjustmentGroup? expandedGroup,
        bool quickVisible,
        bool isLocalCategoryActive)
    {
        if (captureSharpeningCard == null) return;
        var visible = captureSharpeningCardEligible &&
            expandedGroup == EditorAdjustmentGroup.Detail &&
            !quickVisible &&
            !isLocalCategoryActive;
        captureSharpeningCard.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
    }
}
