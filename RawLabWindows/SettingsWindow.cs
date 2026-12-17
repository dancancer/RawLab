using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;

using RawLab.Windows.Agent;

namespace RawLab.Windows;

public sealed class SettingsWindow : Window
{
    private const string PrivacyPolicyUrl =
        "https://terms.alicdn.com/legal-agreement/terms/privacy_policy_full/20240308104330389/20240308104330389.html";
    private const string RumPrivacyKey =
        "开启后，由阿里云处理功能使用次数，数据存储在中国大陆；SDK 可能采集设备标识、设备与系统信息、网络/IP、地区及会话信息。不采集照片、预览、文件名、路径、EXIF 或 AI 内容。关闭后停止新采集，已发出的请求无法撤回。";
    private const string RumInstallIdKey =
        "为统计活跃设备数，应用会在本机保存一个随机生成的安装标识，不含个人信息；关闭统计时一并删除。";

    private static readonly string[] CategoryKeys =
    [
        "通用",
        "性能与 AI",
        "存储与缓存",
        "隐私与更新",
        "智能助手",
    ];

    private sealed record CategoryChoice(int Index, string Label)
    {
        public override string ToString() => Label;
    }

    private sealed record GPUChoice(string DeviceID, string DeviceName, string Label, bool Available = true)
    {
        public override string ToString() => Label;
    }

    private readonly ListBox categoryList = new()
    {
        DisplayMemberPath = "Label",
        SelectedValuePath = "Index",
        BorderThickness = new Thickness(0),
        Background = Brushes.Transparent,
        Padding = new Thickness(8, 12, 8, 12),
    };
    private readonly ScrollViewer contentScroller = new()
    {
        VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
    };
    private readonly StackPanel[] categoryPanels =
    [
        new() { Margin = new Thickness(24, 20, 24, 20) },
        new() { Margin = new Thickness(24, 20, 24, 20), Visibility = Visibility.Collapsed },
        new() { Margin = new Thickness(24, 20, 24, 20), Visibility = Visibility.Collapsed },
        new() { Margin = new Thickness(24, 20, 24, 20), Visibility = Visibility.Collapsed },
        new() { Margin = new Thickness(24, 20, 24, 20), Visibility = Visibility.Collapsed },
    ];

    private readonly ComboBox language = new() { MinWidth = 240, HorizontalAlignment = HorizontalAlignment.Left, DisplayMemberPath = "NativeName", SelectedValuePath = "Code" };
    private readonly ComboBox expansionMode = new() { MinWidth = 240, HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ComboBox backend = new() { MinWidth = 240, HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ComboBox aiGpu = new() { MinWidth = 240, HorizontalAlignment = HorizontalAlignment.Left, DisplayMemberPath = "Label", SelectedValuePath = "DeviceID" };

    private readonly string? languagePreferencePath;
    private readonly AIGpuPreference initialAiPreference;
    private readonly AIDeviceInventory aiInventory;
    private readonly bool aiBusy;
    private readonly Func<bool>? isAiBusyGetter;
    private readonly AIModelPackageManager aiModelManager;
    private readonly Func<bool>? canRemoveAiModel;
    private readonly Action? beforeRemoveAiModel;
    private readonly Func<AIModelPackageState, bool>? confirmRemoveAiModel;
    private readonly string cacheDirectory;
    private readonly Action? onClearEditedPreviews;
    private readonly UsageAnalytics analytics;

    private bool syncingAiGpu;
    private bool refreshingUsage;
    private bool cacheCleared;
    private bool clearingCache;
    private long? cachedCacheSizeBytes;
    private int cacheOperationRevision;
    private bool exportSucceeded;
    private bool unsubscribed;

    // Localized UI elements refreshed on Loc.Changed
    private readonly TextBlock[] categoryHeadings = new TextBlock[5];
    private readonly TextBlock languageLabel = new() { Margin = new Thickness(0, 8, 0, 6) };
    private readonly TextBlock expansionLabel = new() { Margin = new Thickness(0, 16, 0, 6) };
    private readonly TextBlock expansionHint = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) };
    private readonly CheckBox photoMarginsCheck = new() { Margin = new Thickness(0, 16, 0, 0) };

    private readonly TextBlock backendLabel = new() { Margin = new Thickness(0, 8, 0, 6) };
    private readonly TextBlock backendHint = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock aiGpuLabel = new() { Margin = new Thickness(0, 16, 0, 6) };
    private readonly TextBlock aiGpuHint = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock aiModelHeading = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 18, 0, 6) };
    private readonly ProgressBar aiModelProgress = new() { Minimum = 0, Maximum = 1, Height = 4, Margin = new Thickness(0, 2, 0, 6), Visibility = Visibility.Collapsed };
    private readonly TextBlock aiModelStatus = new() { TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
    private readonly TextBlock aiModelNotice = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 4, 0, 0), Visibility = Visibility.Collapsed };
    private readonly Button aiModelDownload = new() { Margin = new Thickness(0, 0, 8, 4), Visibility = Visibility.Collapsed };
    private readonly Button aiModelRetry = new() { Margin = new Thickness(0, 0, 8, 4), Visibility = Visibility.Collapsed };
    private readonly Button aiModelCancel = new() { Margin = new Thickness(0, 0, 8, 4), Visibility = Visibility.Collapsed };
    private readonly Button aiModelLicense = new() { Margin = new Thickness(0, 0, 8, 4), Visibility = Visibility.Collapsed };
    private readonly Button aiModelRemove = new() { Margin = new Thickness(0, 0, 0, 4), Visibility = Visibility.Collapsed };

    private readonly TextBlock cacheLabel = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 8, 0, 4) };
    private readonly TextBlock cacheSizeText = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly Button clearCacheButton = new() { HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(0, 0, 0, 6) };
    private readonly TextBlock cacheFeedbackText = new() { TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Margin = new Thickness(0, 0, 0, 6) };
    private readonly TextBlock cacheReassuranceText = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 4, 0, 0) };

    private readonly CheckBox usageConsent = new() { Margin = new Thickness(0, 8, 0, 6) };
    private readonly TextBlock usageStatus = new() { TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock usagePrivacyParagraph = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 6) };
    private readonly TextBlock usageInstallIdParagraph = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 0, 0, 8) };
    private readonly Run privacyPolicyRun = new();
    private readonly TextBlock diagnosticsHeading = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 12, 0, 8) };
    private readonly CheckBox? recordingCheck;
    private readonly Button? openDiagnosticsButton;
    private readonly Button exportAiDiagnosticsButton;
    private readonly TextBlock exportStatus = new() { TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock diagnosticsPrivacyText = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock? softwareUpdatesHeading;
    private readonly Button? updateButton;

    private readonly DarkroomAgentSettingsStore agentSettingsStore;
    private readonly CheckBox agentIpcTakeoverCheck = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 4) };
    private readonly TextBlock agentIpcTakeoverDesc = new() { TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock agentModelHeading = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 6) };
    private readonly TextBlock agentProviderLabel = new() { Margin = new Thickness(0, 0, 0, 3) };
    private readonly ComboBox agentProviderCombo = new() { MinWidth = 220, HorizontalAlignment = HorizontalAlignment.Stretch, Margin = new Thickness(0, 0, 0, 8) };
    private readonly TextBlock agentEndpointLabel = new() { Margin = new Thickness(0, 0, 0, 3) };
    private readonly TextBox agentEndpointBox = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly TextBlock agentModelLabel = new() { Margin = new Thickness(0, 0, 0, 3) };
    private readonly TextBox agentModelBox = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly CheckBox agentOfflineOnlyCheck = new() { Margin = new Thickness(0, 2, 0, 4) };
    private readonly StackPanel agentCloudKeySection = new() { Margin = new Thickness(0, 6, 0, 0), Visibility = Visibility.Collapsed };
    private readonly TextBlock agentApiKeyHeading = new() { FontWeight = FontWeights.SemiBold };
    private readonly TextBlock agentApiKeyBadge = new() { FontWeight = FontWeights.SemiBold };
    private readonly PasswordBox agentApiKeyInput = new() { MinHeight = 30, Padding = new Thickness(8, 5, 8, 5) };
    private readonly Button agentSaveKeyButton = new() { MinHeight = 30, Padding = new Thickness(12, 5, 12, 5) };
    private readonly Button agentClearKeyButton = new() { MinHeight = 30, Padding = new Thickness(10, 5, 10, 5) };
    private readonly TextBlock agentApiKeyFeedback = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 4, 0, 0), Visibility = Visibility.Collapsed };
    private readonly TextBlock agentCloudConsentStatus = new() { TextWrapping = TextWrapping.Wrap };
    private readonly Button agentRevokeConsentButton = new() { MinHeight = 26, Padding = new Thickness(10, 4, 10, 4) };
    private string? agentApiKeyFeedbackKey;

    private readonly Button cancelButton = new() { IsCancel = true, MinWidth = 84 };
    private readonly Button applyButton = new() { IsDefault = true, MinWidth = 84 };

    internal AIGpuPreference AIPreference => aiGpu.SelectedItem is GPUChoice choice ? new(choice.DeviceID, choice.DeviceName) : new();
    internal InspectorExpansionMode ExpansionMode => expansionMode.SelectedIndex switch
    {
        1 => InspectorExpansionMode.GroupExclusive,
        2 => InspectorExpansionMode.MultiByType,
        _ => InspectorExpansionMode.Exclusive
    };
    internal bool PhotoMargins => photoMarginsCheck.IsChecked == true;
    public int Backend => backend.SelectedIndex;

    internal int SelectedCategoryIndex
    {
        get => categoryList.SelectedIndex;
        set => categoryList.SelectedIndex = Math.Clamp(value, 0, categoryPanels.Length - 1);
    }

    public SettingsWindow(int currentBackend, Action? openSoftwareUpdates = null)
        : this(currentBackend, AppPaths.Default, openSoftwareUpdates) { }

    internal SettingsWindow(int currentBackend, AppPaths appPaths, Action? openSoftwareUpdates = null)
        : this(
            currentBackend,
            new AIGpuPreferenceStore(appPaths.AiGpuPreferencesPath).Read(),
            RenderEngine.GetAIDevices(),
            false,
            null,
            false,
            openSoftwareUpdates,
            appPaths.LanguagePreferencePath,
            null,
            new InspectorPreferenceStore(appPaths.InspectorPreferencesPath).ReadMode(),
            aiPackageManager: null,
            editedPreviewsDirectory: appPaths.EditedPhotoPreviewCacheDirectory,
            onClearEditedPreviews: null,
            usageAnalytics: new UsageAnalytics(appPaths.UsageSettingsPath),
            appPaths: appPaths,
            currentPhotoMargins: new InspectorPreferenceStore(appPaths.InspectorPreferencesPath).ReadPhotoMargins()) { }

    internal SettingsWindow(
        int currentBackend,
        AIGpuPreference preference,
        AIDeviceInventory inventory,
        bool aiBusy,
        Func<Window, Task<bool>>? exportDiagnostics,
        bool hasReport,
        Action? openSoftwareUpdates = null,
        string? languagePreferencePath = null,
        DiagnosticSessionStore? diagnosticSession = null,
        InspectorExpansionMode currentExpansionMode = InspectorExpansionMode.Exclusive,
        AIModelPackageManager? aiPackageManager = null,
        string? editedPreviewsDirectory = null,
        Action? onClearEditedPreviews = null,
        UsageAnalytics? usageAnalytics = null,
        AppPaths? appPaths = null,
        Func<bool>? canRemoveAiModel = null,
        Action? beforeRemoveAiModel = null,
        Func<AIModelPackageState, bool>? confirmRemoveAiModel = null,
        Func<bool>? isAiBusyGetter = null,
        bool currentPhotoMargins = false,
        DarkroomAgentSettingsStore? agentSettings = null)
    {
        var resolvedPaths = appPaths ?? AppPaths.Default;
        agentSettingsStore = agentSettings ?? new DarkroomAgentSettingsStore(Path.Combine(resolvedPaths.Root, "Agent"));
        this.languagePreferencePath = languagePreferencePath;
        initialAiPreference = preference;
        aiInventory = inventory;
        this.aiBusy = aiBusy;
        this.isAiBusyGetter = isAiBusyGetter;
        this.canRemoveAiModel = canRemoveAiModel;
        this.beforeRemoveAiModel = beforeRemoveAiModel;
        this.confirmRemoveAiModel = confirmRemoveAiModel;
        cacheDirectory = editedPreviewsDirectory ?? resolvedPaths.EditedPhotoPreviewCacheDirectory;
        this.onClearEditedPreviews = onClearEditedPreviews;
        analytics = usageAnalytics ?? new UsageAnalytics(resolvedPaths.UsageSettingsPath);
        aiModelManager = aiPackageManager ?? new AIModelPackageManager(
            AIModelPackageStore.CreateForAppPaths(resolvedPaths),
            isRuntimeSupported: () => RenderEngine.AIAvailable,
            isHardwareAvailable: () => RenderEngine.AIHardwareAvailable,
            overrideProvider: () => AIModelPackageStore.ResolvedOverrideDirectory,
            bundledProvider: () => RenderEngine.BundledAIModel,
            dispatch: action =>
            {
                if (Dispatcher.HasShutdownStarted) return;
                if (Dispatcher.CheckAccess()) action();
                else Dispatcher.BeginInvoke(action);
            });

        Style = (Style)FindResource(typeof(Window));
        Width = 720;
        Height = 640;
        MinWidth = 580;
        MinHeight = 440;
        MaxHeight = 760;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        ShowInTaskbar = false;
        ResizeMode = ResizeMode.NoResize;
        KeyboardNavigation.SetTabNavigation(this, KeyboardNavigationMode.Cycle);

        for (var i = 0; i < categoryHeadings.Length; i++)
        {
            categoryHeadings[i] = new TextBlock
            {
                FontSize = 16,
                FontWeight = FontWeights.SemiBold,
                Margin = new Thickness(0, 0, 0, 8),
            };
            categoryPanels[i].Children.Add(categoryHeadings[i]);
        }

        // 1. General (通用)
        var generalPanel = categoryPanels[0];
        AutomationProperties.SetAutomationId(language, "settings.language");
        generalPanel.Children.Add(languageLabel);
        generalPanel.Children.Add(language);

        AutomationProperties.SetAutomationId(expansionMode, "settings.inspectorExpansionMode");
        generalPanel.Children.Add(expansionLabel);
        generalPanel.Children.Add(expansionMode);
        expansionHint.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        generalPanel.Children.Add(expansionHint);

        AutomationProperties.SetAutomationId(photoMarginsCheck, "settings.photoMargins");
        photoMarginsCheck.IsChecked = currentPhotoMargins;
        generalPanel.Children.Add(photoMarginsCheck);

        // 2. Performance & AI (性能与 AI)
        var performancePanel = categoryPanels[1];
        AutomationProperties.SetAutomationId(backend, "settings.backend");
        performancePanel.Children.Add(backendLabel);
        performancePanel.Children.Add(backend);
        backendHint.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        performancePanel.Children.Add(backendHint);

        aiGpu.IsEnabled = !IsAiBusyNow();
        aiGpu.ItemContainerStyle = new Style(typeof(ComboBoxItem), (Style)FindResource(typeof(ComboBoxItem)));
        aiGpu.ItemContainerStyle.Setters.Add(new Setter(IsEnabledProperty, new Binding("Available")));
        AutomationProperties.SetAutomationId(aiGpu, "settings.aiGpu");
        aiGpu.SelectionChanged += (_, _) => { if (!syncingAiGpu) RefreshAiGpuHint(); };
        performancePanel.Children.Add(aiGpuLabel);
        performancePanel.Children.Add(aiGpu);
        aiGpuHint.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        performancePanel.Children.Add(aiGpuHint);

        performancePanel.Children.Add(new Separator { Margin = new Thickness(0, 16, 0, 0) });
        performancePanel.Children.Add(aiModelHeading);
        AutomationProperties.SetAutomationId(aiModelProgress, "settings.aiModel.progress");
        AutomationProperties.SetAutomationId(aiModelStatus, "settings.aiModel.status");
        AutomationProperties.SetLiveSetting(aiModelStatus, AutomationLiveSetting.Polite);
        AutomationProperties.SetAutomationId(aiModelNotice, "settings.aiModel.licenseNotice");
        aiModelNotice.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        AutomationProperties.SetAutomationId(aiModelDownload, "settings.aiModel.download");
        AutomationProperties.SetAutomationId(aiModelRetry, "settings.aiModel.retry");
        AutomationProperties.SetAutomationId(aiModelCancel, "settings.aiModel.cancel");
        AutomationProperties.SetAutomationId(aiModelLicense, "settings.aiModel.license");
        AutomationProperties.SetAutomationId(aiModelRemove, "settings.aiModel.remove");

        aiModelDownload.Click += (_, _) =>
        {
            if (IsAiBusyNow()) { RefreshAiModelSection(aiModelManager.State); return; }
            aiModelManager.StartDownload();
        };
        aiModelRetry.Click += (_, _) =>
        {
            if (IsAiBusyNow()) { RefreshAiModelSection(aiModelManager.State); return; }
            aiModelManager.StartDownload();
        };
        aiModelCancel.Click += (_, _) => aiModelManager.CancelDownload();
        aiModelLicense.Click += (_, _) =>
        {
            var licenseDialog = new AIModelLicenseWindow(aiModelManager.Store.InstalledPackageDirectory()) { Owner = this };
            licenseDialog.ShowDialog();
        };
        aiModelRemove.Click += (_, _) => ConfirmAndRemoveAiModel();

        performancePanel.Children.Add(aiModelProgress);
        performancePanel.Children.Add(aiModelStatus);
        performancePanel.Children.Add(aiModelNotice);
        var aiModelActions = new WrapPanel { Margin = new Thickness(0, 8, 0, 0) };
        aiModelActions.Children.Add(aiModelDownload);
        aiModelActions.Children.Add(aiModelRetry);
        aiModelActions.Children.Add(aiModelCancel);
        aiModelActions.Children.Add(aiModelLicense);
        aiModelActions.Children.Add(aiModelRemove);
        performancePanel.Children.Add(aiModelActions);

        // 3. Storage & Cache (存储与缓存)
        var storagePanel = categoryPanels[2];
        storagePanel.Children.Add(cacheLabel);
        AutomationProperties.SetAutomationId(cacheSizeText, "settings.cacheSize");
        cacheSizeText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        storagePanel.Children.Add(cacheSizeText);

        AutomationProperties.SetAutomationId(clearCacheButton, "settings.clearCache");
        clearCacheButton.Click += async (_, _) => await ClearCacheAsync();
        storagePanel.Children.Add(clearCacheButton);

        AutomationProperties.SetAutomationId(cacheFeedbackText, "settings.cacheFeedback");
        AutomationProperties.SetLiveSetting(cacheFeedbackText, AutomationLiveSetting.Polite);
        cacheFeedbackText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        storagePanel.Children.Add(cacheFeedbackText);

        cacheReassuranceText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        storagePanel.Children.Add(cacheReassuranceText);

        // 4. Privacy & Updates (隐私与更新)
        var privacyPanel = categoryPanels[3];
        AutomationProperties.SetAutomationId(usageConsent, "settings.usageConsent");
        usageConsent.Checked += UsageConsentChanged;
        usageConsent.Unchecked += UsageConsentChanged;
        privacyPanel.Children.Add(usageConsent);

        AutomationProperties.SetAutomationId(usageStatus, "settings.usageStatus");
        AutomationProperties.SetLiveSetting(usageStatus, AutomationLiveSetting.Polite);
        privacyPanel.Children.Add(usageStatus);

        usagePrivacyParagraph.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        usageInstallIdParagraph.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        privacyPanel.Children.Add(usagePrivacyParagraph);
        privacyPanel.Children.Add(usageInstallIdParagraph);

        var privacyPolicyLink = new Hyperlink(privacyPolicyRun);
        privacyPolicyLink.SetResourceReference(TextElement.ForegroundProperty, "Indicator");
        privacyPolicyLink.Click += (_, _) => OpenLink(PrivacyPolicyUrl);
        var privacyPolicyBlock = new TextBlock { Margin = new Thickness(0, 0, 0, 12) };
        privacyPolicyBlock.Inlines.Add(privacyPolicyLink);
        privacyPanel.Children.Add(privacyPolicyBlock);

        privacyPanel.Children.Add(new Separator());
        privacyPanel.Children.Add(diagnosticsHeading);

        if (diagnosticSession != null)
        {
            var syncingDiag = false;
            recordingCheck = new CheckBox { IsChecked = diagnosticSession.IsRecording, Margin = new Thickness(0, 4, 0, 0) };
            AutomationProperties.SetAutomationId(recordingCheck, "settings.diagnosticRecording");
            recordingCheck.Checked += (_, _) => { if (!syncingDiag) diagnosticSession.SetRecordingEnabled(true); };
            recordingCheck.Unchecked += (_, _) => { if (!syncingDiag) diagnosticSession.SetRecordingEnabled(false); };
            privacyPanel.Children.Add(recordingCheck);

            openDiagnosticsButton = new Button { Margin = new Thickness(0, 8, 0, 0), HorizontalAlignment = HorizontalAlignment.Left };
            AutomationProperties.SetAutomationId(openDiagnosticsButton, "settings.openDiagnostics");
            openDiagnosticsButton.Click += (_, _) =>
            {
                var sheet = new DiagnosticSubmissionWindow(diagnosticSession) { Owner = this };
                sheet.ShowDialog();
                syncingDiag = true;
                recordingCheck.IsChecked = diagnosticSession.IsRecording;
                syncingDiag = false;
            };
            privacyPanel.Children.Add(openDiagnosticsButton);
        }

        exportAiDiagnosticsButton = new Button
        {
            Margin = new Thickness(0, 10, 0, 0),
            HorizontalAlignment = HorizontalAlignment.Left,
            IsEnabled = hasReport && exportDiagnostics != null,
        };
        AutomationProperties.SetAutomationId(exportAiDiagnosticsButton, "settings.exportAiDiagnostics");
        AutomationProperties.SetLiveSetting(exportStatus, AutomationLiveSetting.Polite);
        exportAiDiagnosticsButton.Click += async (_, _) =>
        {
            exportAiDiagnosticsButton.IsEnabled = false;
            try
            {
                if (exportDiagnostics != null && await exportDiagnostics(this))
                {
                    exportSucceeded = true;
                    exportStatus.Text = Loc.Text("AI 诊断包已导出，可手动发送给开发者。");
                    exportStatus.Visibility = Visibility.Visible;
                }
            }
            finally
            {
                exportAiDiagnosticsButton.IsEnabled = hasReport && exportDiagnostics != null;
            }
        };
        privacyPanel.Children.Add(exportAiDiagnosticsButton);
        privacyPanel.Children.Add(exportStatus);
        diagnosticsPrivacyText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        privacyPanel.Children.Add(diagnosticsPrivacyText);

        if (openSoftwareUpdates != null)
        {
            privacyPanel.Children.Add(new Separator { Margin = new Thickness(0, 16, 0, 0) });
            softwareUpdatesHeading = new TextBlock { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 12, 0, 8) };
            privacyPanel.Children.Add(softwareUpdatesHeading);

            updateButton = new Button { HorizontalAlignment = HorizontalAlignment.Left };
            AutomationProperties.SetAutomationId(updateButton, "settings.softwareUpdates");
            updateButton.Click += (_, _) =>
            {
                DialogResult = false;
                openSoftwareUpdates();
            };
            privacyPanel.Children.Add(updateButton);
        }

        // 5. Smart Assistant (智能助手)
        var assistantPanel = categoryPanels[4];
        AutomationProperties.SetAutomationId(assistantPanel, "settings.smartAssistantTab");

        var ipcCard = new Border
        {
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(14, 12, 14, 12),
            Margin = new Thickness(0, 4, 0, 12)
        };
        ipcCard.SetResourceReference(Border.BackgroundProperty, "Surface");
        ipcCard.SetResourceReference(Border.BorderBrushProperty, "Outline");
        var ipcStack = new StackPanel();
        AutomationProperties.SetAutomationId(agentIpcTakeoverCheck, "settings.agent.ipcTakeover");
        agentIpcTakeoverCheck.IsChecked = agentSettingsStore.IpcTakeoverEnabled;
        ipcStack.Children.Add(agentIpcTakeoverCheck);
        agentIpcTakeoverDesc.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        agentIpcTakeoverDesc.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        ipcStack.Children.Add(agentIpcTakeoverDesc);
        ipcCard.Child = ipcStack;
        assistantPanel.Children.Add(ipcCard);

        var modelCard = new Border
        {
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(14, 10, 14, 10)
        };
        modelCard.SetResourceReference(Border.BackgroundProperty, "Surface");
        modelCard.SetResourceReference(Border.BorderBrushProperty, "Outline");
        var modelStack = new StackPanel();
        modelStack.Children.Add(agentModelHeading);
        var providerModelRow = new Grid();
        providerModelRow.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        providerModelRow.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(12) });
        providerModelRow.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var providerCol = new StackPanel();
        providerCol.Children.Add(agentProviderLabel);
        AutomationProperties.SetAutomationId(agentProviderCombo, "settings.agent.providerKind");
        providerCol.Children.Add(agentProviderCombo);
        Grid.SetColumn(providerCol, 0);
        providerModelRow.Children.Add(providerCol);
        var modelCol = new StackPanel();
        modelCol.Children.Add(agentModelLabel);
        AutomationProperties.SetAutomationId(agentModelBox, "settings.agent.modelName");
        modelCol.Children.Add(agentModelBox);
        Grid.SetColumn(modelCol, 2);
        providerModelRow.Children.Add(modelCol);
        modelStack.Children.Add(providerModelRow);

        modelStack.Children.Add(agentEndpointLabel);
        AutomationProperties.SetAutomationId(agentEndpointBox, "settings.agent.endpointUrl");
        modelStack.Children.Add(agentEndpointBox);
        AutomationProperties.SetAutomationId(agentOfflineOnlyCheck, "settings.agent.offlineOnly");
        modelStack.Children.Add(agentOfflineOnlyCheck);

        var initialVlm = agentSettingsStore.VlmConfig;
        agentEndpointBox.Text = initialVlm.EndpointUrl;
        agentModelBox.Text = initialVlm.ModelName;
        agentOfflineOnlyCheck.IsChecked = initialVlm.OfflineOnly;

        agentProviderCombo.SelectionChanged += (_, _) =>
        {
            var kind = SelectedAgentProviderKind();
            if (kind == AgentVlmProviderKind.OpenAICompatible &&
                agentEndpointBox.Text.Contains("127.0.0.1:11434", StringComparison.Ordinal))
            {
                agentEndpointBox.Text = "https://api.openai.com/v1/chat/completions";
                agentModelBox.Text = "gpt-4o";
            }
            else if (kind == AgentVlmProviderKind.Anthropic &&
                agentEndpointBox.Text.Contains("127.0.0.1:11434", StringComparison.Ordinal))
            {
                agentEndpointBox.Text = "https://api.anthropic.com/v1/messages";
                agentModelBox.Text = "claude-sonnet-4-20250514";
            }
            else if (kind == AgentVlmProviderKind.Gemini &&
                agentEndpointBox.Text.Contains("127.0.0.1:11434", StringComparison.Ordinal))
            {
                agentEndpointBox.Text = "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent";
                agentModelBox.Text = "gemini-2.5-flash";
            }
            else if (kind == AgentVlmProviderKind.OfflineLocal &&
                !HttpAgentVlmClient.IsLoopbackHost(Uri.TryCreate(agentEndpointBox.Text, UriKind.Absolute, out var u) ? u.Host : ""))
            {
                agentEndpointBox.Text = "http://127.0.0.1:11434/v1/chat/completions";
                agentModelBox.Text = "qwen2.5-vl-7b";
            }
            RefreshAgentSettingsSection();
        };

        var dpapiDivider = new Separator { Margin = new Thickness(0, 4, 0, 10) };
        agentCloudKeySection.Children.Add(dpapiDivider);
        var keyHeader = new DockPanel { Margin = new Thickness(0, 0, 0, 6) };
        agentApiKeyBadge.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        DockPanel.SetDock(agentApiKeyBadge, Dock.Right);
        keyHeader.Children.Add(agentApiKeyBadge);
        agentApiKeyHeading.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        agentApiKeyHeading.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        keyHeader.Children.Add(agentApiKeyHeading);
        agentCloudKeySection.Children.Add(keyHeader);

        var keyRow = new Grid { Margin = new Thickness(0, 0, 0, 6) };
        keyRow.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        keyRow.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        keyRow.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        agentApiKeyInput.SetResourceReference(Control.BackgroundProperty, "InputSurface");
        agentApiKeyInput.SetResourceReference(Control.ForegroundProperty, "Foreground");
        agentApiKeyInput.SetResourceReference(Control.BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(agentApiKeyInput, "settings.agent.apiKeyField");
        Grid.SetColumn(agentApiKeyInput, 0);
        keyRow.Children.Add(agentApiKeyInput);

        AutomationProperties.SetAutomationId(agentSaveKeyButton, "settings.agent.saveKeyButton");
        agentSaveKeyButton.Margin = new Thickness(8, 0, 0, 0);
        agentSaveKeyButton.Click += (_, _) =>
        {
            var raw = agentApiKeyInput.Password?.Trim() ?? "";
            if (string.IsNullOrEmpty(raw)) return;
            agentSettingsStore.SetApiKey(raw);
            agentApiKeyInput.Clear();
            agentApiKeyFeedbackKey = "已安全存入 Windows DPAPI 加密库";
            RefreshAgentSettingsSection();
        };
        Grid.SetColumn(agentSaveKeyButton, 1);
        keyRow.Children.Add(agentSaveKeyButton);

        AutomationProperties.SetAutomationId(agentClearKeyButton, "settings.agent.clearKeyButton");
        agentClearKeyButton.Margin = new Thickness(6, 0, 0, 0);
        agentClearKeyButton.Click += (_, _) =>
        {
            agentSettingsStore.ClearApiKey();
            agentApiKeyInput.Clear();
            agentApiKeyFeedbackKey = "已从 DPAPI 加密库删除";
            RefreshAgentSettingsSection();
        };
        Grid.SetColumn(agentClearKeyButton, 2);
        keyRow.Children.Add(agentClearKeyButton);
        agentCloudKeySection.Children.Add(keyRow);

        agentApiKeyFeedback.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        agentApiKeyFeedback.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        agentCloudKeySection.Children.Add(agentApiKeyFeedback);

        var consentRow = new DockPanel { Margin = new Thickness(0, 8, 0, 0) };
        AutomationProperties.SetAutomationId(agentRevokeConsentButton, "settings.agent.revokeConsentButton");
        agentRevokeConsentButton.Margin = new Thickness(8, 0, 0, 0);
        agentRevokeConsentButton.Click += (_, _) =>
        {
            agentSettingsStore.ResetCloudConsent();
            RefreshAgentSettingsSection();
        };
        DockPanel.SetDock(agentRevokeConsentButton, Dock.Right);
        consentRow.Children.Add(agentRevokeConsentButton);
        agentCloudConsentStatus.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        agentCloudConsentStatus.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        agentCloudConsentStatus.VerticalAlignment = VerticalAlignment.Center;
        consentRow.Children.Add(agentCloudConsentStatus);
        agentCloudKeySection.Children.Add(consentRow);

        modelStack.Children.Add(agentCloudKeySection);
        modelCard.Child = modelStack;
        assistantPanel.Children.Add(modelCard);

        // Left category rail + Right content scroller & action bar
        AutomationProperties.SetAutomationId(categoryList, "settings.categories");
        var railItemStyle = new Style(typeof(ListBoxItem), (Style)FindResource(typeof(ListBoxItem)));
        railItemStyle.Setters.Add(new Setter(PaddingProperty, new Thickness(12, 9, 12, 9)));
        railItemStyle.Setters.Add(new Setter(MarginProperty, new Thickness(0, 2, 0, 2)));
        categoryList.ItemContainerStyle = railItemStyle;
        categoryList.SelectionChanged += (_, _) =>
        {
            var idx = Math.Clamp(categoryList.SelectedIndex, 0, categoryPanels.Length - 1);
            for (var i = 0; i < categoryPanels.Length; i++)
                categoryPanels[i].Visibility = i == idx ? Visibility.Visible : Visibility.Collapsed;
            contentScroller.ScrollToHome();
        };

        var leftRail = new Border
        {
            Width = 176,
            BorderThickness = new Thickness(0, 0, 1, 0),
            Child = categoryList,
        };
        leftRail.SetResourceReference(Border.BackgroundProperty, "Surface");
        leftRail.SetResourceReference(Border.BorderBrushProperty, "Outline");

        var pagesHost = new Grid();
        foreach (var panel in categoryPanels)
            pagesHost.Children.Add(panel);
        contentScroller.Content = pagesHost;

        cancelButton.Click += (_, _) => DialogResult = false;
        applyButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(cancelButton, "settings.cancel");
        AutomationProperties.SetAutomationId(applyButton, "settings.apply");
        applyButton.Click += (_, _) =>
        {
            try
            {
                if (language.SelectedValue is string code && code != Loc.Preference)
                    Loc.SetPreference(code, languagePreferencePath);
                agentSettingsStore.IpcTakeoverEnabled = agentIpcTakeoverCheck.IsChecked == true;
                var prevCfg = agentSettingsStore.VlmConfig;
                agentSettingsStore.VlmConfig = prevCfg with
                {
                    ProviderKind = SelectedAgentProviderKind(),
                    EndpointUrl = string.IsNullOrWhiteSpace(agentEndpointBox.Text) ? prevCfg.EndpointUrl : agentEndpointBox.Text.Trim(),
                    ModelName = string.IsNullOrWhiteSpace(agentModelBox.Text) ? prevCfg.ModelName : agentModelBox.Text.Trim(),
                    OfflineOnly = agentOfflineOnlyCheck.IsChecked == true
                };
                DialogResult = true;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                MessageBox.Show(this, Loc.Text("无法保存语言设置。") + "\n" + ex.Message, Title);
            }
        };

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        actions.Children.Add(cancelButton);
        actions.Children.Add(applyButton);

        var footer = new Border
        {
            BorderThickness = new Thickness(0, 1, 0, 0),
            Padding = new Thickness(20, 12, 20, 12),
            Child = actions,
        };
        footer.SetResourceReference(Border.BorderBrushProperty, "Outline");
        footer.SetResourceReference(Border.BackgroundProperty, "WindowSurface");

        var rightPane = new Grid();
        rightPane.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        rightPane.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        Grid.SetRow(contentScroller, 0);
        Grid.SetRow(footer, 1);
        rightPane.Children.Add(contentScroller);
        rightPane.Children.Add(footer);

        var rootGrid = new Grid();
        rootGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        rootGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        Grid.SetColumn(leftRail, 0);
        Grid.SetColumn(rightPane, 1);
        rootGrid.Children.Add(leftRail);
        rootGrid.Children.Add(rightPane);
        Content = rootGrid;

        // Initial control selections
        PopulateLocalizedSelections(
            selectedCategory: 0,
            selectedLanguage: Loc.Preference,
            selectedExpansion: currentExpansionMode switch
            {
                InspectorExpansionMode.GroupExclusive => 1,
                InspectorExpansionMode.MultiByType => 2,
                _ => 0
            },
            selectedBackend: currentBackend,
            selectedAiDeviceId: initialAiPreference.DeviceID);
        RefreshAllLocalizedText();
        RefreshCacheSection();
        RefreshCacheSizeAsync();
        RefreshUsageSection();
        RefreshAiModelSection(aiModelManager.State);
        RefreshAgentSettingsSection();

        Loc.Changed += OnLanguageChanged;
        analytics.PropertyChanged += OnUsageChanged;
        aiModelManager.StateChanged += OnAiModelStateChanged;
        Activated += OnWindowActivated;
        Closed += (_, _) => DetachSubscriptions();
        Loaded += (_, _) => language.Focus();
    }

    private bool IsAiBusyNow() => isAiBusyGetter?.Invoke() ?? aiBusy;

    private void OnWindowActivated(object? sender, EventArgs e) =>
        RefreshAiModelSection(aiModelManager.State);

    internal void SimulateActivatedForTests() => OnActivated(EventArgs.Empty);

    internal void DetachSubscriptions()
    {
        if (unsubscribed) return;
        unsubscribed = true;
        Loc.Changed -= OnLanguageChanged;
        analytics.PropertyChanged -= OnUsageChanged;
        aiModelManager.StateChanged -= OnAiModelStateChanged;
        Activated -= OnWindowActivated;
    }

    private void OnLanguageChanged()
    {
        var currentCategory = Math.Max(0, categoryList.SelectedIndex);
        var currentExpansion = expansionMode.SelectedIndex >= 0 ? expansionMode.SelectedIndex : 0;
        var currentBackend = backend.SelectedIndex >= 0 ? backend.SelectedIndex : 0;
        var currentProvider = agentProviderCombo.SelectedIndex >= 0 ? agentProviderCombo.SelectedIndex : (int)agentSettingsStore.VlmConfig.ProviderKind;
        var currentAiDevice = AIPreference.DeviceID;
        PopulateLocalizedSelections(
            selectedCategory: currentCategory,
            selectedLanguage: Loc.Preference,
            selectedExpansion: currentExpansion,
            selectedBackend: currentBackend,
            selectedAiDeviceId: currentAiDevice,
            selectedAgentProvider: currentProvider);
        RefreshAllLocalizedText();
        RefreshCacheSection();
        RefreshUsageSection();
        RefreshAiModelSection(aiModelManager.State);
        RefreshAgentSettingsSection();
    }

    private void PopulateLocalizedSelections(
        int selectedCategory,
        string selectedLanguage,
        int selectedExpansion,
        int selectedBackend,
        string selectedAiDeviceId,
        int? selectedAgentProvider = null)
    {
        categoryList.ItemsSource = CategoryKeys.Select((key, idx) => new CategoryChoice(idx, Loc.Text(key))).ToArray();
        categoryList.SelectedIndex = Math.Clamp(selectedCategory, 0, CategoryKeys.Length - 1);

        language.ItemsSource = Loc.Choices.Select(c => c.Code == "system" ? c with { NativeName = Loc.Text("跟随系统") } : c).ToArray();
        language.SelectedValue = selectedLanguage;

        expansionMode.ItemsSource = new[]
        {
            Loc.Text("全部互斥（单项展开）"),
            Loc.Text("仅大类互斥（细项可多开）"),
            Loc.Text("并行（按类型展开）")
        };
        expansionMode.SelectedIndex = selectedExpansion;

        backend.ItemsSource = new[] { Loc.Text("GPU 自动"), Loc.Text("仅 CPU"), Loc.Text("强制 GPU") };
        backend.SelectedIndex = selectedBackend;

        syncingAiGpu = true;
        var choices = new List<GPUChoice> { new("", "", Loc.Text("自动（优先独显）")) };
        foreach (var device in aiInventory.Devices.GroupBy(d => d.ID).Select(g => g.First()))
        {
            var available = aiInventory.IsAvailable(device.ID);
            var label = device.Name + (device.DedicatedMemory > 0 ? $" · {device.DedicatedMemory / (1024.0 * 1024 * 1024):0.#} GB" : "");
            if (!available) label = Loc.Format("{0}（不可用）", label);
            choices.Add(new(device.ID, device.Name, label, available));
        }
        var fallbackPref = choices.Any(c => c.DeviceID == selectedAiDeviceId)
            ? null
            : (selectedAiDeviceId == initialAiPreference.DeviceID
                ? initialAiPreference
                : new AIGpuPreference(selectedAiDeviceId, selectedAiDeviceId));
        if (fallbackPref != null)
            choices.Add(new(fallbackPref.DeviceID, fallbackPref.DeviceName, Loc.Format("{0}（不可用）", fallbackPref.DeviceName), false));
        aiGpu.ItemsSource = choices;
        aiGpu.SelectedValue = selectedAiDeviceId;
        syncingAiGpu = false;

        agentProviderCombo.ItemsSource = new[]
        {
            Loc.Text("本地离线 VLM（Ollama / LM Studio）"),
            Loc.Text("OpenAI 兼容接口"),
            "Anthropic Claude",
            "Google Gemini"
        };
        agentProviderCombo.SelectedIndex = Math.Clamp(selectedAgentProvider ?? (int)agentSettingsStore.VlmConfig.ProviderKind, 0, 3);
    }

    private AgentVlmProviderKind SelectedAgentProviderKind() => agentProviderCombo.SelectedIndex switch
    {
        1 => AgentVlmProviderKind.OpenAICompatible,
        2 => AgentVlmProviderKind.Anthropic,
        3 => AgentVlmProviderKind.Gemini,
        _ => AgentVlmProviderKind.OfflineLocal
    };

    private void RefreshAgentSettingsSection()
    {
        var isCloud = SelectedAgentProviderKind().IsCloud();
        agentCloudKeySection.Visibility = isCloud ? Visibility.Visible : Visibility.Collapsed;
        var hasKey = agentSettingsStore.HasApiKey;
        agentApiKeyBadge.Text = hasKey ? Loc.Text("已保存至 DPAPI") : Loc.Text("未配置");
        agentApiKeyBadge.SetResourceReference(TextBlock.ForegroundProperty, hasKey ? "SelectedForeground" : "Muted");
        agentClearKeyButton.Visibility = hasKey ? Visibility.Visible : Visibility.Collapsed;
        if (!string.IsNullOrEmpty(agentApiKeyFeedbackKey))
        {
            agentApiKeyFeedback.Text = Loc.Text(agentApiKeyFeedbackKey);
            agentApiKeyFeedback.Visibility = Visibility.Visible;
        }
        else
        {
            agentApiKeyFeedback.Visibility = Visibility.Collapsed;
        }
        var consentGranted = agentSettingsStore.VlmConfig.CloudUploadConsentGranted;
        agentCloudConsentStatus.Text = consentGranted
            ? Loc.Text("云端预览上传已授权（仅传缩放 JPEG，绝不传原图）")
            : Loc.Text("首次向云端模型发送预览前将弹窗请求明确授权");
        agentRevokeConsentButton.Visibility = consentGranted ? Visibility.Visible : Visibility.Collapsed;
    }

    internal void SelectCategoryForTests(int categoryIndex)
    {
        categoryList.SelectedIndex = Math.Clamp(categoryIndex, 0, categoryPanels.Length - 1);
    }

    private void RefreshAllLocalizedText()
    {
        Title = Loc.Text("设置");
        AutomationProperties.SetName(categoryList, Loc.Text("设置"));
        for (var i = 0; i < CategoryKeys.Length; i++)
            categoryHeadings[i].Text = Loc.Text(CategoryKeys[i]);

        languageLabel.Text = Loc.Text("语言");
        AutomationProperties.SetName(language, Loc.Text("语言"));

        expansionLabel.Text = Loc.Text("面板展开模式");
        AutomationProperties.SetName(expansionMode, Loc.Text("面板展开模式"));
        expansionHint.Text = Loc.Text("常规调色面板可同时展开；几何与镜头、局部蒙版、污点修复与我的预设仍保持独占，画布吸管同时仅启用一个。");

        photoMarginsCheck.Content = Loc.Text("照片四周留白");
        AutomationProperties.SetName(photoMarginsCheck, Loc.Text("照片四周留白"));

        backendLabel.Text = Loc.Text("渲染加速");
        AutomationProperties.SetName(backend, Loc.Text("渲染加速"));
        backendHint.Text = Loc.Text("GPU 自动会在硬件不可用或显存不足时自动回退至 CPU；强制 GPU 在失败时直接报错，不静默回退。");

        aiGpuLabel.Text = Loc.Text("AI 降噪显卡");
        AutomationProperties.SetName(aiGpu, Loc.Text("AI 降噪显卡"));
        RefreshAiGpuHint();

        aiModelHeading.Text = Loc.Text("AI 降噪模型管理");
        AutomationProperties.SetName(aiModelProgress, Loc.Text("正在下载 AI 降噪模型…"));
        aiModelNotice.Text = Loc.Text("模型各自沿用上游许可（Ansel GPL-3.0、NAFNet MIT、DualDn 仅限非商业用途）。");
        aiModelDownload.Content = Loc.Text("下载模型");
        aiModelRetry.Content = Loc.Text("重试");
        aiModelCancel.Content = Loc.Text("取消");
        aiModelLicense.Content = Loc.Text("查看许可");
        aiModelRemove.Content = Loc.Text("删除已下载模型");

        cacheLabel.Text = Loc.Text("已编辑缩略图缓存");
        clearCacheButton.Content = Loc.Text("清理缓存");
        cacheReassuranceText.Text = Loc.Text("清理不会删除原照片、编辑参数、预设或已导入的外观。");

        usageConsent.Content = Loc.Text("允许使用统计");
        usagePrivacyParagraph.Text = Loc.Text(RumPrivacyKey);
        usageInstallIdParagraph.Text = Loc.Text(RumInstallIdKey);
        privacyPolicyRun.Text = Loc.Text("阿里云隐私政策");

        diagnosticsHeading.Text = Loc.Text("故障诊断与错误日志");
        if (recordingCheck != null) recordingCheck.Content = Loc.Text("记录详细诊断日志");
        if (openDiagnosticsButton != null) openDiagnosticsButton.Content = Loc.Text("上传或预览日志…");
        exportAiDiagnosticsButton.Content = Loc.Text("导出 AI 诊断包…");
        if (exportSucceeded) exportStatus.Text = Loc.Text("AI 诊断包已导出，可手动发送给开发者。");
        diagnosticsPrivacyText.Text = Loc.Text("失败时自动保存本地诊断；导出后可手动发送，不包含照片内容。");

        if (softwareUpdatesHeading != null) softwareUpdatesHeading.Text = Loc.Text("软件更新");
        if (updateButton != null) updateButton.Content = Loc.Text("软件更新…");

        agentIpcTakeoverCheck.Content = Loc.Text("外部 Agent 接管（本地 IPC）");
        agentIpcTakeoverDesc.Text = Loc.Text("默认开启，仅监听当前用户 ACL 命名管道（禁止 TCP）。首次接管前仍会弹窗确认，并支持随时“停止接管”。");
        agentModelHeading.Text = Loc.Text("暗房助手模型配置");
        agentProviderLabel.Text = Loc.Text("推理后端");
        agentEndpointLabel.Text = Loc.Text("服务端点 URL");
        agentModelLabel.Text = Loc.Text("模型名称");
        agentOfflineOnlyCheck.Content = Loc.Text("仅允许本地离线回环地址");
        agentApiKeyHeading.Text = Loc.Text("API Key（仅保存在 Windows DPAPI 本地加密库）");
        agentSaveKeyButton.Content = Loc.Text("存入 DPAPI");
        agentClearKeyButton.Content = Loc.Text("清除");
        agentRevokeConsentButton.Content = Loc.Text("撤销上传授权");
        RefreshAgentSettingsSection();

        cancelButton.Content = Loc.Text("取消");
        applyButton.Content = Loc.Text("应用");
    }

    private void RefreshAiGpuHint()
    {
        var selected = aiInventory.Selected(AIPreference.DeviceID);
        aiGpuHint.Text = IsAiBusyNow()
            ? Loc.Text("AI 任务正在运行，完成后可更换显卡。")
            : !aiInventory.IsAvailable(AIPreference.DeviceID)
                ? Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。")
                : Loc.Format("AI 降噪将使用：{0}", selected?.Name ?? "");
    }

    private void OnAiModelStateChanged(AIModelPackageState state)
    {
        if (Dispatcher.HasShutdownStarted) return;
        if (Dispatcher.CheckAccess()) RefreshAiModelSection(state);
        else Dispatcher.BeginInvoke(() => RefreshAiModelSection(state));
    }

    private void RefreshAiModelSection(AIModelPackageState modelState)
    {
        aiModelProgress.Visibility = Visibility.Collapsed;
        aiModelStatus.Visibility = Visibility.Collapsed;
        aiModelNotice.Visibility = Visibility.Collapsed;
        aiModelDownload.Visibility = Visibility.Collapsed;
        aiModelRetry.Visibility = Visibility.Collapsed;
        aiModelCancel.Visibility = Visibility.Collapsed;
        aiModelLicense.Visibility = Visibility.Collapsed;
        aiModelRemove.Visibility = Visibility.Collapsed;
        aiModelStatus.SetResourceReference(TextBlock.ForegroundProperty, "Muted");

        var busy = IsAiBusyNow();
        aiGpu.IsEnabled = !busy;
        RefreshAiGpuHint();
        var canDownload = !busy;
        var canRemove = !busy && (canRemoveAiModel?.Invoke() ?? true);

        switch (modelState.Status)
        {
            case AIModelPackageStatus.NotInstalled:
                aiModelStatus.Text = Loc.Format("尚未下载 AI 降噪模型（约 {0} MB）。", AIModelPackageException.FormatMegabytes(modelState.DownloadBytes));
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelNotice.Visibility = Visibility.Visible;
                aiModelDownload.Visibility = Visibility.Visible;
                aiModelDownload.IsEnabled = canDownload;
                aiModelLicense.Visibility = Visibility.Visible;
                break;

            case AIModelPackageStatus.Downloading:
                aiModelProgress.Visibility = Visibility.Visible;
                aiModelProgress.IsIndeterminate = modelState.DownloadBytes == 0;
                aiModelProgress.Value = modelState.DownloadBytes == 0 ? 0 : Math.Clamp((double)modelState.CompletedBytes / modelState.DownloadBytes, 0, 1);
                aiModelStatus.Text = modelState.DownloadBytes > 0
                    ? Loc.Format("正在下载 AI 降噪模型… {0} / {1} MB",
                        AIModelPackageException.FormatProgressMegabytes(modelState.CompletedBytes),
                        AIModelPackageException.FormatMegabytes(modelState.DownloadBytes))
                    : Loc.Text("正在下载 AI 降噪模型…");
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelCancel.Visibility = Visibility.Visible;
                aiModelCancel.IsEnabled = true;
                break;

            case AIModelPackageStatus.Verifying:
                aiModelProgress.Visibility = Visibility.Visible;
                aiModelProgress.IsIndeterminate = true;
                aiModelStatus.Text = Loc.Text("正在校验 AI 降噪模型…");
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelCancel.Visibility = Visibility.Visible;
                aiModelCancel.IsEnabled = true;
                break;

            case AIModelPackageStatus.Installing:
                aiModelProgress.Visibility = Visibility.Visible;
                aiModelProgress.IsIndeterminate = true;
                aiModelStatus.Text = Loc.Text("正在安装 AI 降噪模型…");
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelCancel.Visibility = Visibility.Visible;
                aiModelCancel.IsEnabled = true;
                break;

            case AIModelPackageStatus.Cancelled:
                aiModelStatus.Text = Loc.Text("已取消下载 AI 降噪模型。") + "\n" +
                    Loc.Format("尚未下载 AI 降噪模型（约 {0} MB）。", AIModelPackageException.FormatMegabytes(modelState.DownloadBytes));
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelNotice.Visibility = Visibility.Visible;
                aiModelDownload.Visibility = Visibility.Visible;
                aiModelDownload.IsEnabled = canDownload;
                aiModelLicense.Visibility = Visibility.Visible;
                break;

            case AIModelPackageStatus.Failed:
                aiModelStatus.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
                aiModelStatus.Text = modelState.Error?.LocalizedMessage ?? Loc.Text("下载或安装模型失败，请重试。");
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelNotice.Visibility = Visibility.Visible;
                aiModelRetry.Visibility = Visibility.Visible;
                aiModelRetry.IsEnabled = canDownload;
                aiModelLicense.Visibility = Visibility.Visible;
                break;

            case AIModelPackageStatus.Installed:
                if (modelState.Error != null)
                {
                    aiModelStatus.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
                    aiModelStatus.Text = modelState.Error.LocalizedMessage + "\n" +
                        Loc.Format("已下载 AI 降噪模型（约 {0} MB）。", AIModelPackageException.FormatMegabytes(modelState.UnpackedBytes));
                }
                else
                {
                    aiModelStatus.Text = modelState.UnpackedBytes > 0
                        ? Loc.Format("已下载 AI 降噪模型（约 {0} MB）。", AIModelPackageException.FormatMegabytes(modelState.UnpackedBytes))
                        : Loc.Text("已启用");
                }
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelLicense.Visibility = Visibility.Visible;
                if (modelState.IsDownloadedInstalled)
                {
                    aiModelRemove.Visibility = Visibility.Visible;
                    aiModelRemove.IsEnabled = canRemove;
                }
                break;

            default:
                aiModelStatus.Text = !RenderEngine.AIHardwareAvailable
                    ? Loc.Text("AI 降噪需要支持 DirectML 的 D3D12 硬件显卡。")
                    : Loc.Text("此构建未安装 AI 降噪模型。");
                aiModelStatus.Visibility = Visibility.Visible;
                aiModelLicense.Visibility = Visibility.Visible;
                break;
        }
    }

    private void ConfirmAndRemoveAiModel()
    {
        if (IsAiBusyNow() || !(canRemoveAiModel?.Invoke() ?? true))
        {
            RefreshAiModelSection(aiModelManager.State);
            return;
        }
        var state = aiModelManager.State;
        if (!state.IsDownloadedInstalled) return;
        var confirmed = confirmRemoveAiModel != null
            ? confirmRemoveAiModel(state)
            : MessageBox.Show(
                this,
                Loc.Format("删除后将释放约 {0} MB 磁盘空间，需要时可重新下载。", AIModelPackageException.FormatMegabytes(state.UnpackedBytes)),
                Loc.Text("确定删除已下载的 AI 降噪模型？"),
                MessageBoxButton.YesNo,
                MessageBoxImage.Warning,
                MessageBoxResult.No) == MessageBoxResult.Yes;
        if (!confirmed) return;
        if (IsAiBusyNow() || !(canRemoveAiModel?.Invoke() ?? true) || !aiModelManager.State.IsDownloadedInstalled)
        {
            RefreshAiModelSection(aiModelManager.State);
            return;
        }
        beforeRemoveAiModel?.Invoke();
        aiModelManager.RemoveDownloadedModel();
    }

    private void RefreshCacheSection()
    {
        cacheSizeText.Text = FormatCacheMegabytes(cachedCacheSizeBytes ?? 0L);
        clearCacheButton.IsEnabled = !clearingCache;
        if (cacheCleared)
        {
            cacheFeedbackText.Text = Loc.Text("已清理缓存。");
            cacheFeedbackText.Visibility = Visibility.Visible;
        }
    }

    private void RefreshCacheSizeAsync()
    {
        var revision = ++cacheOperationRevision;
        var directory = cacheDirectory;
        _ = Task.Run(() => ComputeCacheSizeBytes(directory)).ContinueWith(task =>
        {
            if (task.IsFaulted || task.IsCanceled || unsubscribed || Dispatcher.HasShutdownStarted) return;
            var bytes = task.Result;
            Dispatcher.BeginInvoke(() =>
            {
                if (unsubscribed || Dispatcher.HasShutdownStarted || revision != cacheOperationRevision) return;
                cachedCacheSizeBytes = bytes;
                RefreshCacheSection();
            });
        }, TaskScheduler.Default);
    }

    internal async Task ClearCacheAsync()
    {
        if (clearingCache) return;
        clearingCache = true;
        var revision = ++cacheOperationRevision;
        RefreshCacheSection();
        var directory = cacheDirectory;
        try
        {
            var remainingBytes = await Task.Run(() =>
            {
                ClearCacheDirectoryFiles(directory);
                return ComputeCacheSizeBytes(directory);
            });
            if (unsubscribed || Dispatcher.HasShutdownStarted) return;
            onClearEditedPreviews?.Invoke();
            if (revision == cacheOperationRevision)
                cachedCacheSizeBytes = remainingBytes;
            cacheCleared = true;
        }
        finally
        {
            clearingCache = false;
            if (!unsubscribed && !Dispatcher.HasShutdownStarted)
                RefreshCacheSection();
        }
    }

    internal static long ComputeCacheSizeBytes(string? directory)
    {
        if (string.IsNullOrWhiteSpace(directory) || !Directory.Exists(directory)) return 0L;
        try
        {
            long total = 0;
            foreach (var file in new DirectoryInfo(directory).EnumerateFiles("*", SearchOption.TopDirectoryOnly))
            {
                if ((file.Attributes & FileAttributes.ReparsePoint) != 0) continue;
                if (!file.Extension.Equals(".preview", StringComparison.OrdinalIgnoreCase) &&
                    !file.Extension.Equals(".tmp", StringComparison.OrdinalIgnoreCase)) continue;
                try { total += file.Length; }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            return total;
        }
        catch (IOException) { return 0L; }
        catch (UnauthorizedAccessException) { return 0L; }
    }

    internal static void ClearCacheDirectoryFiles(string? directory)
    {
        if (string.IsNullOrWhiteSpace(directory) || !Directory.Exists(directory)) return;
        try
        {
            foreach (var file in new DirectoryInfo(directory).EnumerateFiles("*", SearchOption.TopDirectoryOnly))
            {
                if ((file.Attributes & FileAttributes.ReparsePoint) != 0) continue;
                if (!file.Extension.Equals(".preview", StringComparison.OrdinalIgnoreCase) &&
                    !file.Extension.Equals(".tmp", StringComparison.OrdinalIgnoreCase)) continue;
                try { file.Delete(); }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    internal static string FormatCacheMegabytes(long bytes)
    {
        if (bytes <= 0) return string.Format(CultureInfo.GetCultureInfo(Loc.Language), "{0:0.0} MB", 0.0);
        var mb = Math.Max(0.01, bytes / (1024.0 * 1024.0));
        return string.Format(CultureInfo.GetCultureInfo(Loc.Language), "{0:0.0#} MB", mb);
    }

    private async void UsageConsentChanged(object sender, RoutedEventArgs e)
    {
        if (refreshingUsage) return;
        var requested = usageConsent.IsChecked == true;
        if (requested == analytics.ConsentGiven)
        {
            RefreshUsageSection();
            return;
        }
        await analytics.SetConsentAsync(requested);
        RefreshUsageSection();
    }

    private void OnUsageChanged(object? sender, PropertyChangedEventArgs e) =>
        Dispatcher.BeginInvoke(RefreshUsageSection);

    private void RefreshUsageSection()
    {
        refreshingUsage = true;
        usageConsent.IsEnabled = analytics.CanEnable || analytics.ConsentGiven;
        usageConsent.IsChecked = analytics.ConsentGiven;
        usageStatus.Text = Loc.Text(string.IsNullOrEmpty(analytics.StorageWarning) ? analytics.Status : analytics.StorageWarning);
        refreshingUsage = false;
    }

    private void OpenLink(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }
        catch (Win32Exception) { MessageBox.Show(this, Loc.Text("无法打开链接，请检查默认浏览器设置。"), Title); }
    }
}
