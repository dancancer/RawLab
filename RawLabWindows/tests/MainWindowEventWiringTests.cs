using System.IO;
using System.Reflection;
using System.Xml.Linq;
using Xunit;

namespace RawLab.Windows.Tests;

/// <summary>
/// 面板的事件没人接时，编译和其余测试照样通过，用户却怎么拖照片都不变（0.18.0 至 0.20.0 的曲线面板）。
/// 开窗口的测试只在虚拟机上跑，所以这里只核对源码和类型，让每次线上检查都跑得到。
/// </summary>
[Trait("Category", "Model")]
public sealed class MainWindowEventWiringTests
{
    [Fact]
    public void MainWindowListensToEveryEventOfItsPanels()
    {
        var folder = Path.Combine(TestInputs.Repo(), "RawLabWindows", "MainWindow");
        var code = string.Join('\n', Directory.EnumerateFiles(folder, "*.cs").Select(File.ReadAllText));
        const string NamespacePrefix = "clr-namespace:";
        XNamespace xaml = "http://schemas.microsoft.com/winfx/2006/xaml";
        var checkedEvents = 0;
        var missing = new List<string>();

        foreach (var element in XDocument.Load(Path.Combine(folder, "MainWindow.xaml")).Descendants())
        {
            var name = (string?)element.Attribute(xaml + "Name");
            if (name == null || !element.Name.NamespaceName.StartsWith(NamespacePrefix, StringComparison.Ordinal)) continue;

            var typeName = element.Name.NamespaceName[NamespacePrefix.Length..].Split(';')[0] + "." + element.Name.LocalName;
            var type = typeof(MainWindow).Assembly.GetType(typeName, throwOnError: true)!;
            // 两块画布共用一个类，对照用的那块只接它用得到的事件。
            if (type == typeof(PhotoCanvas)) continue;

            foreach (var ev in type.GetEvents(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic))
            {
                if (ev.DeclaringType!.Assembly != type.Assembly) continue;
                // 所有数字行都有这个事件，只有锐化的“蒙版”需要按住 Alt 看预览。
                if (ev.Name == nameof(ParameterRow.AltDraggingChanged) && name != "SharpenMaskingRow") continue;
                checkedEvents++;
                if (!code.Contains($"{name}.{ev.Name} +=", StringComparison.Ordinal)) missing.Add($"{name}.{ev.Name}");
            }
        }

        Assert.True(checkedEvents >= 70, $"Expected at least 70 panel events, found {checkedEvents}.");
        Assert.True(missing.Count == 0, "Nobody listens to: " + string.Join(", ", missing));
    }
}
