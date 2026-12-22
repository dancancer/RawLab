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

public sealed partial class SettingsWindow : Window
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
    private CheckBox? recordingCheck;
    private Button? openDiagnosticsButton;
    private Button exportAiDiagnosticsButton = null!;
    private readonly TextBlock exportStatus = new() { TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock diagnosticsPrivacyText = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) };
    private TextBlock? softwareUpdatesHeading;
    private Button? updateButton;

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
            currentPhotoMargins: new InspectorPreferenceStore(appPaths.InspectorPreferencesPath).ReadPhotoMargins(),
            currentCaptureSharpeningDefaults: new CaptureSharpeningPreferenceStore(appPaths.CaptureSharpeningPreferencesPath).Read()) { }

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
        DarkroomAgentSettingsStore? agentSettings = null,
        CaptureSharpeningDefaults? currentCaptureSharpeningDefaults = null)
    {
        var resolvedPaths = appPaths ?? AppPaths.Default;
        agentSettingsStore = agentSettings ?? new DarkroomAgentSettingsStore(Path.Combine(resolvedPaths.Root, "Agent"));
        initialCaptureSharpeningDefaults = (currentCaptureSharpeningDefaults ?? new CaptureSharpeningPreferenceStore(resolvedPaths.CaptureSharpeningPreferencesPath).Read()).Normalized();
        captureSharpeningRadiusPx = initialCaptureSharpeningDefaults.RadiusPx;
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

        BuildGeneralCategory(currentPhotoMargins);
        BuildPerformanceCategory();
        BuildStorageCategory();
        BuildPrivacyCategory(diagnosticSession, exportDiagnostics, hasReport, openSoftwareUpdates);
        BuildAssistantCategory();
        BuildDialogShell();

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
        var currentCaptureSharpeningRadiusMode = captureSharpeningRadiusModeCombo.SelectedIndex >= 0 ? captureSharpeningRadiusModeCombo.SelectedIndex : (int?)null;
        var currentAiDevice = AIPreference.DeviceID;
        PopulateLocalizedSelections(
            selectedCategory: currentCategory,
            selectedLanguage: Loc.Preference,
            selectedExpansion: currentExpansion,
            selectedBackend: currentBackend,
            selectedAiDeviceId: currentAiDevice,
            selectedAgentProvider: currentProvider,
            selectedCaptureSharpeningRadiusMode: currentCaptureSharpeningRadiusMode);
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
        int? selectedAgentProvider = null,
        int? selectedCaptureSharpeningRadiusMode = null)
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
        PopulateCaptureSharpeningSelections(selectedCaptureSharpeningRadiusMode);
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
        RefreshCaptureSharpeningLocalizedText();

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
        RefreshAssistantSkillSection();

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

    private void OpenLink(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }
        catch (Win32Exception) { MessageBox.Show(this, Loc.Text("无法打开链接，请检查默认浏览器设置。"), Title); }
    }
}
