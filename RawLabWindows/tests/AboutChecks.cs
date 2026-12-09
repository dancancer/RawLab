using System.IO;
using System.Net.Http;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Controls;
using System.Windows.Documents;
using TextRun = System.Windows.Documents.Run;
using System.Windows.Threading;
using RawLab.Windows;

internal static class AboutChecks
{
    private const string RumPrivacyKey =
        "开启后，由阿里云处理功能使用次数，数据存储在中国大陆；SDK 可能采集设备标识、设备与系统信息、网络/IP、地区及会话信息。不采集照片、预览、文件名、路径、EXIF 或 AI 内容。关闭后停止新采集，已发出的请求无法撤回。";
    private const string RumInstallIdKey =
        "为统计活跃设备数，应用会在本机保存一个随机生成的安装标识，不含个人信息；关闭统计时一并删除。";

    internal static void Run(Action<bool, string> check)
    {
        // Startup can recover an existing batch and clean its temporary exports. Use a clean test account.
        if (File.Exists(Path.Combine(BatchJournal.DefaultDirectory, "job.json")))
            throw new InvalidOperationException("Run --about with no saved batch job; existing batch data must remain untouched.");

        var directory = Path.Combine(Path.GetTempPath(), "rawlab-about-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(directory);
        var version = typeof(App).Assembly.GetName().Version?.ToString(3) ?? "unknown";
        var previousLanguage = Loc.Preference;
        var previousContext = SynchronizationContext.Current;
        var app = TestWindowState.CreateApplication();
        void ApplyLanguage() { foreach (var pair in Loc.Strings) app.Resources[pair.Key] = pair.Value; }
        Loc.Changed += ApplyLanguage;
        MainWindow? window = null;
        try
        {
            Loc.Initialize("en");
            ApplyLanguage();
            SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
            window = TestWindowState.CreateIsolatedWindow(directory);
            window.Files.ItemsSource = Array.Empty<LibraryEntry>();
            window.Show();
            Pump();
            check(window.Welcome.Visibility == Visibility.Visible && !window.ExportButton.IsEnabled &&
                  window.CurrentFile == null,
                "Empty editor startup needs no RAW fixture");

            AboutWindow OpenAbout()
            {
                var aboutItem = Descendants(window).OfType<MenuItem>().Single(candidate =>
                    UIElementAutomationPeer.CreatePeerForElement(candidate)?.GetName() == Loc.Text("关于 RawLab"));
                aboutItem.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                Pump();
                return window.OwnedWindows.OfType<AboutWindow>().Single();
            }

            var about = OpenAbout();
            CheckAbout(about, version, "en", "Version", check);
            foreach (var (language, label) in new[] {
                ("zh-Hans", "版本"), ("en", "Version"), ("de", "Version"),
                ("fr", "Version"), ("ja", "バージョン"), ("es", "Versión") })
            {
                Loc.Initialize(language);
                Loc.NotifyChangedForTests();
                Pump();
                CheckAbout(about, version, language, label, check);
                var closed = about;
                Descendants(about).OfType<Button>().Single(button => button.IsCancel)
                    .RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                Pump();
                check(!closed.IsVisible && !window.OwnedWindows.OfType<AboutWindow>().Any(),
                    $"About close removes the owned window ({language})");
                about = OpenAbout();
                check(!ReferenceEquals(about, closed) && about.IsVisible && window.IsVisible,
                    $"About button reopens a new window from the empty editor ({language})");
                CheckAbout(about, version, language, label, check);
            }

            // Verify "打开设置…" closes slim AboutWindow and opens categorized SettingsWindow,
            // then verify SettingsWindow across all 6 languages including RUM privacy paragraphs.
            var openedSettingsAndVerified = false;
            Exception? modalError = null;
            Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, new Action(() =>
            {
                var modalSettings = window.OwnedWindows.OfType<SettingsWindow>().SingleOrDefault();
                try
                {
                    check(modalSettings != null && modalSettings.IsVisible,
                        "Clicking about.openSettings opens modal SettingsWindow");
                    check(!window.OwnedWindows.OfType<AboutWindow>().Any(),
                        "Clicking about.openSettings closes AboutWindow");
                    if (modalSettings != null)
                    {
                        foreach (var language in new[] { "zh-Hans", "en", "de", "fr", "ja", "es" })
                        {
                            Loc.Initialize(language);
                            Loc.NotifyChangedForTests();
                            Pump();
                            CheckSettings(modalSettings, language, check);
                        }
                        openedSettingsAndVerified = true;
                    }
                }
                catch (Exception ex)
                {
                    modalError = ex;
                }
                finally
                {
                    if (modalSettings != null)
                    {
                        var cancelBtn = Descendants(modalSettings).OfType<Button>()
                            .SingleOrDefault(b => AutomationProperties.GetAutomationId(b) == "settings.cancel");
                        if (cancelBtn != null)
                            cancelBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        else
                            modalSettings.Close();
                    }
                }
            }));

            var openSettingsButton = Descendants(about).OfType<Button>()
                .Single(button => AutomationProperties.GetAutomationId(button) == "about.openSettings");
            openSettingsButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            Pump();
            if (modalError != null) throw modalError;
            check(openedSettingsAndVerified, "SettingsWindow verified across all 6 languages from AboutWindow");
        }
        finally
        {
            if (window != null)
            {
                foreach (var settings in window.OwnedWindows.OfType<SettingsWindow>().ToArray()) settings.Close();
                foreach (var about in window.OwnedWindows.OfType<AboutWindow>().ToArray()) about.Close();
                window.Close();
            }
            Loc.Changed -= ApplyLanguage;
            Loc.Initialize(previousLanguage);
            SynchronizationContext.SetSynchronizationContext(previousContext);
            Directory.Delete(directory, recursive: true);
        }
    }

    private static void CheckAbout(AboutWindow about, string currentVersion, string language, string label,
        Action<bool, string> check)
    {
        var versionRun = (TextRun)about.FindName("VersionRun")!;
        var versionText = (TextBlock)versionRun.Parent;
        var expectedVersion = Loc.Format("版本 {0}", currentVersion);
        check(about.IsVisible && versionRun.Text == expectedVersion && versionRun.Text.Contains(label, StringComparison.Ordinal),
            $"About displays the current version ({language})");
        var actualText = new TextRange(versionText.ContentStart, versionText.ContentEnd).Text;
        var localized = about.Title == Loc.Text("关于 RawLab") &&
                        actualText == expectedVersion &&
                        Math.Abs(about.Width - 420) < 0.5;
        if (!localized) Console.WriteLine("About values: " + System.Text.Json.JsonSerializer.Serialize(new {
            about.Title, ExpectedTitle = Loc.Text("关于 RawLab"),
            Text = actualText, ExpectedText = expectedVersion, about.Width }));
        check(localized,
            $"Slim About title, compact width, and version label follow the {language} catalog");
        check(about.FindName("UsageConsent") == null &&
              about.FindName("LanguageBox") == null &&
              !Descendants(about).OfType<CheckBox>().Any() &&
              !Descendants(about).OfType<ComboBox>().Any(),
            $"Slim About removes LanguageBox and UsageConsent form clutter ({language})");
        var openSettings = Descendants(about).OfType<Button>()
            .SingleOrDefault(b => AutomationProperties.GetAutomationId(b) == "about.openSettings");
        check(openSettings != null && Equals(openSettings.Content, Loc.Text("打开设置…")),
            $"Slim About exposes localized Open Settings button ({language})");
    }

    private static void CheckSettings(SettingsWindow settings, string language, Action<bool, string> check)
    {
        check(settings.Title == Loc.Text("设置") &&
              Math.Abs(settings.Width - 680) < 0.5 &&
              Math.Abs(settings.Height - 520) < 0.5,
            $"SettingsWindow title and categorized size follow the {language} catalog");

        var languageBox = Descendants(settings).OfType<ComboBox>()
            .Single(cb => AutomationProperties.GetAutomationId(cb) == "settings.language");
        check(languageBox.SelectedValue?.ToString() == language,
            $"SettingsWindow language selection reflects {language}");

        var categoryList = Descendants(settings).OfType<ListBox>()
            .Single(lb => AutomationProperties.GetAutomationId(lb) == "settings.categories");
        var expectedCategories = new[]
        {
            Loc.Text("通用"),
            Loc.Text("性能与 AI"),
            Loc.Text("存储与缓存"),
            Loc.Text("隐私与更新"),
            Loc.Text("智能助手"),
        };
        var actualCategories = categoryList.Items.Cast<object>().Select(item => item.ToString() ?? "").ToArray();
        check(actualCategories.SequenceEqual(expectedCategories),
            $"SettingsWindow left rail lists all 5 localized categories ({language})");

        var texts = Descendants(settings).OfType<TextBlock>().Select(text => text.Text).ToList();
        var privacy = texts.IndexOf(Loc.Text(RumPrivacyKey));
        check(privacy >= 0 && privacy + 1 < texts.Count &&
              texts[privacy + 1] == Loc.Text(RumInstallIdKey),
            $"SettingsWindow explains the random install ID right after the RUM privacy paragraph ({language})");
        check(texts.Contains(Loc.Text("智能修图助手（v0.18 预留）")) &&
              texts.Contains(Loc.Text("默认完全离线；未来开启自然语言修图建议或自定义 API Key 时在此配置，绝不上传原图。")),
            $"SettingsWindow renders localized Smart Assistant reservation notice ({language})");
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
        {
            yield return child;
            foreach (var descendant in Descendants(child)) yield return descendant;
        }
    }

    private static void Pump()
    {
        var frame = new DispatcherFrame();
        Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, new Action(() => frame.Continue = false));
        Dispatcher.PushFrame(frame);
    }

    private sealed class NoNetworkHandler : HttpMessageHandler
    {
        internal int Requests { get; private set; }
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
        {
            Requests++;
            throw new InvalidOperationException("The about regression must not send update requests.");
        }
    }
}
