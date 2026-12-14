import RawLabKit
import RawLabNative
import SwiftUI
import UniformTypeIdentifiers

struct IOSCameraInputProfileControls: View {
    let coordinator: EditorCoordinator
    let viewModel: RawEditorViewModel
    @State private var showingDCPImporter = false

    private var settings: RawSettings { coordinator.settings }

    private var selectionLabel: String {
        guard let profile = settings.inputProfile else {
            return L10n.text("内嵌矩阵")
        }
        switch profile.source {
        case .dngEmbedded:
            return L10n.format("DNG 内嵌：%@", profile.displayName)
        case .dcpFile:
            return profile.displayName
        }
    }

    private var dcpContentTypes: [UTType] {
        [UTType(filenameExtension: "dcp", conformingTo: .data) ?? .data]
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(L10n.text("相机输入配置"))
                Spacer()
                Menu {
                    Button(L10n.text("内嵌矩阵")) {
                        viewModel.inputProfileError = nil
                        viewModel.inputProfileMissing = false
                        coordinator.selectEmbeddedMatrixInputProfile()
                    }
                    if !viewModel.dngEmbeddedProfiles.isEmpty {
                        Divider()
                        ForEach(viewModel.dngEmbeddedProfiles, id: \.dngProfileIndex) { entry in
                            Button(L10n.format("DNG 内嵌：%@", entry.displayName)) {
                                viewModel.inputProfileError = nil
                                viewModel.inputProfileMissing = false
                                let profile = CameraInputProfileSettings(
                                    source: .dngEmbedded,
                                    sha256: nil,
                                    dngProfileIndex: entry.dngProfileIndex,
                                    profileName: entry.profileName.isEmpty ? nil : entry.profileName,
                                    uniqueCameraModel: entry.uniqueCameraModel.isEmpty ? nil : entry.uniqueCameraModel,
                                    hueSatMap: settings.inputProfile?.hueSatMap ?? true,
                                    lookTable: settings.inputProfile?.lookTable ?? true,
                                    toneCurve: settings.inputProfile?.toneCurve ?? false
                                )
                                coordinator.applyCameraInputProfile(profile)
                            }
                        }
                    }
                    if !viewModel.importedInputProfiles.isEmpty {
                        Divider()
                        ForEach(viewModel.importedInputProfiles, id: \.sha256) { record in
                            Button(record.displayName) {
                                viewModel.selectImportedInputProfile(record, currentSettings: settings) { profile in
                                    coordinator.applyCameraInputProfile(profile)
                                }
                            }
                        }
                    }
                    Divider()
                    Button(L10n.text("导入 DCP…")) {
                        showingDCPImporter = true
                    }
                } label: {
                    HStack(spacing: 4) {
                        Text(selectionLabel)
                            .lineLimit(1)
                            .truncationMode(.tail)
                        Image(systemName: "chevron.up.chevron.down")
                            .font(.caption2)
                    }
                    .foregroundStyle(.secondary)
                }
                .disabled(!coordinator.canEditCameraInputProfile || viewModel.isImportingInputProfile)
                .accessibilityIdentifier("processing.inputProfile.picker")
            }

            if viewModel.inputProfileMissing {
                VStack(alignment: .leading, spacing: 6) {
                    Text(L10n.text("相机输入配置缺失，当前已回退为内嵌矩阵，原编辑记录保持不变。"))
                        .font(.caption)
                        .foregroundStyle(.orange)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("processing.inputProfile.missing")
                    HStack(spacing: 12) {
                        Button(L10n.text("重新导入 DCP…")) {
                            showingDCPImporter = true
                        }
                        .buttonStyle(.borderless)
                        .font(.caption)
                        .disabled(!coordinator.canEditCameraInputProfile || viewModel.isImportingInputProfile)
                        .accessibilityIdentifier("processing.inputProfile.reimport")

                        Button(L10n.text("改用内嵌矩阵")) {
                            viewModel.inputProfileError = nil
                            viewModel.inputProfileMissing = false
                            coordinator.selectEmbeddedMatrixInputProfile()
                        }
                        .buttonStyle(.borderless)
                        .font(.caption)
                        .disabled(!coordinator.canEditCameraInputProfile || viewModel.isImportingInputProfile)
                        .accessibilityIdentifier("processing.inputProfile.fallback")
                    }
                }
            } else if let profile = settings.inputProfile {
                Toggle(L10n.text("基础表（HueSatMap）"), isOn: Binding(
                    get: { profile.hueSatMap },
                    set: { coordinator.setInputProfileHueSatMap($0) }
                ))
                .disabled(!coordinator.canEditCameraInputProfile)
                .accessibilityIdentifier("processing.inputProfile.hueSatMap")

                Toggle(L10n.text("外观表（LookTable）"), isOn: Binding(
                    get: { profile.lookTable },
                    set: { coordinator.setInputProfileLookTable($0) }
                ))
                .disabled(!coordinator.canEditCameraInputProfile)
                .accessibilityIdentifier("processing.inputProfile.lookTable")

                Toggle(L10n.text("DCP 色调曲线"), isOn: Binding(
                    get: { profile.toneCurve },
                    set: { coordinator.setInputProfileToneCurve($0) }
                ))
                .disabled(!coordinator.canEditCameraInputProfile)
                .accessibilityIdentifier("processing.inputProfile.toneCurve")

                Text(L10n.text("开启后将与 RawLab 显示曲线叠加，观感更接近 Adobe。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("processing.inputProfile.toneCurve.caption")
            }

            if let error = viewModel.inputProfileError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("processing.inputProfile.error")
            }
        }
        .onAppear {
            viewModel.refreshInputProfileOptions(settings: settings)
        }
        .onChange(of: viewModel.sourceRevision) { _, _ in
            viewModel.refreshInputProfileOptions(settings: settings)
        }
        .onChange(of: settings.inputProfile) { _, _ in
            viewModel.refreshInputProfileStatus(settings: settings)
        }
        .fileImporter(
            isPresented: $showingDCPImporter,
            allowedContentTypes: dcpContentTypes,
            allowsMultipleSelection: false
        ) { result in
            switch result {
            case .success(let urls):
                guard let url = urls.first else { return }
                viewModel.importCameraInputProfile(from: url, currentSettings: settings) { profile in
                    coordinator.applyCameraInputProfile(profile)
                }
            case .failure(let error):
                if (error as NSError).code != NSUserCancelledError {
                    viewModel.inputProfileError = CameraInputProfileStoreError.ioFailed.localizedMessage
                }
            }
        }
    }
}
