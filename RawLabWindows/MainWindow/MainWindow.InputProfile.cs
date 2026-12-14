using System.Windows;
using System.Windows.Controls;

namespace RawLab.Windows;

public partial class MainWindow
{
    private IReadOnlyList<DngEmbeddedProfileEntry> dngEmbeddedInputProfiles = [];
    private IReadOnlyList<StoredCameraInputProfileRecord> importedCameraInputProfiles = [];
    private bool inputProfileMissing;
    private string? inputProfileError;
    private bool importingCameraInputProfile;
    private bool syncingInputProfileUi;
    private long inputProfileCatalogRevision = -1;
    private long inputProfileStatusEpoch;
    private long inputProfileImportEpoch;

    private sealed record InputProfilePickerChoice(
        string Kind,
        string Label,
        DngEmbeddedProfileEntry? DngEntry = null,
        StoredCameraInputProfileRecord? ImportedRecord = null,
        string? MissingSha256 = null)
    {
        public override string ToString() => Label;
    }

    private void ResetCameraInputProfileUiState()
    {
        dngEmbeddedInputProfiles = [];
        importedCameraInputProfiles = [];
        inputProfileMissing = false;
        inputProfileError = null;
        importingCameraInputProfile = false;
        inputProfileCatalogRevision = -1;
        ++inputProfileStatusEpoch;
        ++inputProfileImportEpoch;
    }

    private void RefreshCameraInputProfileStatusAsync()
    {
        var file = documentController.File;
        var settings = documentController.Settings;
        var profile = settings.InputProfile;
        if (file == null ||
            profile == null ||
            !profile.IsDcpFile ||
            !EditorAdjustmentRules.ShowsCameraInputProfileSection(PhotoInput.IsRaw(file), PhotoInput.IsX3f(file), settings))
        {
            ++inputProfileStatusEpoch;
            inputProfileMissing = false;
            inputProfileError = null;
            RefreshCameraInputProfileControls();
            return;
        }

        var expectedOpen = documentController.OpenRevision;
        var expectedEpoch = ++inputProfileStatusEpoch;
        var directory = documentController.Paths.CameraInputProfilesDirectory;
        _ = Task.Run(() => CameraInputProfileStore.ResolvePathIfValid(profile, directory))
            .ContinueWith(task =>
            {
                if (documentController.Closing) return;
                Dispatcher.BeginInvoke(() =>
                {
                    if (documentController.Closing ||
                        documentController.OpenRevision != expectedOpen ||
                        inputProfileStatusEpoch != expectedEpoch ||
                        documentController.Settings.InputProfile != profile)
                    {
                        return;
                    }
                    inputProfileMissing = task.IsFaulted || task.Result == null;
                    RefreshCameraInputProfileControls();
                });
            }, TaskScheduler.Default);
    }

    private void RefreshCameraInputProfileCatalogAsync(bool force = false)
    {
        var file = documentController.File;
        if (file == null) return;
        var openRev = documentController.OpenRevision;
        if (!force && inputProfileCatalogRevision == openRev)
        {
            RefreshCameraInputProfileStatusAsync();
            return;
        }
        var isRaw = PhotoInput.IsRaw(file);
        var isX3f = PhotoInput.IsX3f(file);
        var directory = documentController.Paths.CameraInputProfilesDirectory;
        var epoch = ++inputProfileStatusEpoch;
        _ = Task.Run(() =>
        {
            IReadOnlyList<DngEmbeddedProfileEntry> dngList = [];
            if (isRaw && !isX3f && Native.IsNativeLibraryAvailable())
            {
                try { dngList = DefaultCameraInputProfileGateway.Instance.ListDngEmbeddedProfiles(file); }
                catch { dngList = []; }
            }
            IReadOnlyList<StoredCameraInputProfileRecord> importedList = [];
            try { importedList = CameraInputProfileStore.ListImportedProfiles(directory); }
            catch { importedList = []; }
            return (dngList, importedList);
        }).ContinueWith(task =>
        {
            if (documentController.Closing || task.IsFaulted) return;
            var (dngList, importedList) = task.Result;
            Dispatcher.BeginInvoke(() =>
            {
                if (documentController.Closing ||
                    documentController.OpenRevision != openRev ||
                    inputProfileStatusEpoch != epoch)
                {
                    return;
                }
                inputProfileCatalogRevision = openRev;
                dngEmbeddedInputProfiles = dngList;
                importedCameraInputProfiles = importedList;
                RefreshCameraInputProfileStatusAsync();
            });
        }, TaskScheduler.Default);
    }

    private void RefreshCameraInputProfileControls()
    {
        var file = documentController.File;
        var settings = documentController.Settings;
        var isRaw = file != null && PhotoInput.IsRaw(file);
        var isX3f = PhotoInput.IsX3f(file);
        var show = EditorAdjustmentRules.ShowsCameraInputProfileSection(isRaw, isX3f, settings);
        CameraInputProfilePanel.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
        if (!show) return;

        var locked = documentController.Exporting ||
            canvasController.Transform.Active ||
            inspectorController.PendingAllReset != null ||
            importingCameraInputProfile;
        var canEdit = EditorAdjustmentRules.CanEditCameraInputProfile(isRaw, isX3f, settings, locked);
        var active = settings.InputProfile;

        var choices = new List<InputProfilePickerChoice>
        {
            new("embedded", Loc.Text("内嵌矩阵")),
        };
        foreach (var entry in dngEmbeddedInputProfiles)
        {
            choices.Add(new("dng", Loc.Format("DNG 内嵌：{0}", entry.DisplayName), DngEntry: entry));
        }
        foreach (var record in importedCameraInputProfiles)
        {
            choices.Add(new("dcp", record.DisplayName, ImportedRecord: record));
        }

        int selectedIndex = 0;
        if (active != null)
        {
            if (active.IsDngEmbedded)
            {
                var idx = choices.FindIndex(c => c.Kind == "dng" && c.DngEntry?.DngProfileIndex == active.DngProfileIndex);
                if (idx >= 0)
                {
                    selectedIndex = idx;
                }
                else
                {
                    choices.Add(new("dng-active", Loc.Format("DNG 内嵌：{0}", active.DisplayName)));
                    selectedIndex = choices.Count - 1;
                }
            }
            else if (active.IsDcpFile)
            {
                var idx = choices.FindIndex(c => c.Kind == "dcp" && string.Equals(c.ImportedRecord?.Sha256, active.Sha256, StringComparison.Ordinal));
                if (idx >= 0)
                {
                    selectedIndex = idx;
                }
                else
                {
                    choices.Add(new("dcp-missing", active.DisplayName, MissingSha256: active.Sha256));
                    selectedIndex = choices.Count - 1;
                }
            }
        }

        syncingInputProfileUi = true;
        try
        {
            CameraInputProfilePicker.ItemsSource = choices;
            CameraInputProfilePicker.SelectedIndex = selectedIndex;
            CameraInputProfilePicker.IsEnabled = canEdit;
            ImportCameraInputProfileButton.IsEnabled = canEdit;

            var showMissing = inputProfileMissing && active is { IsDcpFile: true };
            CameraInputProfileMissingPanel.Visibility = showMissing ? Visibility.Visible : Visibility.Collapsed;
            ReimportCameraInputProfileButton.IsEnabled = canEdit;
            FallbackCameraInputProfileButton.IsEnabled = canEdit;

            CameraInputProfileFlagsPanel.Visibility = active != null ? Visibility.Visible : Visibility.Collapsed;
            if (active != null)
            {
                InputProfileHueSatMapCheck.IsChecked = active.HueSatMap;
                InputProfileLookTableCheck.IsChecked = active.LookTable;
                InputProfileToneCurveCheck.IsChecked = active.ToneCurve;
            }
            InputProfileHueSatMapCheck.IsEnabled = canEdit;
            InputProfileLookTableCheck.IsEnabled = canEdit;
            InputProfileToneCurveCheck.IsEnabled = canEdit;

            CameraInputProfileErrorText.Text = inputProfileError ?? string.Empty;
            CameraInputProfileErrorText.Visibility = string.IsNullOrEmpty(inputProfileError)
                ? Visibility.Collapsed
                : Visibility.Visible;
        }
        finally
        {
            syncingInputProfileUi = false;
        }
    }

    private void CameraInputProfileChanged(object sender, SelectionChangedEventArgs e)
    {
        if (syncingInputProfileUi || !documentController.Ready || documentController.Syncing ||
            documentController.Exporting || canvasController.Transform.Active ||
            inspectorController.PendingAllReset != null || importingCameraInputProfile ||
            documentController.File == null)
        {
            return;
        }
        if (CameraInputProfilePicker.SelectedItem is not InputProfilePickerChoice choice) return;

        var existing = documentController.Settings.InputProfile;
        if (choice.Kind == "embedded")
        {
            inputProfileMissing = false;
            inputProfileError = null;
            if (existing != null)
            {
                documentController.Settings.InputProfile = null;
                MarkEdited();
                RefreshControls();
                Schedule();
            }
            else
            {
                RefreshCameraInputProfileControls();
            }
            return;
        }

        if (choice.Kind == "dng" && choice.DngEntry is { } entry)
        {
            var next = new CameraInputProfileSettings
            {
                Source = CameraInputProfileSources.DngEmbedded,
                DngProfileIndex = entry.DngProfileIndex,
                ProfileName = entry.DisplayName,
                UniqueCameraModel = string.IsNullOrWhiteSpace(entry.UniqueCameraModel) ? null : entry.UniqueCameraModel.Trim(),
                HueSatMap = existing?.HueSatMap ?? true,
                LookTable = existing?.LookTable ?? true,
                ToneCurve = existing?.ToneCurve ?? false,
            };
            inputProfileMissing = false;
            inputProfileError = null;
            if (existing != next)
            {
                documentController.Settings.InputProfile = next;
                MarkEdited();
                RefreshControls();
                Schedule();
            }
            else
            {
                RefreshCameraInputProfileControls();
            }
            return;
        }

        if (choice.Kind == "dcp" && choice.ImportedRecord is { } record)
        {
            SelectImportedCameraInputProfileAsync(record);
        }
    }

    private void SelectImportedCameraInputProfileAsync(StoredCameraInputProfileRecord record)
    {
        var file = documentController.File;
        if (file == null) return;
        var existing = documentController.Settings.InputProfile;
        var candidate = new CameraInputProfileSettings
        {
            Source = CameraInputProfileSources.DcpFile,
            Sha256 = record.Sha256,
            ProfileName = record.DisplayName,
            UniqueCameraModel = string.IsNullOrWhiteSpace(record.UniqueCameraModel) ? null : record.UniqueCameraModel.Trim(),
            HueSatMap = existing?.HueSatMap ?? true,
            LookTable = existing?.LookTable ?? true,
            ToneCurve = existing?.ToneCurve ?? false,
        };
        var expectedOpen = documentController.OpenRevision;
        var expectedEdit = documentController.EditRevision;
        var expectedEpoch = ++inputProfileStatusEpoch;
        var directory = documentController.Paths.CameraInputProfilesDirectory;
        inputProfileError = null;
        RefreshCameraInputProfileControls();

        _ = Task.Run(() =>
        {
            var verifiedPath = CameraInputProfileStore.VerifiedPath(candidate, directory);
            if (!Native.IsNativeLibraryAvailable())
                throw CameraInputProfileStoreException.IoFailed();
            var probe = DefaultCameraInputProfileGateway.Instance.Probe(verifiedPath, file);
            if (probe.ErrorCode != (uint)Native.CameraInputProfileError.Ok)
                throw CameraInputProfileStoreException.Incompatible(probe.ErrorCode);
            if (!probe.MatchesRaw)
            {
                var rawErr = probe.RawErrorCode != (uint)Native.CameraInputProfileError.Ok
                    ? probe.RawErrorCode
                    : (uint)Native.CameraInputProfileError.CameraModelMismatch;
                throw CameraInputProfileStoreException.Incompatible(rawErr);
            }
            return candidate;
        }).ContinueWith(task =>
        {
            if (documentController.Closing) return;
            Dispatcher.BeginInvoke(() =>
            {
                if (documentController.Closing ||
                    documentController.OpenRevision != expectedOpen ||
                    documentController.EditRevision != expectedEdit ||
                    inputProfileStatusEpoch != expectedEpoch)
                {
                    return;
                }
                if (task.IsFaulted)
                {
                    var err = task.Exception?.GetBaseException();
                    inputProfileError = err is CameraInputProfileStoreException storeErr
                        ? storeErr.Message
                        : Loc.Text("相机配置文件校验失败。");
                    RefreshCameraInputProfileControls();
                    return;
                }
                var verified = task.Result;
                inputProfileMissing = false;
                inputProfileError = null;
                if (documentController.Settings.InputProfile != verified)
                {
                    documentController.Settings.InputProfile = verified;
                    MarkEdited();
                    RefreshControls();
                }
                else
                {
                    RefreshCameraInputProfileControls();
                }
                Schedule();
            });
        }, TaskScheduler.Default);
    }

    private void UseEmbeddedMatrixInputProfileClicked(object sender, RoutedEventArgs e)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
            canvasController.Transform.Active || inspectorController.PendingAllReset != null ||
            importingCameraInputProfile || documentController.File == null)
        {
            return;
        }
        inputProfileMissing = false;
        inputProfileError = null;
        if (documentController.Settings.InputProfile != null)
        {
            documentController.Settings.InputProfile = null;
            MarkEdited();
            RefreshControls();
            Schedule();
        }
        else
        {
            RefreshCameraInputProfileControls();
        }
    }

    private void CameraInputProfileFlagClicked(object sender, RoutedEventArgs e)
    {
        if (syncingInputProfileUi || !documentController.Ready || documentController.Syncing ||
            documentController.Exporting || canvasController.Transform.Active ||
            inspectorController.PendingAllReset != null || importingCameraInputProfile ||
            documentController.File == null)
        {
            return;
        }
        if (documentController.Settings.InputProfile is not { } active) return;
        var next = active with
        {
            HueSatMap = InputProfileHueSatMapCheck.IsChecked == true,
            LookTable = InputProfileLookTableCheck.IsChecked == true,
            ToneCurve = InputProfileToneCurveCheck.IsChecked == true,
        };
        if (next == active) return;
        inputProfileError = null;
        documentController.Settings.InputProfile = next;
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private async void ImportCameraInputProfileClicked(object sender, RoutedEventArgs e)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
            canvasController.Transform.Active || inspectorController.PendingAllReset != null ||
            importingCameraInputProfile || documentController.File == null)
        {
            return;
        }
        var picker = new Microsoft.Win32.OpenFileDialog
        {
            Title = Loc.Text("导入 DCP…"),
            Filter = "DCP (*.dcp)|*.dcp",
            CheckFileExists = true,
        };
        if (picker.ShowDialog(this) != true) return;

        var file = documentController.File;
        if (file == null) return;
        var existing = documentController.Settings.InputProfile;
        var expectedOpen = documentController.OpenRevision;
        var expectedEdit = documentController.EditRevision;
        var expectedImportEpoch = ++inputProfileImportEpoch;
        var directory = documentController.Paths.CameraInputProfilesDirectory;
        importingCameraInputProfile = true;
        inputProfileError = null;
        RefreshCameraInputProfileControls();

        try
        {
            var (installed, refreshedList) = await Task.Run(() =>
            {
                if (!Native.IsNativeLibraryAvailable())
                    throw CameraInputProfileStoreException.IoFailed();
                var res = CameraInputProfileStore.InstallFromFile(picker.FileName, file, directory);
                var list = CameraInputProfileStore.ListImportedProfiles(directory);
                return (res, list);
            });
            if (documentController.Closing ||
                documentController.OpenRevision != expectedOpen ||
                documentController.EditRevision != expectedEdit ||
                inputProfileImportEpoch != expectedImportEpoch)
            {
                return;
            }
            var next = installed.Settings with
            {
                HueSatMap = existing?.HueSatMap ?? true,
                LookTable = existing?.LookTable ?? true,
                ToneCurve = existing?.ToneCurve ?? false,
            };
            importedCameraInputProfiles = refreshedList;
            inputProfileMissing = false;
            inputProfileError = null;
            importingCameraInputProfile = false;
            if (documentController.Settings.InputProfile != next)
            {
                documentController.Settings.InputProfile = next;
                MarkEdited();
                RefreshControls();
            }
            else
            {
                RefreshCameraInputProfileControls();
            }
            Schedule();
        }
        catch (Exception ex)
        {
            if (documentController.Closing || inputProfileImportEpoch != expectedImportEpoch) return;
            importingCameraInputProfile = false;
            inputProfileError = ex is CameraInputProfileStoreException storeErr
                ? storeErr.Message
                : Loc.Text("相机配置文件校验失败。");
            RefreshCameraInputProfileControls();
        }
        finally
        {
            if (!documentController.Closing && inputProfileImportEpoch == expectedImportEpoch && importingCameraInputProfile)
            {
                importingCameraInputProfile = false;
                RefreshCameraInputProfileControls();
            }
        }
    }
}
