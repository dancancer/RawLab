using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Documents;
using RawLab.Windows.Agent;

namespace RawLab.Windows;

public sealed partial class SettingsWindow
{
    private void BuildGeneralCategory(bool currentPhotoMargins)
    {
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
        BuildCaptureSharpeningGeneralSection(generalPanel);
    }

    private void BuildPerformanceCategory()
    {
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
    }

    private void BuildStorageCategory()
    {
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
    }

    private void BuildPrivacyCategory(
        DiagnosticSessionStore? diagnosticSession,
        Func<Window, Task<bool>>? exportDiagnostics,
        bool hasReport,
        Action? openSoftwareUpdates)
    {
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
    }

    private void BuildAssistantCategory()
    {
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
        modelStack.Children.Add(BuildAssistantProviderModelRow());

        modelStack.Children.Add(agentEndpointLabel);
        AutomationProperties.SetAutomationId(agentEndpointBox, "settings.agent.endpointUrl");
        modelStack.Children.Add(agentEndpointBox);
        AutomationProperties.SetAutomationId(agentOfflineOnlyCheck, "settings.agent.offlineOnly");
        modelStack.Children.Add(agentOfflineOnlyCheck);

        var initialVlm = agentSettingsStore.VlmConfig;
        agentEndpointBox.Text = initialVlm.EndpointUrl;
        agentModelBox.Text = initialVlm.ModelName;
        agentOfflineOnlyCheck.IsChecked = initialVlm.OfflineOnly;

        agentProviderCombo.SelectionChanged += (_, _) => OnAgentProviderSelectionChanged();

        BuildAssistantCloudKeySection();
        modelStack.Children.Add(agentCloudKeySection);
        modelCard.Child = modelStack;
        assistantPanel.Children.Add(modelCard);
        assistantPanel.Children.Add(BuildAssistantSkillCard());
    }

    private Grid BuildAssistantProviderModelRow()
    {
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
        return providerModelRow;
    }

    private void OnAgentProviderSelectionChanged()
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
    }

    private void BuildAssistantCloudKeySection()
    {
        agentCloudKeySection.Children.Add(new Separator { Margin = new Thickness(0, 4, 0, 10) });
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
    }

    private void BuildDialogShell()
    {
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
        applyButton.Click += (_, _) => ApplyAndAcceptSettings();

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
    }

    private void ApplyAndAcceptSettings()
    {
        if (!CommitCaptureSharpeningInput()) return;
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
}
