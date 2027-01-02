import RawLabKit
import PhotosUI
import SwiftUI

extension ContentView {
    @ToolbarContentBuilder
    var editorToolbar: some ToolbarContent {
        if !toolWorkspaceOpen {
            editorOverviewToolbar
        }
    }

    @ToolbarContentBuilder
    private var editorOverviewToolbar: some ToolbarContent {
        ToolbarItemGroup(placement: .topBarLeading) {
            if viewModel.batchSelection.selection.current != nil {
                Button { requestCollectionNavigation(.returnToCollection) } label: { Image(systemName: "square.grid.2x2") }
                    .accessibilityLabel(L10n.text("返回批量集合")).accessibilityIdentifier("collection.return").disabled(editorBusy)
            }
            photoImportButton(isEnabled: !editorBusy)
                .opacity(rulerFocusOpacity)
        }
        ToolbarItemGroup(placement: .topBarTrailing) {
            if !viewModel.hasImage {
                Button {
                    coordinator.presentPrivacy()
                } label: {
                    Image(systemName: "gearshape")
                }
                .disabled(editorBusy)
                .accessibilityLabel(L10n.text("设置"))
                .accessibilityIdentifier("editor.settings.toolbar")
            }
            Button {
                coordinator.presentCameraWorkspace()
            } label: { Image(systemName: "camera") }
                .disabled(editorBusy).accessibilityLabel(L10n.text("相机")).accessibilityIdentifier("editor.camera")
            if viewModel.isExportingHDR {
                Button(action: viewModel.cancelExport) {
                    if viewModel.isStoppingHDRExport && !reduceMotion {
                        ProgressView()
                            .progressViewStyle(.circular)
                            .controlSize(.small)
                    } else {
                        Image(systemName: "xmark.circle")
                    }
                }
                .disabled(viewModel.isStoppingHDRExport)
                .accessibilityLabel(L10n.text("取消导出"))
                .help(L10n.text("取消导出"))
                .accessibilityIdentifier("editor.cancelExport")
            } else if isSaving {
                Group {
                    if !reduceMotion {
                        ProgressView()
                            .progressViewStyle(.circular)
                            .controlSize(.small)
                    } else {
                        Image(systemName: "square.and.arrow.up")
                    }
                }
                .accessibilityLabel(L10n.text("正在保存"))
                .accessibilityIdentifier("editor.exportSaving.toolbar")
            } else {
                Menu {
                    Button(L10n.text("保存当前照片")) {
                        requestSingleExport(settings.isHDREditing ? .hdrJPEG : .jpeg)
                    }
                    .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                    if settings.isHDREditing {
                        Button(L10n.text("保存 SDR JPEG")) {
                            requestSingleExport(.jpeg)
                        }.disabled(editorBusy || viewModel.previewRendering || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                        Button(BatchOutputFormat.png.title) {
                            requestSingleExport(.png)
                        }
                        .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                        if HDRImage.heifExportAvailable {
                            Button(BatchOutputFormat.hdrHEIF.title) {
                                requestSingleExport(.hdrHEIF)
                            }
                            .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                        }
                    } else {
                        Button(BatchOutputFormat.png.title) {
                            requestSingleExport(.png)
                        }
                        .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                        Button(BatchOutputFormat.tiff.title) {
                            requestSingleExport(.tiff)
                        }
                        .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                    }
                    Button(L10n.text("导出渲染型 DNG…")) {
                        requestSingleExport(.renderedDNG)
                    }
                    .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                    if batchModel == nil {
                        Button(L10n.text("使用当前调整批量导出…"), action: openBatchExport)
                            .disabled(!viewModel.hasImage || editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || !viewModel.isLookAvailable(for: settings))
                            .accessibilityIdentifier("editor.batchExport")
                    } else {
                        Button(L10n.text("查看批量任务…")) { showingBatchExport = true }
                    }
                } label: {
                    Image(systemName: "square.and.arrow.up")
                }
                .accessibilityLabel(L10n.text("导出"))
                .help(L10n.text("导出"))
                .disabled((!viewModel.hasImage || editorBusy) && batchModel == nil)
                .accessibilityIdentifier("editor.export")
                .opacity(rulerFocusOpacity)
            }
            Menu {
                Section {
                    Button(action: showRecentPhotos) { Label(L10n.text("最近打开"), systemImage: "clock.arrow.circlepath") }
                        .disabled(editorBusy).accessibilityIdentifier("recents.open")
                    Button { requestEditorImport(file: true) } label: {
                        Label(L10n.text("从文件导入"), systemImage: "folder.badge.plus")
                    }
                    .disabled(editorBusy)
                    .accessibilityIdentifier("editor.import.file")
                    Button(action: requestLookImport) {
                        Label(L10n.text("导入外观"), systemImage: "camera.filters")
                    }
                    .disabled(editorBusy || isEditorDraftChanged || viewModel.isLookLibraryBusy)
                    .accessibilityIdentifier("editor.import.look")
                    Button(L10n.text("批量编辑"), action: openBatchSelection)
                        .disabled(editorBusy).accessibilityIdentifier("collection.open")
                }
                Section { adjustmentTransferMenu }.disabled(!viewModel.hasImage || editorBusy)
                Section {
                    Button { coordinator.presentProcessingContext() } label: {
                        Label(L10n.text("照片处理设置"), systemImage: "slider.horizontal.3")
                    }.disabled(!viewModel.hasImage)
                    Toggle(L10n.text("直方图"), isOn: $coordinator.histogramExpanded)
                        .disabled(!viewModel.hasImage)
                    Menu(L10n.text("对比与参考视图")) { comparisonModeMenu }
                        .disabled(!viewModel.hasImage)
                    Menu {
                        photoInfoModeMenu
                    } label: {
                        Label(L10n.text("照片信息"), systemImage: "info.circle")
                    }
                    .disabled(!viewModel.hasImage)
                    .accessibilityIdentifier("editor.photoInfo")
                    .accessibilityValue(coordinator.photoInfoMode.title)
                    Menu(L10n.text("缩放与显示")) {
                        Toggle(L10n.text("照片四周留白"), isOn: $coordinator.photoViewing.photoMargin)
                    }.disabled(!viewModel.hasImage)
                }
                Section {
                    Toggle(L10n.text("取样监视"), isOn: $coordinator.inspection.monitorEnabled)
                        .disabled(!viewModel.hasImage || geometrySelected)
                        .accessibilityIdentifier("inspection.monitor")
                    Button(L10n.text("添加锚点")) { _ = pinInspectionAnchor() }
                        .disabled(!viewModel.hasImage || geometrySelected || !coordinator.inspection.canPinMore)
                        .accessibilityIdentifier("inspection.pinAnchor")
                    Button(L10n.text("清除锚点")) { coordinator.inspection.clearAnchors() }
                        .disabled(coordinator.inspection.anchors.isEmpty)
                        .accessibilityIdentifier("inspection.clearAnchors.menu")
                    Toggle(L10n.text("显示对焦点"), isOn: Binding(
                        get: { coordinator.inspection.focusPointOverlayEnabled },
                        set: { setFocusPointOverlayEnabled($0) }
                    ))
                        .disabled(!viewModel.hasImage || geometrySelected)
                        .accessibilityIdentifier("editor.inspection.focusPoint")
                    Button {
                        coordinator.inspection.toggleNeutralGray50()
                    } label: {
                        Label(L10n.text("50% 中性灰"), systemImage: coordinator.inspection.overlay == .neutralGray50 ? "checkmark.square.fill" : "square.lefthalf.filled")
                    }
                        .disabled(!viewModel.hasImage || geometrySelected)
                        .accessibilityIdentifier("inspection.gray50")
                    Menu(L10n.text("观察层")) {
                        ForEach(InspectionOverlayMode.allCases) { mode in
                            Button {
                                coordinator.inspection.selectOverlay(mode)
                            } label: {
                                if coordinator.inspection.overlay == mode {
                                    Label(L10n.text(mode.titleKey), systemImage: "checkmark")
                                } else {
                                    Text(L10n.text(mode.titleKey))
                                }
                            }
                        }
                    }.disabled(!viewModel.hasImage || geometrySelected)
                        .accessibilityIdentifier("inspection.overlay.menu")
                }
                Section {
                    Button { coordinator.presentPrivacy() } label: {
                        Label(L10n.text("设置…"), systemImage: "gearshape")
                    }
                    .accessibilityIdentifier("editor.privacy.open")
                    Button { coordinator.presentAbout() } label: {
                        Label(L10n.text("关于 RawLab"), systemImage: "info.circle")
                    }
                    .accessibilityIdentifier("editor.about.open")
                }
            } label: {
                Image(systemName: "ellipsis")
            }
            .accessibilityLabel(L10n.text("更多")).help(L10n.text("更多"))
            .accessibilityIdentifier("editor.privacy")
        }
    }

    var editorLoadingPresentation: EditorLoadingPresentation {
        EditorLoadingPresentation.resolve(
            hasImage: viewModel.hasImage,
            isImporting: isImporting,
            isViewModelBusy: viewModel.isBusy,
            isSaving: isSaving,
            isExportingHDR: viewModel.isExportingHDR,
            cameraHDRPreflight: viewModel.cameraHDRPreflight,
            isImportingLooks: viewModel.isImportingLooks,
            isUpdatingLooks: viewModel.isUpdatingLooks,
            isLoadingLUTs: viewModel.isLoadingLUTs,
            previewRendering: viewModel.previewRendering,
            previewResizePending: viewModel.previewResizePending,
            matchingProcessing: viewModel.matchingProcessing,
            autoAdjusting: coordinator.autoAdjusting,
            isBatchExportRunning: coordinator.batchExportHandle?.isRunning == true,
            isAdjustingSlider: coordinator.isAdjustingSlider
        )
    }

    var previewSection: some View {
        let loading = editorLoadingPresentation
        let activityBannerKey = (loading.showsTopBannerImmediately || delayedActivityBannerVisible) ? loading.topBannerMessageKey : nil
        let showsObjectPanTip = viewModel.hasImage && !photoViewing.previewOnly && localMasksSelected && !workingSettings.isHDREditing && coordinator.objectSelect.showsPanTip
        return GeometryReader { geometry in
            ZStack {
                Color(white: 0.12)
                if let frameSize = currentPreviewPixelSize {
                    editorPhotoCanvas(image: currentPreviewSurface == nil ? currentPreviewImage : nil,
                                      surface: currentPreviewSurface,
                                      frameSize: frameSize,
                                      size: geometry.size,
                                      onPreviewSizeChange: { edge in
                        let apply = { viewModel.updatePreviewSize(edge, settings: canvasPreviewSettings, isolatedMaskLayerID: coordinator.activeIsolatedMaskLayerID) }
                        if let hook = testHooks.onPreviewSizeChange { hook(edge, apply) } else { apply() }
                    })
                        .id(viewModel.sourceRevision)
                        .frame(width: geometry.size.width, height: geometry.size.height)
                } else {
                    ZStack {
                        ScrollView {
                            VStack(spacing: 20) {
                                VStack(spacing: 8) {
                                    Image(systemName: "photo.on.rectangle.angled")
                                        .font(.largeTitle)
                                        .foregroundStyle(.secondary)
                                        .accessibilityHidden(true)
                                    Text("RawLab")
                                        .font(.title2.weight(.semibold))
                                    Text(L10n.text("导入并打开一张照片后，可在这里继续编辑。"))
                                        .font(.subheadline)
                                        .foregroundStyle(.secondary)
                                        .multilineTextAlignment(.center)
                                }
                                VStack(spacing: 12) {
                                    Button { requestEditorImport(file: false) } label: {
                                        Text(L10n.text("导入照片"))
                                            .font(.headline)
                                            .multilineTextAlignment(.center)
                                            .fixedSize(horizontal: false, vertical: true)
                                            .padding(.horizontal, 20)
                                            .frame(minHeight: 44)
                                    }
                                    .buttonStyle(.borderedProminent)
                                    .foregroundStyle(.black)
                                    .disabled(editorBusy)
                                    .accessibilityLabel(L10n.text("导入照片"))
                                    .accessibilityIdentifier("editor.import.empty")
                                    Button(L10n.text("最近打开"), action: showRecentPhotos)
                                        .buttonStyle(.bordered).disabled(editorBusy).accessibilityIdentifier("recents.open.empty")
                                    fileImportButton(isEnabled: !editorBusy && !isEditorDraftChanged)
                                        .buttonStyle(.bordered)
                                    Button { coordinator.presentCameraWorkspace() } label: {
                                        Label(L10n.text("从相机导入"), systemImage: "camera")
                                    }
                                    .buttonStyle(.bordered)
                                    .disabled(editorBusy)
                                    .accessibilityIdentifier("editor.camera.empty")
                                }
                            }
                            .padding(24)
                            .frame(maxWidth: .infinity)
                            .frame(minHeight: geometry.size.height)
                        }
                        .opacity(loading.showsEmptyCanvasLoading ? 0 : 1)
                        .allowsHitTesting(!loading.showsEmptyCanvasLoading)
                        .accessibilityHidden(loading.showsEmptyCanvasLoading)
                        if loading.showsEmptyCanvasLoading {
                            emptyCanvasLoadingView
                        }
                    }
                }
            }
            .modifier(IOSTopCanvasOverlayLayout(
                topCenter: {
                    VStack(spacing: 8) {
                        if loading.showsTopProgressLine && (!loading.delaysTopProgressLine || delayedActivityBannerVisible) {
                            previewProgressLine
                        } else if showsObjectPanTip {
                            Color.clear.frame(height: 2).allowsHitTesting(false)
                        }
                        if viewModel.hasImage && !photoViewing.previewOnly && !workingSettings.isHDREditing && !viewModel.isLookAvailable(for: workingSettings) {
                            HStack(spacing: 8) {
                                Image(systemName: "exclamationmark.triangle.fill")
                                    .foregroundStyle(.yellow)
                                    .font(.caption)
                                Text(L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"))
                                    .font(.caption)
                                    .foregroundStyle(.white)
                                    .lineLimit(2)
                                Button(action: switchToNeutralLook) {
                                    Text(L10n.text("改用中性外观"))
                                        .font(.caption.weight(.semibold))
                                        .foregroundStyle(.black)
                                        .padding(.horizontal, 10)
                                        .padding(.vertical, 5)
                                        .background(Color.yellow, in: Capsule())
                                }
                                .buttonStyle(.plain)
                                .frame(minHeight: 44)
                                .disabled(editorBusy || isEditorDraftActive)
                                .accessibilityIdentifier("editor.lookDegradation.switchNeutral")
                            }
                            .padding(.horizontal, 12)
                            .padding(.vertical, 4)
                            .background(Color.black.opacity(0.82), in: RoundedRectangle(cornerRadius: 14))
                            .overlay {
                                RoundedRectangle(cornerRadius: 14)
                                    .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
                            }
                            .padding(.horizontal, 12)
                            .accessibilityElement(children: .contain)
                            .accessibilityIdentifier("editor.lookDegradation.banner")
                        }
                        if viewModel.isExportingHDR && !photoViewing.previewOnly {
                            hdrExportProgressBanner
                        } else if isSaving && !photoViewing.previewOnly {
                            exportSavingBanner
                        } else if let bannerKey = activityBannerKey, !photoViewing.previewOnly {
                            editorActivityBanner(titleKey: bannerKey)
                        }
                        if viewModel.previewFailed && !photoViewing.previewOnly {
                            Button { viewModel.retryPreview(settings: canvasPreviewSettings, isolatedMaskLayerID: coordinator.activeIsolatedMaskLayerID) } label: {
                                Label(L10n.text("预览未更新") + " · " + L10n.text("重试"), systemImage: "arrow.clockwise")
                                    .font(.caption).padding(.horizontal, 12).padding(.vertical, 6).frame(minHeight: 44)
                            }
                            .background(.regularMaterial, in: Capsule())
                            .accessibilityIdentifier("editor.preview.retry")
                        } else if case .failed = viewModel.editSaveState, !photoViewing.previewOnly {
                            editSaveStatus
                                .padding(.horizontal, 12).padding(.vertical, 4)
                                .background(.regularMaterial, in: Capsule())
                        }
                        if showsObjectPanTip {
                            IOSObjectSelectPanTip(tool: coordinator.objectSelect)
                                .padding(.horizontal, 12)
                        }
                    }
                },
                topLeading: { topInset in
                    photoInfoOverlay(maxWidth: min(
                        360,
                        min(
                            geometry.size.width * 0.38,
                            max(80, geometry.size.width - min(180, geometry.size.width * 0.48) - 56)
                        )
                    ), showsButton: false)
                    .padding(.top, topInset)
                    .opacity(photoViewing.previewOnly ? 0 : rulerFocusOpacity)
                    .allowsHitTesting(!photoViewing.previewOnly)
                    .accessibilityHidden(photoViewing.previewOnly)
                },
                topTrailing: { topInset in
                    if viewModel.hasImage && !photoViewing.previewOnly && coordinator.histogramExpanded {
                        VStack(alignment: .trailing, spacing: 6) {
                            FloatingHistogram(histogram: currentHistogram,
                                              showingBefore: isReferenceComparisonActive ? false : showingBefore,
                                              availableSize: geometry.size, expanded: $coordinator.histogramExpanded,
                                              hdr: ((isReferenceComparisonActive ? false : showingBefore) ? viewModel.hdrReference : viewModel.hdrPresentation)?.statistics,
                                              headroom: hdrDisplay.headroom,
                                              luminanceCursor: inspectionLuminanceCursor,
                                              sourceLabelOverride: isReferenceComparisonActive ? L10n.text("当前编辑") : nil,
                                              identifierPrefix: "editor.histogram")
                            if isReferenceComparisonActive {
                                FloatingHistogram(histogram: viewModel.referenceHistogram,
                                                  showingBefore: true,
                                                  availableSize: geometry.size, expanded: $coordinator.histogramExpanded,
                                                  hdr: viewModel.referenceHDRPresentation?.statistics,
                                                  headroom: hdrDisplay.headroom,
                                                  luminanceCursor: inspectionReferenceLuminanceCursor,
                                                  sourceLabelOverride: viewModel.referenceDisplayTitle,
                                                  identifierPrefix: "editor.histogram.reference")
                            }
                        }
                        .frame(maxWidth: min(180, geometry.size.width * 0.48), alignment: .trailing)
                        .padding(12)
                        .padding(.top, topInset)
                        .opacity(rulerFocusOpacity)
                    }
                }
            ))
            .overlay(alignment: .bottomLeading) {
                iosInspectionHUD
                    .padding(12)
                    .padding(.bottom, (viewModel.hasImage && !photoViewing.previewOnly) ? 56 : 0)
            }
            .overlay(alignment: .topTrailing) {
                if photoViewing.previewOnly {
                    Button { photoViewing.togglePreview(isDraft: false) } label: {
                        Image(systemName: "chevron.backward").frame(minWidth: 44, minHeight: 44)
                    }
                    .background(.regularMaterial, in: Circle())
                    .padding(12)
                    .accessibilityLabel(L10n.text("退出纯预览"))
                    .accessibilityIdentifier("editor.preview.exit")
                }
            }
            .coordinateSpace(name: "editor.photo.canvas")
            .onPreferenceChange(PhotoComparisonControlBoundsKey.self) { photoComparisonControlBounds = $0 }
            .clipped()
        }
        .onChange(of: loading.delayedBannerKey) { _, _ in
            delayedActivityBannerVisible = false
        }
        .task(id: loading.delayedBannerKey) {
            delayedActivityBannerVisible = false
            guard loading.delayedBannerKey != nil else { return }
            try? await Task.sleep(nanoseconds: 350_000_000)
            guard !Task.isCancelled else { return }
            delayedActivityBannerVisible = true
        }
    }

    @ViewBuilder private func editorPhotoCanvas(image: UIImage?, surface: IOSurfaceFrame?,
                                                frameSize: CGSize, size: CGSize,
                                                onPreviewSizeChange: @escaping (Int) -> Void) -> some View {
        if let projection = geometryProjection(forSize: frameSize) {
            let margin = photoViewing.photoMargin ? PhotoZoomGeometry.defaultMargin : 0
            let inset = PhotoZoomGeometry.marginInset(viewport: size, margin: margin)
            let layout = projection.layout(in: size, margin: inset, editing: geometrySelected)
            let photo = GeometryDraftImage(image: image, surface: surface, hdr: viewModel.hdrPresentation, hdrDisplay: hdrDisplay, layout: layout)
            if geometrySelected {
                let sizing = PhotoZoomGeometry(pixels: projection.source, viewport: size, displayScale: displayScale, margin: margin)
                let edge = sizing.previewLongEdge(scale: sizing.fitScale, limit: viewModel.viewportPreviewLimit)
                ZStack {
                    photo
                    EditorCropOverlay(settings: geometryDraftBinding, imageSize: projection.safeSize,
                                      aspectRatio: geometryDraftAspectRatio, isEnabled: !editorBusy,
                                      sourceRevision: viewModel.sourceRevision, onEditingChanged: setSliderEditing,
                                                showsGrid: coordinator.geometryGrid, imageBounds: layout.safeBounds, imageOutline: layout.outline,
                                      showsHandles: !coordinator.geometryPerspective)
                }
                .clipped()
                .onChange(of: edge, initial: true) { _, edge in onPreviewSizeChange(edge) }
            } else {
                photo.mask { Path(layout.cropBounds) }.clipped()
            }
        } else {
            let refComparing = isReferenceComparisonActive
            let maskOverlay = (!geometrySelected && !coordinator.photoViewing.holdingBefore && !refComparing)
                ? (viewModel.captureSharpeningMaskPreviewImage ?? viewModel.sharpenMaskOverlay)
                : nil
            let resolvedPreviewSurface = (maskOverlay == nil && viewModel.hdrPresentation == nil) ? (viewModel.previewSurface ?? viewModel.basePreviewSurface) : nil
            let resolvedPreviewImage = maskOverlay ?? (resolvedPreviewSurface == nil ? (image ?? viewModel.previewImage ?? viewModel.basePreviewImage) : nil)
            let resolvedBaseSurface = refComparing ? nil : (viewModel.hdrReference == nil ? viewModel.basePreviewSurface : nil)
            let resolvedBaseImage = refComparing
                ? (viewModel.referenceHDRPresentation == nil ? viewModel.referencePreviewImage : nil)
                : (resolvedBaseSurface == nil ? viewModel.basePreviewImage : nil)
            let resolvedReferenceHDR = refComparing ? viewModel.referenceHDRPresentation : viewModel.hdrReference
            ZoomablePhoto(image: resolvedPreviewImage, surface: resolvedPreviewSurface,
                          referenceImage: resolvedBaseImage, referenceSurface: resolvedBaseSurface,
                          label: L10n.text("调整后"), viewing: $coordinator.photoViewing, viewport: $coordinator.photoViewport,
                          isDraft: geometrySelected,
                          interactionEnabled: !editorBusy && !draftExitPresented && !resetConfirmationPresented && !coordinator.showingDocumentImporter,
                          overlayAvoidanceRect: photoComparisonControlBounds,
                          onPreviewSizeChange: geometrySelected ? nil : onPreviewSizeChange,
                          hslTarget: pointColorEyedropperActive ? pointColorEyedropperInput : (wbProbeActive ? wbProbeInput : (hslTargetActive ? hslTargetInput : (curveTargetActive ? curveTargetInput : nil))),
                          hslTargetPoint: hslTargetActive ? coordinator.hslTargetPoint : (curveTargetActive ? coordinator.curveTargetPoint : nil),
                          nativePixelSize: viewModel.viewportNativeSize, previewSourceSize: viewModel.viewportPreviewSourceSize,
                          previewLongEdgeLimit: viewModel.viewportPreviewLimit,
                          detailOverlay: (geometrySelected || maskOverlay != nil) ? nil : viewModel.detailOverlay,
                          detailTiles: (geometrySelected || maskOverlay != nil) ? [] : viewModel.detailTiles,
                          detailBacking: (geometrySelected || maskOverlay != nil) ? nil : viewModel.detailBacking,
                          onDetailRequest: geometrySelected ? nil : { viewModel.updateDetailRequest($0) },
                          hdr: maskOverlay != nil ? nil : viewModel.hdrPresentation, referenceHDR: resolvedReferenceHDR, hdrDisplay: hdrDisplay,
                          inspectionOverlay: geometrySelected ? .none : coordinator.inspection.overlay,
                          inspectionProbeEnabled: !geometrySelected && !localMasksSelected && !spotHealSelected && !hslTargetActive && !curveTargetActive && !wbProbeActive && !pointColorEyedropperActive && coordinator.inspection.monitorEnabled,
                          inspectionPoint: coordinator.inspection.liveOutputPoint,
                          inspectionAnchors: inspectionMarkerPoints,
                          focusPointProjection: activeFocusPointProjection,
                          onInspectionPointChange: { pt in
                              if coordinator.inspection.liveOutputPoint != pt {
                                  coordinator.inspection.liveOutputPoint = pt
                              }
                          },
                          localMaskOverlayImage: (localMasksSelected && (coordinator.maskOverlayVisible || coordinator.objectSelect.state.isOpen) && !workingSettings.isHDREditing) ? viewModel.canvasState.localMaskOverlayImage : nil,
                          maskToolInput: maskToolInput,
                          maskRenderState: maskRenderState,
                          referenceLabel: refComparing ? viewModel.referenceDisplayTitle : nil,
                          activeLabel: refComparing ? L10n.text("当前编辑") : nil,
                          isReferenceComparison: refComparing,
                          referenceInspectionAnchors: refComparing ? referenceInspectionMarkerPoints : [],
                          referenceInspectionPoint: refComparing ? inspectionReferenceLiveOutputPoint : coordinator.inspection.liveOutputPoint,
                          onReferenceInspectionPointChange: refComparing ? { refPt in
                              let mapped = activeOutputPoint(forReferenceOutputPoint: refPt)
                              if coordinator.inspection.liveOutputPoint != mapped {
                                  coordinator.inspection.liveOutputPoint = mapped
                              }
                          } : nil,
                          onActualZoomChange: { scale, fit in coordinator.updateCanvasZoom(scale: scale, fitScale: fit) })
                .overlay(alignment: .topLeading) {
                    if refComparing, let refError = viewModel.referenceError {
                        Text(refError)
                            .font(.caption2)
                            .foregroundStyle(.white)
                            .padding(.horizontal, 8)
                            .padding(.vertical, 4)
                            .background(.red.opacity(0.8), in: Capsule())
                            .padding(.top, 52)
                            .padding(.leading, 12)
                            .accessibilityIdentifier("reference.errorBanner")
                    } else if refComparing && viewModel.referenceLoading {
                        ProgressView()
                            .progressViewStyle(.circular)
                            .controlSize(.small)
                            .padding(8)
                            .background(.black.opacity(0.5), in: Circle())
                            .padding(.top, 52)
                            .padding(.leading, 12)
                            .accessibilityIdentifier("reference.loading")
                    }
                }
                .allowsHitTesting(!geometrySelected)
        }
    }

    @ViewBuilder
    var comparisonModeMenu: some View {
        Button(L10n.text("并排")) {
            coordinator.referenceView.layoutMode = .sideBySide
            photoViewing.selectMode(.sideBySide)
        }
        .accessibilityIdentifier("editor.compare.sideBySide")
        .disabled((viewModel.basePreviewImage == nil && viewModel.referenceSource == nil) || geometrySelected)

        Button(L10n.text("分割线")) {
            coordinator.referenceView.layoutMode = .wipe
            photoViewing.selectMode(.wipe)
        }
        .accessibilityIdentifier("editor.compare.wipe")
        .disabled((viewModel.basePreviewImage == nil && viewModel.referenceSource == nil) || geometrySelected)

        Button(L10n.text("重置分割线")) { photoViewing.setSplit(0.5) }
            .disabled(!photoViewing.enabled || photoViewing.preferredMode != .wipe)

        Divider()

        Button(L10n.text("对比调整前与调整后")) {
            viewModel.clearReferenceView(evictCache: true)
            coordinator.referenceView.close()
            if !photoViewing.enabled {
                let mode: PhotoComparisonMode = coordinator.referenceView.layoutMode == .wipe ? .wipe : .sideBySide
                photoViewing.selectMode(mode)
            }
        }
        .accessibilityIdentifier("editor.compare.beforeAfter")
        .disabled(viewModel.basePreviewImage == nil || geometrySelected)

        Button(L10n.text("对比当前文件夹照片")) {
            coordinator.showingReferenceRecentPicker = true
        }
        .accessibilityIdentifier("editor.compare.folderPhoto")
        .disabled(!viewModel.hasImage || geometrySelected)

        Menu(L10n.text("打开外部参考图…")) {
            Button(L10n.text("从照片图库导入")) {
                coordinator.photoPickerKind = .referencePhoto
                coordinator.showingPhotoImporter = true
            }
            .accessibilityIdentifier("editor.compare.externalPhotos")
            Button(L10n.text("从文件导入")) {
                coordinator.documentImportKind = .referencePhoto
                coordinator.showingDocumentImporter = true
            }
            .accessibilityIdentifier("editor.compare.externalFiles")
        }
        .disabled(!viewModel.hasImage || geometrySelected)

        Button(L10n.text("对比已保存快照")) {
            coordinator.showingSnapshots = true
        }
        .accessibilityIdentifier("editor.compare.snapshots")
        .disabled(!viewModel.hasImage || geometrySelected)

        if viewModel.referenceSource != nil {
            Divider()
            Button(L10n.text("退出参考视图")) {
                viewModel.clearReferenceView(evictCache: true)
                coordinator.referenceView.close()
                if photoViewing.enabled { photoViewing.toggleComparison() }
            }
            .accessibilityIdentifier("editor.compare.exitReference")
        }

        Button(L10n.text("关闭对比")) {
            if photoViewing.enabled { photoViewing.toggleComparison() }
            if viewModel.isReferenceViewActive {
                viewModel.clearReferenceView(evictCache: true)
                coordinator.referenceView.close()
            }
        }
        .accessibilityIdentifier("editor.compare.close")
    }

    var photoInfoModeMenu: some View {
        Picker(L10n.text("照片信息"), selection: $coordinator.photoInfoMode) {
            ForEach(PhotoInfoMode.allCases, id: \.self) { mode in
                Text(mode.title)
                    .tag(mode)
                    .accessibilityIdentifier("editor.photoInfo.\(mode.rawValue)")
            }
        }
    }

    var hdrExportProgressBanner: some View {
        HStack(spacing: 10) {
            if !reduceMotion {
                ProgressView()
                    .progressViewStyle(.circular)
                    .controlSize(.small)
            }
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 6) {
                    Text(viewModel.isStoppingHDRExport ? L10n.text("正在停止…") : L10n.text("正在导出"))
                        .font(.caption.weight(.medium))
                    if let progress = viewModel.hdrExportProgress, !viewModel.isStoppingHDRExport {
                        Text("\(Int((progress * 100).rounded()))%")
                            .font(.caption.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }
                if !reduceMotion, let progress = viewModel.hdrExportProgress, !viewModel.isStoppingHDRExport {
                    ProgressView(value: progress, total: 1.0)
                        .progressViewStyle(.linear)
                        .frame(width: 140)
                        .animation(.easeOut(duration: 0.2), value: progress)
                }
            }
            Button(L10n.text("取消导出"), action: viewModel.cancelExport)
                .font(.caption.weight(.semibold))
                .disabled(viewModel.isStoppingHDRExport)
                .accessibilityIdentifier("editor.exportProgress.cancel")
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(.regularMaterial, in: Capsule())
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("editor.exportProgress")
    }

    var exportSavingBanner: some View {
        HStack(spacing: 8) {
            if !reduceMotion {
                ProgressView()
                    .progressViewStyle(.circular)
                    .controlSize(.small)
            }
            Text(viewModel.isStoppingHDRExport ? L10n.text("正在停止…") : L10n.text("正在保存"))
                .font(.caption.weight(.medium))
            if viewModel.canCancelExport {
                Button(L10n.text("取消导出"), action: viewModel.cancelExport)
                    .font(.caption.weight(.semibold))
                    .disabled(viewModel.isStoppingHDRExport)
                    .accessibilityIdentifier("editor.exportSaving.cancel")
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(.regularMaterial, in: Capsule())
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("editor.exportSaving")
    }

    var emptyCanvasLoadingView: some View {
        VStack(spacing: 12) {
            if !reduceMotion {
                ProgressView()
                    .progressViewStyle(.circular)
                    .controlSize(.regular)
                    .tint(.yellow)
            }
            Text(L10n.text("正在导入照片…"))
                .font(.subheadline.weight(.medium))
                .foregroundStyle(.white)
        }
        .padding(.horizontal, 24)
        .padding(.vertical, 20)
        .background(Color.black.opacity(0.45), in: RoundedRectangle(cornerRadius: 12))
        .overlay {
            RoundedRectangle(cornerRadius: 12)
                .strokeBorder(Color.white.opacity(0.12), lineWidth: 1)
        }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("editor.empty.loading")
    }

    func editorActivityBanner(titleKey: String) -> some View {
        HStack(spacing: 8) {
            if !reduceMotion {
                ProgressView()
                    .progressViewStyle(.circular)
                    .controlSize(.small)
                    .tint(.yellow)
            }
            Text(L10n.text(titleKey))
                .font(.caption.weight(.medium))
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(.regularMaterial, in: Capsule())
        .overlay {
            Capsule()
                .strokeBorder(Color.white.opacity(0.14), lineWidth: 1)
        }
        .allowsHitTesting(false)
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("editor.activity.banner")
    }

    var previewProgressLine: some View {
        IndeterminateProgressLine(height: 3)
            .accessibilityLabel(L10n.text(editorLoadingPresentation.progressAccessibilityKey))
            .accessibilityIdentifier("editor.preview.updating")
    }

    @ViewBuilder var adjustmentPanel: some View {
        Group {
            if viewModel.quickPresetsVisible {
                VStack(alignment: .leading, spacing: 6) {
                    if settings.isHDREditing {
                        let revision = viewModel.sourceRevision
                        HDRLookControls(settings: Binding(get: { settings.hdr ?? HDRSettings() },
                            set: { if viewModel.sourceRevision == revision && settings.isHDREditing && !isEditorDraftActive { settings.hdr = $0 } }
                        ), onEditingChanged: setSliderEditing, onCancelled: cancelSliderInteraction,
                           onResourceRestored: { viewModel.retryPreview(settings: settings) })
                            .padding(.horizontal, 16).id(revision).disabled(editorBusy || editingLocked || isEditorDraftActive)
                    }
                    IOSQuickPresetView(model: viewModel, requestAction: requestAdjustmentAction,
                        manage: { adjustmentSheet = .presets }, undo: undoQuickPreset,
                        libraryRevision: coordinator.presetLibraryRevision,
                        canSavePreset: viewModel.isLookAvailable(for: settings))
                }
            } else { valuePanel }
        }.disabled(settings.isHDREditing && !viewModel.quickPresetsVisible && !supportsHDR(currentEditorTool))
            .environment(\.compactAdjustmentRows, [AdjustmentKind.temperature, .tint, .hsl, .vignette, .grain, .noiseReduction].contains(selectedAdjustment ?? .strength) || coordinator.selectedColorScienceTool == .halation || coordinator.selectedColorScienceTool == .bloom || coordinator.selectedColorScienceTool == .captureSharpening)
            .environment(\.adjustmentFine, adjustmentFine)
            .environment(\.adjustmentInputContext, parameterInputContext)
            .padding(.vertical, 4)
    }

    var usesNormalX3f: Bool { viewModel.sourceIsX3f && settings.x3fMode == .normal }

    var processingContextSheet: some View {
            NavigationStack {
                Form {
                    Text(selectedFilmName)
                    editSaveStatus
                    if let status = viewModel.processingMigrationStatus {
                        Text(L10n.text(status)).font(.caption).foregroundStyle(.secondary)
                            .accessibilityIdentifier("processing.migration.status")
                    }
                    if viewModel.processingMigrationReceipt?.status == .migrated {
                        Button(L10n.text("回到迁移前")) { coordinator.confirmingProcessingRollback = true }
                            .disabled(isEditorDraftActive || editorBusy || viewModel.matchingProcessing)
                            .accessibilityIdentifier("processing.migration.rollback")
                    }
                    if viewModel.sourceIsHDR || viewModel.sourceSupportsCameraHDR {
                        Toggle(L10n.text("HDR 编辑"),isOn:Binding(
                            get:{ settings.isHDREditing || viewModel.cameraHDRPreflight },
                            set:setHDREditing
                        ))
                            .disabled(isEditorDraftActive || editorBusy || viewModel.previewRendering)
                            .accessibilityIdentifier("hdr.editMode")
                    }
                    if settings.isHDREditing {
                        HDRMonitoringControls(state:hdrDisplay)
                        HDRRenditionControls(settings: Binding(
                            get: { settings.hdr?.renditionSettings ?? HDRRenditionSettings() },
                            set: { if settings.isHDREditing { settings.hdr?.renditionSettings = $0 } }
                        ), onEditingChanged: setSliderEditing, onCancelled: cancelSliderInteraction)
                            .id(viewModel.sourceRevision)
                            .disabled(isEditorDraftActive || editorBusy)
                        if viewModel.sourceSupportsCameraHDR, !viewModel.sourceIsProRAW, let hdr = settings.hdr {
                            HDRCameraDevelopmentControls(settings: hdr.cameraDevelopmentSettings,
                                supportsBayerDevelopment: viewModel.rawHDRSource?.supportsBayerDevelopment == true,
                                apply: applyHDRCameraDevelopment,
                                onResourceRestored: { viewModel.retryPreview(settings: settings) })
                                .id(viewModel.sourceRevision).disabled(isEditorDraftActive || editorBusy)
                        }
                    }
                    if coordinator.showsProcessingVersionPicker {
                        Picker(L10n.text("处理版本"), selection: Binding(
                            get: { settings.processing },
                            set: { coordinator.selectProcessingVersion($0) }
                        )) {
                            Text(L10n.text("处理 v1（旧版）")).tag(ProcessingIdentity.legacy)
                            Text(L10n.text("处理 v2")).tag(ProcessingIdentity.c5)
                            Text(L10n.text("处理 v3")).tag(ProcessingIdentity.v3)
                            Text(L10n.text("处理 v4")).tag(ProcessingIdentity.v4)
                            Text(L10n.text("处理 v5")).tag(ProcessingIdentity.v5)
                        }
                        .id(localizationLocale.identifier)
                        .disabled(!coordinator.canChangeProcessingVersion)
                        .accessibilityIdentifier("processing.version")
                    }
                    if coordinator.showsCaptureSharpeningToolEntry {
                        let cs = settings.captureSharpening
                        let csSummary = !settings.processing.supportsRawFrontEndV4 ? L10n.text("需处理 v4") : (settings.activeAIDenoise ? L10n.text("AI 降噪开启时不生效。") : (!cs.enabled ? L10n.text("停用") : (cs.radiusMode == .auto ? L10n.text("自动") : String(format: "%.2f px", locale: L10n.locale, cs.radius))))
                        HStack {
                            VStack(alignment: .leading, spacing: 2) { Text(L10n.text("捕获锐化")); Text(csSummary).font(.caption).foregroundStyle(.secondary).accessibilityIdentifier("processing.captureSharpening.status") }
                            Spacer()
                            Button(L10n.text("在细节中调整")) { coordinator.jumpToCaptureSharpeningTool() }.disabled(editorBusy || isEditorDraftActive).accessibilityIdentifier("processing.captureSharpening.jump")
                        }
                    }
                    if coordinator.showsCameraInputProfileControls {
                        IOSCameraInputProfileControls(coordinator: coordinator, viewModel: viewModel)
                    }
                    if viewModel.sourceIsX3f {
                        Picker(L10n.text("X3F 显影"), selection: Binding(get: { settings.x3fMode }, set: { mode in
                            var next = settings
                            next.selectX3fMode(mode)
                            settings = next
                        })) {
                            ForEach(X3fMode.allCases) { mode in
                                Text(mode.title).tag(mode).disabled(mode == .normal && sony2fuji_x3f_available() == 0)
                            }
                        }
                        .disabled(isEditorDraftActive || editorBusy)
                        .accessibilityIdentifier("x3f.mode")
                        Text(L10n.text(usesNormalX3f ? "以文件保存的显影为基准，白平衡作相对调整。" : "保留旧版的特殊色彩。"))
                            .font(.caption).foregroundStyle(.secondary)
                    }
                    if viewModel.sourceKind == .raw && !settings.isHDREditing {
                        Picker(L10n.text("曝光基准"), selection: $coordinator.settings.exposureMode) {
                            ForEach(RawExposureMode.allCases) { Text($0.title).tag($0) }
                        }.disabled(isEditorDraftActive || editorBusy || usesNormalX3f)
                    }
                }
                .navigationTitle(L10n.text("照片处理设置"))
                .toolbar { ToolbarItem(placement: .confirmationAction) { Button(L10n.text("关闭")) { coordinator.dismissProcessingContext() } } }
            }.presentationDetents([.medium, .large])
                .alert(L10n.text("回到迁移前"), isPresented: $coordinator.confirmingProcessingRollback) {
                    Button(L10n.text("回到迁移前")) { viewModel.rollbackProcessingMigration(settings: settings) }
                    Button(L10n.text("取消"), role: .cancel) { }
                } message: { Text(L10n.text("将恢复迁移前的全部调整，之后的修改会被替换。")) }
    }

    private var parameterInputContext: AdjustmentInputContext {
        let source = viewModel.sourceRevision
        let workspaceTool = currentWorkspaceTool
        let tool = currentEditorTool
        let channel = hslChannel
        let grading = coordinator.gradingZone
        let gradingGlobal = coordinator.gradingGlobalSelected
        let perspective = coordinator.geometryPerspective, rotation = coordinator.geometryRotation
        let maskLayerID = coordinator.selectedMaskLayerID
        let maskCompID = coordinator.selectedMaskComponentID
        let spotID = coordinator.selectedSpotHealID
        let hdr = settings.isHDREditing
        let isMatching = {
            viewModel.sourceRevision == source && currentWorkspaceTool == workspaceTool && settings.isHDREditing == hdr &&
                (tool != .adjustment(.hsl) || hslChannel == channel) &&
                (tool != .adjustment(.colorGrading) || (coordinator.gradingZone == grading && coordinator.gradingGlobalSelected == gradingGlobal)) &&
                (tool != .geometry || coordinator.geometryPerspective == perspective && coordinator.geometryRotation == rotation) &&
                (workspaceTool != .localMasks || (coordinator.selectedMaskLayerID == maskLayerID && coordinator.selectedMaskComponentID == maskCompID)) &&
                (workspaceTool != .spotHeal || coordinator.selectedSpotHealID == spotID)
        }
        return AdjustmentInputContext(id: "\(source).\(workspaceTool.stableID).\(channel).\(grading.rawValue).\(gradingGlobal).\(perspective).\(rotation).\(maskLayerID ?? "").\(maskCompID ?? "").\(spotID ?? "").\(hdr)", isCurrent: isMatching, canChange: { !viewModel.adjustmentInteractionRejected }, onInteractionCancelled: {
            if isMatching() {
                cancelSliderInteraction()
            }
        })
    }

    @ViewBuilder
    var editSaveStatus: some View {
        switch viewModel.editSaveState {
        case .idle:
            EmptyView()
        case .restored:
            editSaveLabel(L10n.text("已恢复上次调整"), symbol: "checkmark.circle.fill")
                .foregroundStyle(.secondary)
        case .saved:
            editSaveLabel(L10n.text("调整已保存"), symbol: "checkmark.circle.fill")
                .foregroundStyle(.secondary)
        case .failed(let message):
            Button {
                retryEditorSave()
            } label: {
                editSaveLabel(L10n.text("调整未保存 · 重试"), symbol: "exclamationmark.triangle.fill")
                    .frame(minWidth: 44, minHeight: 44)
            }
            .foregroundStyle(.orange)
            .accessibilityValue(message)
        }
    }

    private func editSaveLabel(_ title: String, symbol: String) -> some View {
        ViewThatFits(in: .horizontal) {
            Label(title, systemImage: symbol).fixedSize()
            Image(systemName: symbol)
        }
        .font(.caption)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(title)
    }

    func groupNavigation(side: Bool, singleLine: Bool = false, availableWidth: CGFloat = 0) -> some View {
        let buttonWidth = groupNavigationButtonWidth
        let buttonHeight: CGFloat = singleLine ? 48 : groupNavigationButtonHeight
        let items = mobileEditorGroupItems
        return ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 0) {
                ForEach(items) { item in
                    let width = singleLine ? max(max(44, (availableWidth - 16) / CGFloat(max(items.count, 1))), ceil((item.title as NSString).size(withAttributes:
                        [.font: UIFont.preferredFont(forTextStyle: .caption1)]).width) + 16) : buttonWidth
                    switch item {
                    case .adjustment(let group):
                        groupNavigationButton(group, width: width, height: buttonHeight, singleLine: singleLine)
                    case .local:
                        localGroupNavigationButton(width: width, height: buttonHeight, singleLine: singleLine)
                    }
                }
            }
            .padding(.horizontal, 8)
        }
        .frame(height: buttonHeight)
        .disabled(editorBusy)
        .accessibilityIdentifier("editor.groups")
    }

    private func groupNavigationButton(_ group: EditorAdjustmentGroup, width: CGFloat, height: CGFloat,
                                       singleLine: Bool = false) -> some View {
        let isSelected = !coordinator.localGroupSelected && selectedGroup == group
        return Button { selectEditorGroup(group) } label: {
            VStack(spacing: 4) {
                Text(group.title).font(.caption).lineLimit(singleLine ? 1 : 2)
                    .multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
                    .modifier(OptionalGeometryObserver(action: testHooks.onGroupTextFrame.map { hook in
                        { frame in hook(group, frame) }
                    }))
                Circle().fill(resetModified(.group(group)) ? Color.yellow : .clear).frame(width: 4, height: 4)
            }
            .padding(.horizontal, 4)
            .frame(width: width, height: height)
            .contentShape(Rectangle())
            .modifier(OptionalGeometryObserver(action: testHooks.onGroupButtonFrame.map { hook in
                { frame in hook(group, frame, height) }
            }))
            .foregroundStyle(isSelected ? Color.yellow : .primary)

        }
        .buttonStyle(.plain)
        .disabled(settings.isHDREditing && group != .looks && !EditorAdjustmentRules.tools(group).contains(where:supportsHDR))
        .accessibilityLabel(group.title)
        .accessibilityValue(resetModified(.group(group)) ? L10n.text("已调整") : "")
        .accessibilityAddTraits(isSelected ? .isSelected : [])
        .accessibilityIdentifier("editor.group.\(group.rawValue)")
    }

    private func localGroupNavigationButton(width: CGFloat, height: CGFloat, singleLine: Bool = false) -> some View {
        let title = MobileEditorGroupItem.local.title
        let modified = !settings.isHDREditing &&
            (!workingSettings.localMaskSettings.isEmpty || !workingSettings.spotHealSettings.isEmpty)
        let isSelected = coordinator.localGroupSelected && !settings.isHDREditing
        let disabled = settings.isHDREditing
        return ZStack {
            Button { selectLocalEditorGroup() } label: {
                VStack(spacing: 4) {
                    Text(title).font(.caption).lineLimit(singleLine ? 1 : 2)
                        .multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
                    Circle().fill(modified ? Color.yellow : .clear).frame(width: 4, height: 4)
                }
                .padding(.horizontal, 4)
                .frame(width: width, height: height)
                .contentShape(Rectangle())
                .foregroundStyle(isSelected ? Color.yellow : .primary)
            }
            .buttonStyle(.plain)
            .disabled(disabled)
            .opacity(disabled ? 0.38 : 1)
            .accessibilityLabel(title)
            .accessibilityValue(modified ? L10n.text("已调整") : "")
            .accessibilityAddTraits(isSelected ? .isSelected : [])
            .accessibilityIdentifier("editor.group.local")
            if disabled && !editorBusy {
                Color.clear
                    .contentShape(Rectangle())
                    .onTapGesture { coordinator.showToolNotice(L10n.text("HDR 模式暂不支持此工具。")) }
                    .accessibilityHidden(true)
            }
        }
    }

    func editorToolAccessibilityValue(_ tool: EditorToolSelection) -> String {
        switch tool {
        case .film: return selectedFilmName
        case .recipe: return settings.masterRecipe?.title ?? L10n.text("无配方")
        case .adjustment(.toneCurve) where !settings.editingCurveSettings.isDefault:
            let n = settings.editingCurveSettings.labeledPoints.count
            return n > 0 ? L10n.format("多点曲线（%d 个控制点）", n) : L10n.text("已调整")
        case .adjustment(let adjustment):
            return DisplayV5RelativeWhiteBalance.accessibilityLabel(for: adjustment, in: settings, isRaw: viewModel.sourceKind == .raw)
        case .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation:
            guard let keyPath = tool.hdrRenditionKeyPath else { return "" }
            let value = settings.hdr?.renditionSettings[keyPath: keyPath] ?? 0
            let isEV = tool == .hdrPeakLimit || tool == .hdrSDRExposure
            let number = value == 0 ? "0" : String(format: isEV ? "%+.1f" : "%+.0f", locale: L10n.locale, value)
            return "\(number) \(isEV ? "EV" : "%")"
        case .captureSharpening: return settings.captureSharpening.enabled ? (settings.captureSharpening.radiusMode == .auto ? L10n.text("自动") : String(format: "%.2f px", locale: L10n.locale, settings.captureSharpening.radius)) : L10n.text("停用")
        default: return resetModified(.tool(tool)) ? L10n.text("已调整") : ""
        }
    }
}

extension IOSEditorWorkspaceTool {
    var stableID: String {
        switch self {
        case .standard(let tool): return tool.stableID
        case .localMasks: return "localMasks"
        case .spotHeal: return "spotHeal"
        }
    }
}

extension EditorToolSelection {
    var scalar: AdjustmentKind? { if case .adjustment(let value) = self { return value }; return nil }
    var stableID: String {
        switch self {
        case .film: return "film"
        case .recipe: return "masterRecipe"
        case .lens: return "lens"
        case .geometry: return "geometry"
        case .adjustment(let kind): return kind.rawValue
        case .pointColor: return "pointColor"
        case .selectiveColor: return "selectiveColor"
        case .bwMixer: return "bwMixer"
        case .cameraCalibration: return "cameraCalibration"
        case .halation: return "halation"
        case .bloom: return "bloom"
        case .captureSharpening: return "captureSharpening"
        case .hdrPeakLimit: return "hdrPeakLimit"
        case .hdrSDRExposure: return "hdrSDRExposure"
        case .hdrSDRContrast: return "hdrSDRContrast"
        case .hdrSDRSaturation: return "hdrSDRSaturation"
        }
    }
    var title: String {
        switch self {
        case .film: return L10n.text("胶片")
        case .recipe: return L10n.text("大师配方")
        case .lens: return L10n.text("镜头")
        case .geometry: return L10n.text("几何")
        case .adjustment(let kind): return kind.title
        case .pointColor: return L10n.text("点颜色")
        case .selectiveColor: return L10n.text("可选颜色")
        case .bwMixer: return L10n.text("黑白")
        case .cameraCalibration: return L10n.text("相机校准")
        case .halation: return L10n.text("光晕")
        case .bloom: return L10n.text("柔光")
        case .captureSharpening: return L10n.text("捕获锐化")
        case .hdrPeakLimit: return L10n.text("HDR 亮度上限")
        case .hdrSDRExposure: return L10n.text("SDR 底图曝光")
        case .hdrSDRContrast: return L10n.text("SDR 底图对比度")
        case .hdrSDRSaturation: return L10n.text("SDR 底图饱和度")
        }
    }
    var symbol: String {
        switch self {
        case .film: return "film"
        case .recipe: return "square.stack.3d.up"
        case .lens: return "viewfinder"
        case .geometry: return "crop.rotate"
        case .adjustment(let kind): return kind.iconName
        case .pointColor: return "eyedropper"
        case .selectiveColor: return "circle.hexagongrid"
        case .bwMixer: return "circle.lefthalf.filled"
        case .cameraCalibration: return "camera.aperture"
        case .halation: return "sun.haze"
        case .bloom: return "rays"
        case .captureSharpening: return "scope"
        case .hdrPeakLimit: return "sun.max"
        case .hdrSDRExposure: return "plusminus.circle"
        case .hdrSDRContrast: return "circle.lefthalf.filled"
        case .hdrSDRSaturation: return "drop.halffull"
        }
    }
}

private struct PhotoComparisonControlBoundsKey: PreferenceKey {
    static var defaultValue = CGRect.zero
    static func reduce(value: inout CGRect, nextValue: () -> CGRect) { value = nextValue() }
}
