import RawLabKit
import ImageIO
import PhotosUI
import SwiftUI

struct BatchExportView: View {
    @Environment(\.locale) private var localizationLocale
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @Bindable var model: BatchExportModel
    @Environment(\.dismiss) private var dismiss
    @State private var pickerItems: [PhotosPickerItem] = []
    @State private var showingFileImporter = false
    @State private var selectedTarget: BatchTarget?
    @State private var confirmTarget: BatchTarget?
    @State private var showDiscard = false
    @State private var exportSizeValid = true

    var body: some View {
        let _ = localizationLocale
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if model.job.settingsMode == .uniformFrozen {
                        sourceSection
                        settingsSection
                    } else {
                        Text(L10n.text("每张照片使用确认时冻结的独立调整。"))
                            .font(.callout).foregroundStyle(.secondary).padding(20)
                        ForEach(model.job.targets) { target in
                            if let frozen = target.frozen {
                                DisclosureGroup(target.displayName) {
                                    Text(L10n.text(frozen.lookName ?? "中性"))
                                    IOSBatchSettingsRows(settings: frozen.settings, isRaw: target.sourceKind == .raw)
                                }.padding(.horizontal, 20).padding(.vertical, 6)
                            }
                        }
                    }
                    targetsSection
                    outputSection
                    if let message = model.validationMessage {
                        VStack(alignment: .leading, spacing: 10) {
                            Label(message, systemImage: "exclamationmark.triangle")
                                .foregroundStyle(.orange).font(.footnote)
                            Button(L10n.text("打开系统设置")) {
                                if let url = URL(string: UIApplication.openSettingsURLString) { UIApplication.shared.open(url) }
                            }.font(.footnote)
                        }.padding(20).accessibilityIdentifier("batch.validation")
                    }
                }
            }
            .safeAreaInset(edge: .bottom) { actionBar }
            .navigationTitle(model.stateTitle)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button(L10n.text("返回")) { close() }.disabled(model.isRunning || model.isPreparing)
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Menu {
                        Button(L10n.text("放弃任务"), role: .destructive) { showDiscard = true }
                    } label: { Image(systemName: "ellipsis") }
                        .accessibilityLabel(L10n.text("任务操作")).disabled(model.isRunning || model.isPreparing)
                }
            }
            .sheet(item: $selectedTarget) { target in
                TargetEffectInspectionView(model: model, target: target)
            }
            .sheet(isPresented: Binding(get: { model.shouldPresentFileExport },
                                        set: { model.shouldPresentFileExport = $0 }) ) {
                if let urls = model.fileExportURLs {
                    FileExportPicker(urls: urls) { model.finishFileExport($0) }
                }
            }
            .onChange(of: pickerItems) { _, items in
                guard !items.isEmpty else { return }
                pickerItems = []
                Task { await model.addPickerItems(items) }
            }
            .fileImporter(isPresented: $showingFileImporter,
                          allowedContentTypes: PhotoImportFile.photoPickerContentTypes,
                          allowsMultipleSelection: true) { result in
                guard let urls = try? result.get() else { return }
                Task { await model.addFiles(urls) }
            }
            .confirmationDialog(L10n.text("放弃此任务？已保存的照片会保留。"), isPresented: $showDiscard, titleVisibility: .visible) {
                Button(L10n.text("放弃任务"), role: .destructive) { if model.discard() { dismiss() } }
            }
            .confirmationDialog(confirmTarget?.displayName ?? L10n.text("核对保存结果"),
                isPresented: Binding(get: { model.job.outputFormat.publishesToPhotos && confirmTarget != nil },
                                     set: { if !$0 { confirmTarget = nil } }),
                titleVisibility: .visible) {
                if let target = confirmTarget {
                    Button(L10n.text("已在照片图库中确认保存")) { model.confirmPublication(id: target.id, saved: true) }
                    Button(L10n.text("尚未保存，允许重新导出")) { model.confirmPublication(id: target.id, saved: false) }
                }
            } message: { Text(L10n.text("中断发生在写入照片图库时，请核对后选择，避免重复生成。")) }
        }
        .preferredColorScheme(.dark).tint(.yellow)
        .interactiveDismissDisabled(model.isRunning || model.isPreparing)
        .onDisappear {
            model.cancelBatchSizeEstimate(clearSizeCache: true)
            if model.isRunning { model.cancel() }
        }
    }

    private var sourceSection: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(L10n.text("调整来源")).font(.title3.weight(.semibold))
            HStack(spacing: 14) {
                BatchPhotoThumbnail(sourceFile: model.job.source.sourceFile)
                    .frame(width: 92, height: 72)
                VStack(alignment: .leading, spacing: 5) {
                    Text(model.job.source.displayName).font(.body.weight(.medium)).lineLimit(2)
                    Text(L10n.format("%@ · %@%%", model.job.source.settings.hasLook ? L10n.text(model.job.source.lookName ?? "中性") : L10n.text("中性"), String(Int(model.job.source.settings.lutStrength * 100))))
                        .foregroundStyle(.secondary)
                }
                Spacer(minLength: 0)
            }
        }.padding(20)
    }

    private var settingsSection: some View {
        let settings = model.job.source.settings
        let sourceIsRaw = model.job.source.sourceKind == .raw
        return VStack(spacing: 0) {
            ForEach(BatchSettingsSummary.headline(settings, isRaw: sourceIsRaw), id: \.title) { settingRow($0.title, value: $0.value) }
            DisclosureGroup(L10n.text("全部调整")) {
                VStack(spacing: 0) {
                    ForEach(BatchSettingsSummary.details(settings, isRaw: sourceIsRaw), id: \.title) { settingRow($0.title, value: $0.value) }
                }
            }.padding(.vertical, 16).accessibilityIdentifier("batch.settings")
        }.padding(.horizontal, 20)
    }

    private var targetsSection: some View {
        VStack(alignment: .leading, spacing: 14) {
            Divider()
            HStack {
                Text(L10n.text("目标照片")).font(.title3.weight(.semibold))
                Spacer()
                if model.job.status == .draft {
                    PhotosPicker(selection: $pickerItems, matching: .images, preferredItemEncoding: .current, photoLibrary: .shared()) {
                        Label(model.job.targets.isEmpty ? L10n.text("选择") : L10n.text("添加"), systemImage: "plus")
                    }.disabled(!model.canChangeTargets).accessibilityIdentifier("batch.pick")
                    Button { showingFileImporter = true } label: {
                        Image(systemName: "folder.badge.plus")
                    }
                    .accessibilityLabel(L10n.text("从文件导入"))
                    .disabled(!model.canChangeTargets)
                    .accessibilityIdentifier("batch.filePick")
                }
            }.padding(.horizontal, 20).padding(.top, 12)
            if model.job.targets.isEmpty {
                EmptyView()
            } else if model.job.status == .draft {
                ScrollView(.horizontal) {
                    HStack(alignment: .top, spacing: 12) {
                        ForEach(model.job.targets) { target in
                            VStack(spacing: 4) {
                                Button { selectedTarget = target } label: {
                                    BatchPhotoThumbnail(sourceFile: .externallyManaged(target.sourceURL)).frame(width: 88, height: 88)
                                }.buttonStyle(.plain).disabled(model.isPreparing)
                                    .accessibilityLabel(L10n.format("检查 %@ 的效果", String(describing: target.displayName)))
                                Text(target.displayName).font(.caption).lineLimit(1).truncationMode(.middle).frame(width: 92, height: 22)
                                Button { model.removeTarget(id: target.id) } label: {
                                    Image(systemName: "minus.circle").frame(width: 44, height: 44)
                                }.accessibilityLabel(L10n.format("移除 %@", String(describing: target.displayName))).disabled(!model.canChangeTargets)
                            }
                        }
                    }.padding(.horizontal, 20)
                }
            } else {
                LazyVStack(spacing: 0) {
                    ForEach(model.job.targets) { target in
                        HStack(alignment: .top, spacing: 12) {
                            Button { selectedTarget = target } label: {
                                BatchPhotoThumbnail(sourceFile: .externallyManaged(target.sourceURL)).frame(width: 64, height: 64)
                            }.buttonStyle(.plain).disabled(model.isRunning)
                                .accessibilityLabel(L10n.format("检查 %@ 的效果", String(describing: target.displayName)))
                            VStack(alignment: .leading, spacing: 6) {
                                Text(target.displayName).lineLimit(2)
                                Text(target.status.title).font(.footnote)
                                    .foregroundStyle(target.status == .failed || target.status == .needsConfirmation ? Color.orange : .secondary)
                                if let error = target.errorMessage { Text(error).font(.caption).foregroundStyle(.secondary) }
                                if target.status == .needsConfirmation {
                                    if model.job.outputFormat == .renderedDNG {
                                        Button(L10n.text("核对 DNG 文件")) { Task { await model.reconcilePublication() } }
                                            .font(.footnote)
                                    } else {
                                        Button(L10n.text("核对保存结果")) { confirmTarget = target }.font(.footnote)
                                    }
                                }
                            }
                            Spacer(minLength: 0)
                            if target.status == .succeeded {
                                Image(systemName: "checkmark.circle").foregroundStyle(.green)
                            } else if [.processing, .publishing].contains(target.status), !reduceMotion {
                                ProgressView().progressViewStyle(.circular).controlSize(.small)
                            }
                        }.frame(maxWidth: .infinity, alignment: .leading).padding(.vertical, 12)
                            .overlay(alignment: .bottom) { Divider() }
                    }
                }.padding(.horizontal, 20)
            }
            Text(model.job.targets.isEmpty ? L10n.text("尚未选择照片")
                 : L10n.format("已选 %@ 张", String(describing: model.job.targets.count))).foregroundStyle(.secondary)
                .padding(.horizontal, 20).padding(.bottom, 16)
        }
    }

    private var outputSection: some View {
        VStack(alignment: .leading, spacing: 0) {
            Divider()
            Text(L10n.text("输出")).font(.title3.weight(.semibold)).padding(.top, 18).padding(.bottom, 10)
            Picker(L10n.text("格式"), selection: Binding(get: { model.job.outputFormat }, set: model.setFormat)) {
                ForEach(BatchOutputFormat.available(isHDR: model.job.source.settings.isHDREditing)) { format in
                    Text(format.title).tag(format)
                }
                if model.job.source.settings.isHDREditing && !HDRImage.heifExportAvailable && model.job.outputFormat == .hdrHEIF {
                    Text(BatchOutputFormat.hdrHEIF.title).tag(BatchOutputFormat.hdrHEIF)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .id(localizationLocale.identifier)
            .accessibilityIdentifier("batch.format")
            .disabled(!model.canChangeTargets)
            ExportSizePicker(longEdge: Binding(get: { model.job.longEdge }, set: model.setLongEdge),
                             showsLabel: true,
                             onValidityChanged: { exportSizeValid = $0 })
                .padding(.vertical, 6)
                .disabled(!model.canChangeTargets)
            if model.job.outputFormat.supportsJpegQuality {
                JpegQualityPicker(
                    quality: Binding(
                        get: { model.job.effectiveJpegQuality },
                        set: model.setJpegQuality
                    ),
                    estimateState: model.job.outputFormat.supportsJpegSizeEstimation ? model.batchSizeEstimateState : nil,
                    isBatch: true,
                    embedded: true
                )
                .padding(.vertical, 6)
                .disabled(!model.canChangeTargets)
            }
            HStack {
                Text(L10n.text("输出锐化"))
                Spacer(minLength: 12)
                Picker(L10n.text("输出锐化"), selection: Binding(
                    get: { model.job.outputFormat == .renderedDNG ? .off : model.job.effectiveOutputSharpening },
                    set: model.setOutputSharpening
                )) {
                    ForEach(OutputSharpening.allCases, id: \.self) { level in
                        Text(level.title).tag(level)
                    }
                }
                .labelsHidden()
                .accessibilityIdentifier("batch.sharpening")
            }
            .padding(.vertical, 6)
            .disabled(!model.canChangeTargets || model.job.outputFormat == .renderedDNG)
            if model.job.outputFormat == .tiff {
                HStack {
                    Text(L10n.text("TIFF 压缩"))
                    Spacer(minLength: 12)
                    TiffCompressionPicker(compression: Binding(
                        get: { model.job.effectiveTiffCompression },
                        set: model.setTiffCompression
                    ))
                    .labelsHidden()
                }
                .padding(.vertical, 6)
                .disabled(!model.canChangeTargets)
            }
            if !model.job.source.settings.isHDREditing && model.job.outputFormat.supportsExportColorSpace {
                HStack {
                    Text(L10n.text("色彩空间"))
                    Spacer(minLength: 12)
                    ExportColorSpacePicker(
                        colorSpace: Binding(
                            get: { model.job.effectiveExportColorSpace },
                            set: model.setExportColorSpace
                        ),
                        availableColorSpaces: ExportColorSpace.available(isHDR: model.job.source.settings.isHDREditing, format: model.job.outputFormat)
                    )
                    .labelsHidden()
                }
                .padding(.vertical, 6)
                .disabled(!model.canChangeTargets)
            }
            if model.job.outputFormat != .renderedDNG {
                VStack(alignment: .leading, spacing: 8) {
                    Text(L10n.text("元数据隐私")).font(.subheadline).foregroundStyle(.secondary)
                    Toggle(L10n.text("包含位置信息 (GPS)"), isOn: Binding(
                        get: { model.job.effectiveIncludeLocation },
                        set: model.setIncludeLocation
                    ))
                    .accessibilityIdentifier("batch.includeLocation")
                    Toggle(L10n.text("包含相机与镜头序列号"), isOn: Binding(
                        get: { model.job.effectiveIncludeSerialNumbers },
                        set: model.setIncludeSerialNumbers
                    ))
                    .accessibilityIdentifier("batch.includeSerialNumbers")
                    Text(L10n.text("默认移除 GPS 坐标以及机身、镜头序列号和所有者信息，以保护隐私。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                .padding(.vertical, 6)
                .disabled(!model.canChangeTargets)
            }
            settingRow(L10n.text("保存到"), value: model.job.outputFormat.publishesToPhotos ? L10n.text("照片图库") : L10n.text("RawLab 文件"))
        }.padding(.horizontal, 20).padding(.bottom, 16)
    }

    private var actionBar: some View {
        VStack(spacing: 10) {
            if model.isPreparing {
                ProgressView(L10n.text("正在准备照片…")).frame(maxWidth: .infinity)
            } else if model.isRunning {
                ProgressView(value: Double(model.completedCount + model.failedCount), total: Double(max(1, model.selectedCount)))
                    .animation(reduceMotion ? nil : .easeOut(duration: 0.2), value: model.completedCount + model.failedCount)
                HStack(spacing: 6) {
                    if !reduceMotion {
                        ProgressView().progressViewStyle(.circular).controlSize(.small)
                    }
                    Text(L10n.format("已处理 %@ / %@", String(describing: model.completedCount + model.failedCount), String(describing: model.selectedCount)))
                        .font(.footnote).monospacedDigit()
                }
                if let current = model.job.targets.first(where: { [.processing, .publishing].contains($0.status) }) {
                    Text(current.displayName).font(.caption).lineLimit(1).truncationMode(.middle)
                }
                Button(model.isStopping ? L10n.text("正在停止…") : L10n.text("取消导出")) { model.cancel() }
                    .buttonStyle(.bordered).disabled(model.isStopping)
            } else if model.job.status == .completed {
                if model.job.outputFormat == .renderedDNG {
                    switch model.fileExportStatus {
                    case .exported:
                        Text(L10n.format("已导出 %@ 个渲染型 DNG", String(model.completedCount))).font(.footnote).foregroundStyle(.secondary)
                    case .cancelled:
                        Text(L10n.format("已生成 %@ 个渲染型 DNG，未另存到所选位置", String(model.completedCount)))
                            .font(.footnote).foregroundStyle(.secondary)
                    default:
                        Text(L10n.format("已生成 %@ 个渲染型 DNG", String(model.completedCount))).font(.footnote).foregroundStyle(.secondary)
                    }
                    if model.fileExportURLs?.isEmpty == false {
                        Button(L10n.text("导出到文件…")) { model.presentFileExport() }.font(.footnote)
                    }
                } else {
                    Text(L10n.format("已保存 %@ 张到照片图库", String(model.completedCount))).font(.footnote).foregroundStyle(.secondary)
                }
                primary(L10n.text("完成")) { if model.discard() { dismiss() } }
            } else {
                if model.job.status == .draft {
                    Text(L10n.text(model.job.settingsMode == .perTargetFrozen ? "按每张调整导出" : "仅用于本次导出，保留各照片原有调整")).font(.footnote).foregroundStyle(.secondary)
                } else {
                    Text(L10n.format("成功 %@ 张 · 失败 %@ 张 · 未处理 %@ 张", String(describing: model.completedCount), String(describing: model.failedCount), String(describing: model.pendingCount)))
                        .font(.footnote).foregroundStyle(.secondary)
                }
                if model.job.outputFormat == .renderedDNG && model.fileExportURLs?.isEmpty == false {
                    Button(L10n.text("导出已完成的 DNG 到文件…")) { model.presentFileExport() }
                        .font(.footnote)
                }
                if model.uncertainCount > 0 {
                    Button(model.job.outputFormat == .renderedDNG ? L10n.text("核对 DNG 文件保存结果") : L10n.text("授权核对相册中的保存结果")) {
                        Task { await model.reconcilePublication() }
                    }
                        .font(.footnote)
                }
                if model.pendingCount > 0 {
                    primary(model.job.status == .draft ? L10n.format("导出 %@ 张", String(describing: model.selectedCount)) :
                                L10n.format("继续未完成的 %@ 张", String(describing: model.pendingCount))) { model.start() }
                        .disabled(!model.canStart || !exportSizeValid).accessibilityIdentifier("batch.export")
                } else if model.failedCount > 0 {
                    primary(L10n.format("重试失败的 %@ 张", String(describing: model.failedCount))) { model.retryFailed() }.disabled(!model.canStart)
                } else if model.job.status == .draft {
                    primary(L10n.format("导出 %@ 张", String(describing: model.selectedCount))) { }.disabled(true).accessibilityIdentifier("batch.export")
                }
            }
        }.padding(.horizontal, 20).padding(.vertical, 12).frame(maxWidth: .infinity)
            .background(Color(.secondarySystemBackground))
    }

    private func close() {
        if model.job.status == .completed { _ = model.discard() }
        dismiss()
    }
    private func primary(_ title: String, action: @escaping () -> Void) -> some View {
        Button(action: action) { Text(title).frame(maxWidth: .infinity, minHeight: 34) }
            .buttonStyle(.borderedProminent).foregroundStyle(.black)
    }
    private func settingRow(_ title: String, value: String) -> some View {
        HStack(alignment: .top) {
            Text(title); Spacer(minLength: 12)
            Text(value).foregroundStyle(.secondary).multilineTextAlignment(.trailing)
        }.padding(.vertical, 11).overlay(alignment: .bottom) { Divider() }
    }
}

private struct TargetEffectInspectionView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: BatchExportModel
    let target: BatchTarget
    @Environment(\.dismiss) private var dismiss
    @State private var preview: BatchExportModel.Preview?
    @State private var hdrDisplay=HDRDisplayState()
    @State private var error: String?

    var body: some View {
        let _ = localizationLocale
        NavigationStack {
            VStack(spacing:0) {
            ZStack {
                Color(white: 0.12).ignoresSafeArea()
                if let preview {
                    ZoomablePhoto(image:preview.image,referenceImage:preview.image,label:L10n.text("本次批量导出效果"),
                        hdr:preview.hdr,referenceHDR:preview.hdr,hdrDisplay:hdrDisplay)
                }
                else if let error { Text(error).foregroundStyle(.secondary).padding(24) }
                else { ProgressView(L10n.text("正在生成效果预览…")) }
            }
            if preview?.hdr != nil { HDRMonitoringControls(state:hdrDisplay).padding(16) }
            }
            .navigationTitle(target.displayName).navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .topBarTrailing) { Button(L10n.text("完成")) { dismiss() } } }
        }
        .task(id: target.id) {
            do { let result=try await model.preview(target:target); try Task.checkCancellation(); preview=result }
            catch { self.error = error.localizedDescription }
        }
        .onDisappear { preview=nil }
    }
}

struct BatchPhotoThumbnail: View {
    @Environment(\.locale) private var localizationLocale
    let sourceFile: PhotoSourceFile
    @State private var image: UIImage?
    var body: some View {
        let _ = localizationLocale
        ZStack {
            Color(.tertiarySystemFill)
            if let image { Image(uiImage: image).resizable().scaledToFill() }
            else { Image(systemName: "photo").foregroundStyle(.secondary) }
        }.clipped().clipShape(RoundedRectangle(cornerRadius: 4))
            .task(id: sourceFile) {
                image = await Task.detached(priority: .utility) {
                    sourceFile.withReadAccess { url in
                        if let source = CGImageSourceCreateWithURL(url as CFURL, nil),
                           let thumbnail = CGImageSourceCreateThumbnailAtIndex(source, 0, [
                            kCGImageSourceCreateThumbnailFromImageIfAbsent: false,
                            kCGImageSourceCreateThumbnailWithTransform: true,
                            kCGImageSourceThumbnailMaxPixelSize: 240
                           ] as CFDictionary) {
                            return UIImage(cgImage: thumbnail)
                        }
                        if let x3fThumb = X3FEmbeddedPreview.createThumbnail(at: url, maxPixelSize: 240) {
                            return UIImage(cgImage: x3fThumb)
                        }
                        return nil as UIImage?
                    }
                }.value
            }
    }
}
