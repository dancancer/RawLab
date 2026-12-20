using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace RawLab.Windows;

public partial class AboutWindow : Window
{
    private readonly string currentVersion;
    private readonly Action? openSettings;

    public AboutWindow(string currentVersion, UsageAnalytics? analytics = null, Action? openSettings = null)
    {
        _ = analytics;
        InitializeComponent();
        this.currentVersion = currentVersion;
        this.openSettings = openSettings;
        RefreshVersion();
        Loc.Changed += RefreshVersion;
        Closed += (_, _) => Loc.Changed -= RefreshVersion;
    }

    private void RefreshVersion() => VersionRun.Text = Loc.Format("版本 {0}", currentVersion);

    private void RepositoryClicked(object sender, RoutedEventArgs e) => OpenLink("https://github.com/dancancer/RawLab");

    private void AuthorClicked(object sender, RoutedEventArgs e) =>
        OpenLink("https://www.xiaohongshu.com/user/profile/6474b1560000000010037c8e");

    private void OpenSettingsClicked(object sender, RoutedEventArgs e)
    {
        var callback = openSettings;
        var ownerWindow = Owner as MainWindow;
        Close();
        if (callback != null)
        {
            callback();
        }
        else if (ownerWindow != null)
        {
            ownerWindow.Dispatcher.BeginInvoke(ownerWindow.OpenSettings);
        }
        else
        {
            var dialog = new SettingsWindow(0);
            dialog.ShowDialog();
        }
    }

    private void CloseClicked(object sender, RoutedEventArgs e) => Close();

    private void NoticesClicked(object sender, RoutedEventArgs e)
    {
        var window = BuildNoticesWindow(this);
        window.ShowDialog();
    }

    internal static Window BuildNoticesWindow(Window? owner = null)
    {
        var path = Path.Combine(AppContext.BaseDirectory, "ThirdPartyNotices.md");
        var text = File.Exists(path) ? File.ReadAllText(path) : "";
        var dialog = new Window
        {
            Title = Loc.Text("第三方开源声明"),
            Width = 640,
            Height = 520,
            WindowStartupLocation = owner != null ? WindowStartupLocation.CenterOwner : WindowStartupLocation.CenterScreen,
            Owner = owner,
        };
        dialog.SetResourceReference(StyleProperty, typeof(Window));
        var root = new DockPanel { Margin = new Thickness(16) };
        var close = new Button { Content = Loc.Text("关闭"), IsCancel = true, MinWidth = 80, HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 12, 0, 0) };
        close.Click += (_, _) => dialog.Close();
        DockPanel.SetDock(close, Dock.Bottom);
        root.Children.Add(close);
        var box = new TextBox
        {
            Text = text,
            IsReadOnly = true,
            TextWrapping = TextWrapping.Wrap,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            FontFamily = new FontFamily("Consolas"),
            FontSize = 11.5,
            Padding = new Thickness(10),
        };
        root.Children.Add(box);
        dialog.Content = root;
        return dialog;
    }

    private void OpenLink(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }
        catch (Win32Exception) { MessageBox.Show(this, Loc.Text("无法打开链接，请检查默认浏览器设置。"), "RawLab"); }
    }
}
