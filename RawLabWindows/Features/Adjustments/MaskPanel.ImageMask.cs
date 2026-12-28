using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

/// <summary>选中图像蒙版时的羽化和手动修改，以及画笔、图层开关旁边的说明。</summary>
public sealed partial class MaskPanel
{
    private readonly StackPanel imageMaskSection = new();
    private readonly ParameterRow imageMaskFeatherRow = new();
    private readonly TextBlock imageMaskPaintTitle = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 8, 0, 2) };
    private readonly TextBlock imageMaskPaintHint = Note("mask.raster.hint");
    private readonly TextBlock imageMaskFullNote = Note("mask.raster.brushFull");
    private readonly TextBlock brushEraseNote = Note("mask.brush.eraseHint");
    private readonly DockPanel layerOffNotice = new() { Margin = new Thickness(0, 0, 0, 6) };
    private readonly TextBlock layerOffText = Note("mask.layerOff");
    private readonly Button layerOnButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(8, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };

    private static TextBlock Note(string automationId)
    {
        var note = new TextBlock { TextWrapping = TextWrapping.Wrap, FontSize = 11, Margin = new Thickness(0, 2, 0, 4), VerticalAlignment = VerticalAlignment.Center };
        note.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        AutomationProperties.SetAutomationId(note, automationId);
        return note;
    }

    private StackPanel BuildImageMaskSection()
    {
        imageMaskFeatherRow.Changed += (value, interactive) => UpdateImageMaskFeather(value, commit: !interactive);
        AutomationProperties.SetAutomationId(imageMaskFeatherRow, "mask.raster.feather");
        BrushToolChanged += RefreshBrushNotes;
        imageMaskSection.Children.Add(imageMaskFeatherRow);
        imageMaskSection.Children.Add(imageMaskPaintTitle);
        imageMaskSection.Children.Add(imageMaskPaintHint);
        imageMaskSection.Children.Add(imageMaskFullNote);
        brushSection.Children.Insert(brushSection.Children.IndexOf(brushStrokeList), brushEraseNote);
        return imageMaskSection;
    }

    private DockPanel BuildLayerOffNotice()
    {
        AutomationProperties.SetAutomationId(layerOnButton, "mask.layerOn");
        layerOnButton.Click += (_, _) => UpdateLayer(l => l.With(enabled: true), commit: true);
        DockPanel.SetDock(layerOnButton, Dock.Right);
        layerOffNotice.Children.Add(layerOnButton);
        layerOffNotice.Children.Add(layerOffText);
        return layerOffNotice;
    }

    private void LocalizeImageMask()
    {
        imageMaskPaintTitle.Text = Loc.Text("手动修改选区");
        imageMaskPaintHint.Text = Loc.Text("在照片上涂抹即可修改选区：绘制会加入，擦除会去掉。");
        imageMaskFullNote.Text = Loc.Text("手动笔画已达上限。请先删除不需要的画笔组件。");
        brushEraseNote.Text = Loc.Text("这里只擦除此画笔画过的区域。要擦除自动选区，请先选中图像蒙版组件。");
        layerOffText.Text = Loc.Text("此图层已停用，调整不会生效。");
        layerOnButton.Content = Loc.Text("启用");
    }

    private void RefreshBrushNotes()
    {
        var kind = CurrentComponent?.Kind;
        imageMaskFullNote.Visibility = Shown(kind == LocalMaskComponentKind.Raster &&
            LocalMaskBrushTarget.IsFull(stack, selectedLayerIndex, ActiveBrushErase));
        brushEraseNote.Visibility = Shown(kind == LocalMaskComponentKind.Brush && ActiveBrushErase &&
            CurrentLayer!.Components.Any(c => c.Kind == LocalMaskComponentKind.Raster));
    }

    private static Visibility Shown(bool visible) => visible ? Visibility.Visible : Visibility.Collapsed;
}
