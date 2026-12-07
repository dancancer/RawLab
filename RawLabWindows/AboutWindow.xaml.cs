using System.ComponentModel;
using System.Diagnostics;
using System.Windows;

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

    private void OpenLink(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }
        catch (Win32Exception) { MessageBox.Show(this, Loc.Text("无法打开链接，请检查默认浏览器设置。"), "RawLab"); }
    }
}
