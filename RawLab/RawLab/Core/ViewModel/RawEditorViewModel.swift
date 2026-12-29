import RawLabKit
import RawLabNative
import CoreGraphics
import Foundation
import ImageIO
import Observation
import UIKit

@Observable
final class RawEditorViewModel: EditorResetSourceCapabilities {
    @Observable
    final class CanvasState {
        var storedPreviewImage: UIImage?
        var previewSurface: IOSurfaceFrame?
        var storedBasePreviewImage: UIImage?
        var basePreviewSurface: IOSurfaceFrame?
        var sharpenMaskPreviewActive = false
        var sharpenMaskOverlay: UIImage?
        var captureSharpeningMaskPreviewActive = false; var captureSharpeningMaskPreviewImage: UIImage?
        var localMaskOverlayImage: UIImage?
        var detailOverlay: PhotoDetailOverlay?
        var detailTiles: [PhotoDetailOverlay] = []
        var detailBacking: PhotoDetailBacking?
        var hdrPresentation: HDRPresentation?
        var hdrReference: HDRPresentation?
        var referencePreviewImage: UIImage?
        var referenceHDRPresentation: HDRPresentation?
        var referenceHistogram: Sony2FujiProcessor.RGBHistogram?
        var referenceSource: ReferenceSourceKind?
        var referenceLoading = false
        var referenceError: String?
        var referenceGeometrySettings: GeometrySettings?
        var referenceSourceSize: CGSize?
        var nativeImageSize: CGSize?
        var sourceNativeSize: CGSize?
        var hasImage = false
        var previewRendering = false
        var previewResizePending = false
        var previewFailed = false
    }

    @Observable
    final class SettingsState {
        var unreadableLooks: [LookLibrary.UnreadableLook] = []
        var availableLUTs: [LUTOption] = []
        var lookBrowser = LookBrowserState()
        var recentLooks = RecentLooks()
        var rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance?
        var rawSourceSupportsDetail: Bool = false
        var captureSharpeningReport: CaptureSharpeningReport?; var openedCaptureSharpeningDefault: CaptureSharpeningSettings = .v4LegacyDefault
        var openedWaveletDenoiseDefault = WaveletDenoiseSettings()
        var lensInfo: LensInfo?
        var masterRecipePreviews: [String: UIImage] = [:]
    }

    @Observable
    final class ToolState {
        var histogram: Sony2FujiProcessor.RGBHistogram? = nil
        var baseHistogram: Sony2FujiProcessor.RGBHistogram? = nil
        var adjustmentInteractionRejected = false
        var adjustmentHistoryRevision = UUID()
        var adjustmentRestoredSettings: RawSettings?
        var adjustmentHistoryResults: [IOSAdjustmentTransferOutcome] = []
        var adjustmentPreparing = false
    }

    @Observable
    final class DocumentState {
        var sourceIsHDR = false
        var rawHDRSource: HDRSourceInfo?
        var cameraHDRPreflight = false
        var sourceFile: PhotoSourceFile?
        var sourceRevision = UUID()
        var importedPhotoRevision = UUID()
        var sourceDisplayName: String?
        var processingMigrationReceipt: ProcessingMigrationReceipt<PhotoEditState>?
        var matchingProcessing = false
        var quickPresetsVisible = false
        var quickPresetState = IOSQuickPresetState.idle
        var editSnapshots: [EditSnapshotEntry] = []
        var quarantinedEditSnapshots: [QuarantinedEditSnapshot] = []
        var snapshotLoadError: String?
        var snapshotActionError: String?
        var dngEmbeddedProfiles: [DngEmbeddedProfileEntry] = []
        var importedInputProfiles: [StoredCameraInputProfileRecord] = []
        var inputProfileError: String?
        var inputProfileMissing = false
        var isImportingInputProfile = false
        var inputProfileCatalogRevision: UUID?
    }

    @Observable
    final class ExportState {
        var isExportingHDR = false; var canCancelExport = false
        var hdrExportProgress: Double? = nil
        var isStoppingHDRExport = false
        var collectionExportPreparing = false
        var collectionExportFreezing = false
        var collectionExportReview: IOSCollectionExportReview?
        var collectionExportError: String?
    }

    @Observable
    final class StatusState {
        var statusMessage: String?
        var transferResultNotices: [String] = []
        var statusHasDiagnostics = false
        var retryLegacyX3fImport: ((@escaping (RawSettings) -> Void) -> Void)?
        var resetUnusableImportRecord: ((((RawSettings) -> Void)?) -> Void)?
        var isBusy = false
        var isLoadingLUTs = false
        var isImportingLooks = false
        var isUpdatingLooks = false
        var editSaveState: EditSaveState = .idle
    }

    let canvasState = CanvasState()
    let settingsState = SettingsState()
    let toolState = ToolState()
    let documentState = DocumentState()
    let exportState = ExportState()
    let statusState = StatusState()

    enum PreviewQuality: Equatable {
        case interactive
        case final
    }

    var previewSurface: IOSurfaceFrame? {
        get { canvasState.previewSurface }
        set { canvasState.previewSurface = newValue }
    }

    var basePreviewSurface: IOSurfaceFrame? {
        get { canvasState.basePreviewSurface }
        set { canvasState.basePreviewSurface = newValue }
    }

    func setPreviewSurfaceFrame(_ surface: IOSurfaceFrame?, cachedImage: UIImage? = nil) {
        canvasState.previewSurface = surface
        canvasState.storedPreviewImage = cachedImage
        if sharpenMaskPreviewActive {
            updateSharpenMaskPreviewIfNeeded(
                radius: currentPreviewSettings.sharpenV2Settings.radius,
                masking: currentPreviewSettings.sharpenV2Settings.masking
            )
        }
    }

    func setBasePreviewSurfaceFrame(_ surface: IOSurfaceFrame?, cachedImage: UIImage? = nil) {
        canvasState.basePreviewSurface = surface
        canvasState.storedBasePreviewImage = cachedImage
    }

    var previewImage: UIImage? {
        get {
            if let existing = canvasState.storedPreviewImage { return existing }
            guard let surface = canvasState.previewSurface,
                  let cg = IOSurfaceDisplaySupport.makeCGImage(from: surface) else { return nil }
            let image = UIImage(cgImage: cg, scale: 1, orientation: .up)
            canvasState.storedPreviewImage = image
            viewportEngine.storeMaterializedPreviewImage(image, for: surface)
            return image
        }
        set {
            canvasState.storedPreviewImage = newValue
            canvasState.previewSurface = nil
            if sharpenMaskPreviewActive {
                updateSharpenMaskPreviewIfNeeded(
                    radius: currentPreviewSettings.sharpenV2Settings.radius,
                    masking: currentPreviewSettings.sharpenV2Settings.masking
                )
            }
        }
    }
    var sharpenMaskPreviewActive: Bool {
        get { canvasState.sharpenMaskPreviewActive }
        set { canvasState.sharpenMaskPreviewActive = newValue }
    }
    var sharpenMaskOverlay: UIImage? {
        get { canvasState.sharpenMaskOverlay }
        set { canvasState.sharpenMaskOverlay = newValue }
    }
    var localMaskOverlayImage: UIImage? {
        get { canvasState.localMaskOverlayImage }
        set { canvasState.localMaskOverlayImage = newValue }
    }
    @ObservationIgnored var localMaskOverlayEpoch: UInt64 = 0
    @ObservationIgnored var localMaskOverlayCache: [LocalMaskOverlayCacheKey: UIImage] = [:]
    @ObservationIgnored var localMaskOverlayWorkItem: DispatchWorkItem?
    /// 拖动中的蒙版区域一次只画一张，画的过程中来的最新请求先存在后一项里。
    @ObservationIgnored var localMaskOverlayDragging = false
    @ObservationIgnored var localMaskOverlayNext: (() -> Void)?
    @ObservationIgnored var detectSubjectOperation: (CGImage, SubjectMaskRequest) throws -> LocalMaskRaster = {
        try SubjectMaskDetector.detect(in: $0, request: $1)
    }
    private let sharpenMaskQueue = DispatchQueue(label: "com.rawlab.sharpen-mask", qos: .userInitiated)
    @ObservationIgnored private var sharpenMaskRequestEpoch: UInt64 = 0
    @ObservationIgnored var captureSharpeningMaskRequestEpoch: UInt64 = 0
    @ObservationIgnored private var cachedMaskSourceFrameID: ObjectIdentifier?
    @ObservationIgnored private var cachedMaskSourceSize: (width: Int, height: Int) = (0, 0)
    @ObservationIgnored private var cachedMaskSourceData: Data?
    var detailOverlay: PhotoDetailOverlay? {
        get { canvasState.detailOverlay }
        set { canvasState.detailOverlay = newValue }
    }
    var detailTiles: [PhotoDetailOverlay] {
        get { canvasState.detailTiles }
        set { canvasState.detailTiles = newValue }
    }
    var detailBacking: PhotoDetailBacking? {
        get { canvasState.detailBacking }
        set { canvasState.detailBacking = newValue }
    }
    var hdrPresentation: HDRPresentation? {
        get { canvasState.hdrPresentation }
        set { canvasState.hdrPresentation = newValue }
    }
    var hdrReference: HDRPresentation? {
        get { canvasState.hdrReference }
        set { canvasState.hdrReference = newValue }
    }
    var sourceIsHDR: Bool {
        get { documentState.sourceIsHDR }
        set { documentState.sourceIsHDR = newValue }
    }
    var rawHDRSource: HDRSourceInfo? {
        get { documentState.rawHDRSource }
        set { documentState.rawHDRSource = newValue }
    }
    var sourceSupportsCameraHDR: Bool { rawHDRSource != nil }
    var sourceIsProRAW: Bool { rawHDRSource?.isProRAW == true }
    var isCameraRawHDR: Bool { sourceSupportsCameraHDR && !sourceIsProRAW }
    var cameraHDRPreflight: Bool {
        get { documentState.cameraHDRPreflight }
        set { documentState.cameraHDRPreflight = newValue }
    }
    @ObservationIgnored var importPreviousRevision: UUID?
    var nativeImageSize: CGSize? {
        get { canvasState.nativeImageSize }
        set { canvasState.nativeImageSize = newValue }
    }
    var sourceNativeSize: CGSize? {
        get { canvasState.sourceNativeSize }
        set { canvasState.sourceNativeSize = newValue }
    }
    var basePreviewImage: UIImage? {
        get {
            if let existing = canvasState.storedBasePreviewImage { return existing }
            guard let surface = canvasState.basePreviewSurface,
                  let cg = IOSurfaceDisplaySupport.makeCGImage(from: surface) else { return nil }
            let image = UIImage(cgImage: cg, scale: 1, orientation: .up)
            canvasState.storedBasePreviewImage = image
            viewportEngine.storeMaterializedBasePreviewImage(image, for: surface)
            return image
        }
        set {
            canvasState.storedBasePreviewImage = newValue
            canvasState.basePreviewSurface = nil
        }
    }
    var hasImage: Bool {
        get { canvasState.hasImage }
        set { canvasState.hasImage = newValue }
    }
    var statusMessage: String? {
        get { statusState.statusMessage }
        set {
            statusState.statusMessage = newValue
            statusHasDiagnostics = false
            retryLegacyX3fImport = nil
            resetUnusableImportRecord = nil
        }
    }
    var transferResultNotices: [String] {
        get { statusState.transferResultNotices }
        set { statusState.transferResultNotices = newValue }
    }
    @ObservationIgnored var hdrResourceNotice = HDRResourceNotice()
    @ObservationIgnored var sdrDegradedLookNoticeKey: String?
    var statusHasDiagnostics: Bool {
        get { statusState.statusHasDiagnostics }
        set { statusState.statusHasDiagnostics = newValue }
    }
    var retryLegacyX3fImport: ((@escaping (RawSettings) -> Void) -> Void)? {
        get { statusState.retryLegacyX3fImport }
        set { statusState.retryLegacyX3fImport = newValue }
    }
    var resetUnusableImportRecord: ((((RawSettings) -> Void)?) -> Void)? {
        get { statusState.resetUnusableImportRecord }
        set { statusState.resetUnusableImportRecord = newValue }
    }
    var isBusy: Bool {
        get { statusState.isBusy }
        set {
            let wasBusy = statusState.isBusy
            statusState.isBusy = newValue
            if wasBusy && !newValue && masterRecipePreviewPanelVisible {
                pumpNextMasterRecipePreview()
            }
        }
    }
    var isExportingHDR: Bool {
        get { exportState.isExportingHDR }
        set { exportState.isExportingHDR = newValue }
    }
    var hdrExportProgress: Double? {
        get { exportState.hdrExportProgress }
        set { exportState.hdrExportProgress = newValue }
    }
    var isStoppingHDRExport: Bool {
        get { exportState.isStoppingHDRExport }
        set { exportState.isStoppingHDRExport = newValue }
    }
    final class ExportCancellation {
        private let lock = NSLock()
        private var cancelled = false
        var isCancelled: Bool { lock.lock(); defer { lock.unlock() }; return cancelled }
        func cancel() { lock.lock(); cancelled = true; lock.unlock() }
    }
    var hdrExportCancellation: ExportCancellation?
    func cancelHDRExport() { if isExportingHDR { cancelExport() } }
    func cancelExport() {
        if isExportingHDR || canCancelExport { isStoppingHDRExport = true }
        hdrExportCancellation?.cancel()
    }
    final class ImportCancellation {
        private let lock = NSLock()
        private var cancelled = false
        var isCancelled: Bool { lock.lock(); defer { lock.unlock() }; return cancelled }
        func cancel() { lock.lock(); cancelled = true; lock.unlock() }
    }
    @ObservationIgnored var activeImportCancellation: ImportCancellation?
    var previewRendering: Bool {
        get { canvasState.previewRendering }
        set { canvasState.previewRendering = newValue }
    }
    var previewResizePending: Bool {
        get { canvasState.previewResizePending }
        set { canvasState.previewResizePending = newValue }
    }
    var previewFailed: Bool {
        get { canvasState.previewFailed }
        set { canvasState.previewFailed = newValue }
    }
    @ObservationIgnored var hslSourceRevision: UInt64 = 1
    @ObservationIgnored var hslFrameRevision: UInt64 = 0
    @ObservationIgnored var acceptedPreviewRequest: PreviewRequest?
    @ObservationIgnored var wbProbeDisplayLongEdge: Int?
    @ObservationIgnored var acceptedPreviewFrameID: UUID? { didSet { if oldValue != acceptedPreviewFrameID { hslFrameRevision &+= 1 } } }
    @ObservationIgnored var committedPreviewSettings: RawSettings?
    @ObservationIgnored var openBaselineCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    @ObservationIgnored var openBaselineWaveletDenoise = WaveletDenoiseSettings()

    struct ComparisonReferenceKey: Equatable {
        let sourceRevision: UUID
        let file: PhotoSourceFile?
        let identity: PhotoIdentity?
        let kind: ImageSourceKind?
        let processing: ProcessingIdentity
        let captureSharpening: CaptureSharpeningSettings; var rawDetail: Bool { captureSharpening.enabled }
        let x3fMode: X3fMode
        let inputProfile: CameraInputProfileSettings?
        let exposureMode: RawExposureMode
        let geometry: GeometrySettings
        let lens: LensCorrectionSettings
        let longEdge: Int
        let hdrMode: HDRSettings.Mode?
        let hdrCamera: HDRCameraDevelopmentSettings?
    }
    @ObservationIgnored var comparisonReferenceKey: ComparisonReferenceKey?
    @ObservationIgnored var basePreviewLens = LensCorrectionSettings()
    var histogram: Sony2FujiProcessor.RGBHistogram? {
        get { toolState.histogram }
        set { toolState.histogram = newValue }
    }
    var baseHistogram: Sony2FujiProcessor.RGBHistogram? {
        get { toolState.baseHistogram }
        set { toolState.baseHistogram = newValue }
    }
    var unreadableLooks: [LookLibrary.UnreadableLook] {
        get { settingsState.unreadableLooks }
        set { settingsState.unreadableLooks = newValue }
    }
    var availableLUTs: [LUTOption] {
        get { settingsState.availableLUTs }
        set { settingsState.availableLUTs = newValue }
    }
    var lookBrowser: LookBrowserState {
        get { settingsState.lookBrowser }
        set { settingsState.lookBrowser = newValue }
    }
    var recentLooks: RecentLooks {
        get { settingsState.recentLooks }
        set { settingsState.recentLooks = newValue }
    }
    @ObservationIgnored var recentLooksURL: URL?
    var isLoadingLUTs: Bool {
        get { statusState.isLoadingLUTs }
        set { statusState.isLoadingLUTs = newValue }
    }
    var isImportingLooks: Bool {
        get { statusState.isImportingLooks }
        set { statusState.isImportingLooks = newValue }
    }
    var isUpdatingLooks: Bool {
        get { statusState.isUpdatingLooks }
        set { statusState.isUpdatingLooks = newValue }
    }
    var isLookLibraryBusy: Bool { isImportingLooks || isUpdatingLooks }
    var rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance? {
        get { settingsState.rawWhiteBalance }
        set { settingsState.rawWhiteBalance = newValue }
    }
    var rawSourceSupportsDetail: Bool {
        get { settingsState.rawSourceSupportsDetail }
        set { settingsState.rawSourceSupportsDetail = newValue }
    }
    var lensInfo: LensInfo? {
        get { settingsState.lensInfo }
        set { settingsState.lensInfo = newValue }
    }
    var editSaveState: EditSaveState {
        get { statusState.editSaveState }
        set { statusState.editSaveState = newValue }
    }

    enum EditSaveState: Equatable {
        case idle
        case restored
        case saved
        case failed(String)
    }

    struct PreviewRequest: Equatable {
        let settings: RawSettings
        let quality: PreviewQuality
        let includeHistogram: Bool
        let longEdge: Int

        /// 这一帧能否直接用作 `other` 的结果：只动了不起作用的蒙版，画质和尺寸也不低于要求。
        func covers(_ other: PreviewRequest) -> Bool {
            settings.localMaskSettings != other.settings.localMaskSettings && settings.rendersSamePixels(as: other.settings)
                && (quality == .final || other.quality == quality) && (includeHistogram || !other.includeHistogram)
                && longEdge >= other.longEdge
        }
    }

    struct PreviewLUTFileIdentity: Equatable {
        let url: URL
        let fileNumber: UInt64?
        let size: UInt64?
        let modificationDate: Date?
    }

    struct PreviewCacheKey: Equatable {
        let sourceRevision: UUID
        let settings: RawSettings
        let referenceKey: ComparisonReferenceKey
        let lut: PreviewLUTFileIdentity?
        let edge: Int
        let quality: PreviewQuality
        let includeHistogram: Bool
    }

    struct CompletedPreview {
        let key: PreviewCacheKey
        var previewImage: UIImage?
        let previewSurface: IOSurfaceFrame?
        var basePreviewImage: UIImage?
        let basePreviewSurface: IOSurfaceFrame?
        var histogram: Sony2FujiProcessor.RGBHistogram?
        var histogramInput: Sony2FujiProcessor.Buffer?
        let baseHistogram: Sony2FujiProcessor.RGBHistogram?
        let nativeImageSize: CGSize?
        let hdrPresentation: HDRPresentation?
        let hdrReference: HDRPresentation?
        let basePreviewGeometry: GeometrySettings
        let basePreviewProcessing: ProcessingIdentity
        let basePreviewLens: LensCorrectionSettings
        let comparisonReferenceKey: ComparisonReferenceKey?
        let rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance?
        let rawSourceSupportsDetail: Bool; let captureSharpeningReport: CaptureSharpeningReport?
        let lensInfo: LensInfo?
        let sourceOrientation: CGImagePropertyOrientation?

        init(
            key: PreviewCacheKey, previewImage: UIImage?, previewSurface: IOSurfaceFrame? = nil,
            basePreviewImage: UIImage?, basePreviewSurface: IOSurfaceFrame? = nil,
            histogram: Sony2FujiProcessor.RGBHistogram?, histogramInput: Sony2FujiProcessor.Buffer?,
            baseHistogram: Sony2FujiProcessor.RGBHistogram?, nativeImageSize: CGSize?,
            hdrPresentation: HDRPresentation?, hdrReference: HDRPresentation?,
            basePreviewGeometry: GeometrySettings, basePreviewProcessing: ProcessingIdentity,
            basePreviewLens: LensCorrectionSettings, comparisonReferenceKey: ComparisonReferenceKey?,
            rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance?, rawSourceSupportsDetail: Bool = false,
            captureSharpeningReport: CaptureSharpeningReport? = nil,
            lensInfo: LensInfo?, sourceOrientation: CGImagePropertyOrientation?
        ) {
            self.key = key; self.previewImage = previewImage; self.previewSurface = previewSurface
            self.basePreviewImage = basePreviewImage; self.basePreviewSurface = basePreviewSurface
            self.histogram = histogram; self.histogramInput = histogramInput; self.baseHistogram = baseHistogram
            self.nativeImageSize = nativeImageSize; self.hdrPresentation = hdrPresentation; self.hdrReference = hdrReference
            self.basePreviewGeometry = basePreviewGeometry; self.basePreviewProcessing = basePreviewProcessing
            self.basePreviewLens = basePreviewLens; self.comparisonReferenceKey = comparisonReferenceKey
            self.rawWhiteBalance = rawWhiteBalance; self.rawSourceSupportsDetail = rawSourceSupportsDetail
            self.captureSharpeningReport = captureSharpeningReport
            self.lensInfo = lensInfo; self.sourceOrientation = sourceOrientation
        }

        var estimatedMemoryBytes: Int {
            var total = 0
            func add(_ bytes: Int) {
                total = bytes > Int.max - total ? Int.max : total + bytes
            }
            if let previewSurface { add(previewSurface.byteCount) }
            else if let cgImage = previewImage?.cgImage { add(cgImage.bytesPerRow * cgImage.height) }
            if let basePreviewSurface { add(basePreviewSurface.byteCount) }
            else if let cgImage = basePreviewImage?.cgImage { add(cgImage.bytesPerRow * cgImage.height) }
            if let hdrPresentation { add(hdrPresentation.image.byteCount) }
            if let hdrReference { add(hdrReference.image.byteCount) }
            return total
        }
    }

    let processor = Sony2FujiProcessor()
    let renderQueue = DispatchQueue(label: "com.rawlab.preview", qos: .userInitiated)
    let renderStateLock = NSLock()
    let referenceQueue = DispatchQueue(label: "com.rawlab.reference-preview", qos: .userInitiated)
    @ObservationIgnored var referenceRenderGeneration = UUID()
    @ObservationIgnored var referenceProcessor: Sony2FujiProcessor?
    @ObservationIgnored var inputProfileStatusEpoch: UInt64 = 0
    var sourceFile: PhotoSourceFile? {
        get { documentState.sourceFile }
        set { documentState.sourceFile = newValue }
    }
    var sourceRevision: UUID {
        get { documentState.sourceRevision }
        set {
            documentState.sourceRevision = newValue
            cancelProcessingMigration()
            processingMigrationReceipt = nil
            pendingResetMigrationClear = nil
            hslSourceRevision &+= 1
            acceptedPreviewRequest = nil
            viewportEngine.sourceDidChange()
            canvasState.previewSurface = nil
            canvasState.basePreviewSurface = nil
            let proc = processor
            renderQueue.async { proc.clearSurfaceCaches() }
            sourceNativeSize = nil
            InspectionSamplerCache.shared.clear()
            InspectionOverlayRenderer.shared.clear()
            clearSharpenMaskPreviewCache(); clearCaptureSharpeningMaskPreviewCache()
            clearLocalMaskOverlayCache()
            clearMasterRecipePreviews()
            clearReferenceView(evictCache: true)
            editSnapshots = []
            quarantinedEditSnapshots = []
            snapshotLoadError = nil
            snapshotActionError = nil
            dngEmbeddedProfiles = []
            importedInputProfiles = []
            inputProfileError = nil
            inputProfileMissing = false
            isImportingInputProfile = false
            inputProfileCatalogRevision = nil
            inputProfileStatusEpoch &+= 1
            closeQuickPresets()
        }
    }
    var sourceKind: ImageSourceKind?
    var sourceIsX3f: Bool {
        sourceKind == .raw && (
            sourceFile?.withReadAccess { $0.pathExtension.lowercased() == "x3f" } == true ||
            sourceDisplayName.map { URL(fileURLWithPath: $0).pathExtension.lowercased() == "x3f" } == true
        )
    }
    @ObservationIgnored var sourceIdentity: PhotoIdentity?
    var importedPhotoRevision: UUID {
        get { documentState.importedPhotoRevision }
        set { documentState.importedPhotoRevision = newValue }
    }
    var sourceDisplayName: String? {
        get { documentState.sourceDisplayName }
        set { documentState.sourceDisplayName = newValue }
    }
    @ObservationIgnored var restoredSettings: RawSettings?
    @ObservationIgnored var pendingSettings: RawSettings?
    @ObservationIgnored var editSaveWork: DispatchWorkItem?
    @ObservationIgnored var settingsSaveRevision = UUID()
    @ObservationIgnored var editRecordMetadata: EditorRecordMetadata?
    @ObservationIgnored var persistedEditorSettings: PersistedEditorSettings?
    @ObservationIgnored var failedDraftSource: EditorEditSource?
    @ObservationIgnored var loadedEditRecord: PhotoEditRecord?
    var processingMigrationReceipt: ProcessingMigrationReceipt<PhotoEditState>? {
        get { documentState.processingMigrationReceipt }
        set { documentState.processingMigrationReceipt = newValue }
    }
    var matchingProcessing: Bool {
        get { documentState.matchingProcessing }
        set { documentState.matchingProcessing = newValue }
    }
    @ObservationIgnored var processingMigrationCancellation: ProcessingMigrationCancellation?
    @ObservationIgnored var processingMigrationAttemptSource: UUID?
    @ObservationIgnored var pendingResetMigrationClear: (source: EditorEditSource, state: PhotoEditState, queued: Bool)?
    static let processingMigrationQueue = DispatchQueue(label: "com.rawlab.processing-migration", qos: .utility)
    let batchSelection = IOSBatchSelection()
    var collectionExportPreparing: Bool {
        get { exportState.collectionExportPreparing }
        set { exportState.collectionExportPreparing = newValue }
    }
    var collectionExportFreezing: Bool {
        get { exportState.collectionExportFreezing }
        set { exportState.collectionExportFreezing = newValue }
    }
    var collectionExportReview: IOSCollectionExportReview? {
        get { exportState.collectionExportReview }
        set { exportState.collectionExportReview = newValue }
    }
    var collectionExportError: String? {
        get { exportState.collectionExportError }
        set { exportState.collectionExportError = newValue }
    }
    @ObservationIgnored var collectionExportGeneration = UUID()
    @ObservationIgnored var makeCollectionJournal: () throws -> BatchJournalStore = BatchJournalStore.appStore
    @ObservationIgnored var adjustmentSession: IOSAdjustmentTransferSession?
    @ObservationIgnored var adjustmentInteraction: IOSAdjustmentInteraction?
    @ObservationIgnored var adjustmentSourceValidator: (() throws -> Void)?
    @ObservationIgnored var hasAdjustmentDraft = false { didSet { if hasAdjustmentDraft && quickPresetState.isPreparing { cancelQuickPreset() } } }
    var adjustmentInteractionRejected: Bool {
        get { toolState.adjustmentInteractionRejected }
        set { toolState.adjustmentInteractionRejected = newValue }
    }
    var adjustmentHistoryRevision: UUID {
        get { toolState.adjustmentHistoryRevision }
        set { toolState.adjustmentHistoryRevision = newValue }
    }
    var adjustmentRestoredSettings: RawSettings? {
        get { toolState.adjustmentRestoredSettings }
        set { toolState.adjustmentRestoredSettings = newValue }
    }
    var adjustmentHistoryResults: [IOSAdjustmentTransferOutcome] {
        get { toolState.adjustmentHistoryResults }
        set { toolState.adjustmentHistoryResults = newValue }
    }
    @ObservationIgnored var adjustmentHistoryRequest: IOSAdjustmentHistoryRequest?
    let adjustmentQueue = DispatchQueue(label: "com.rawlab.adjustment-transfer", qos: .userInitiated)
    var adjustmentPreparing: Bool {
        get { toolState.adjustmentPreparing }
        set { toolState.adjustmentPreparing = newValue }
    }
    @ObservationIgnored var adjustmentPreparationID = UUID()
    @ObservationIgnored var adjustmentClipboardSourceName: String?
    var quickPresetsVisible: Bool {
        get { documentState.quickPresetsVisible }
        set {
            documentState.quickPresetsVisible = newValue
            if !newValue { cancelQuickPreset() }
        }
    }
    var quickPresetState: IOSQuickPresetState {
        get { documentState.quickPresetState }
        set { documentState.quickPresetState = newValue }
    }
    var quickPresetGeneration = UUID()
    var editNoticeID = UUID()
    var basePreviewGeometry = GeometrySettings()
    var basePreviewProcessing = ProcessingIdentity.current
    var sourceOrientation: CGImagePropertyOrientation?
    var draftBuffer: Sony2FujiProcessor.Buffer?
    var draftPreviewBuffer: Sony2FujiProcessor.Buffer?
    var fullRasterROIBuffer: Sony2FujiProcessor.Buffer? {
        get { viewportEngine.fullRasterROIBuffer }
        set { viewportEngine.fullRasterROIBuffer = newValue }
    }
    var latestRenderID = UUID()
    @ObservationIgnored var latestRenderQuality: PreviewQuality = .final
    @ObservationIgnored var memoryWait = MemoryWait()
    @ObservationIgnored var latestRenderSourceRevision: UUID?
    var activeImportRevision: UUID?
    let resultDelivery: (@escaping () -> Void) -> Void
    let exportQueue: DispatchQueue
    let importQueue: DispatchQueue
    let lookImportCoordinator: LookImportCoordinator
    let viewportEngine: ViewportRenderEngine
    var previewWorkItem: DispatchWorkItem?
    var detailDebounceWorkItem: DispatchWorkItem? { viewportEngine.detailDebounceWorkItem }
    var lastDetailRequest: PhotoDetailRequest? { viewportEngine.lastDetailRequest }
    var detailTileCache: [PhotoDetailTileKey: PhotoDetailOverlay] { viewportEngine.tileCache.tiles }
    var detailBackingMaxLongEdge: Int { viewportEngine.detailBackingMaxLongEdge }
    private var memoryWarningObserver: NSObjectProtocol?
    var histogramWorkItem: DispatchWorkItem?
    var lastPreviewRequest: PreviewRequest?
    var onPreviewRequest: ((PreviewRequest, UUID) -> Void)?
    var onViewportResize: ((Bool) -> Void)?
    var completedPreviewCache: [CompletedPreview] {
        get { viewportEngine.completedPreviewCache }
        set { viewportEngine.setCompletedPreviewCache(newValue) }
    }
    var completedPreviewCacheBytes: Int { viewportEngine.completedPreviewCacheBytes }
    var previewLongEdge = 1280
    var requestedPreviewLongEdge = 1280
    var previewResizeWorkItem: DispatchWorkItem?
    var currentPreviewSettings = RawSettings.default {
        didSet {
            if oldValue != currentPreviewSettings { cancelProcessingMigration() }
            if oldValue.isHDREditing != currentPreviewSettings.isHDREditing {
                clearReferenceView(evictCache: true)
                editSnapshots = []
                quarantinedEditSnapshots = []
                snapshotLoadError = nil
                snapshotActionError = nil
            }
        }
    }
    let previewMaxDimension: CGFloat = 1280
    let interactivePreviewMaxDimension: CGFloat = 720
    let histogramDelay: TimeInterval = 0.25
    var lutMap: [String: LUTReference] = [:]
    var didStartLUTLoad = false

    var editPersistence: EditPersistence?
    var openEditPersistence: () throws -> EditPersistence = EditPersistence.appStore
    let presetStore: AdjustmentPresetStore

    init(editPersistence: EditPersistence? = nil,
         presetStore: AdjustmentPresetStore? = nil,
         lookImportCoordinator: LookImportCoordinator = LookImportCoordinator(),
         exportQueue: DispatchQueue = .global(qos: .userInitiated),
         importQueue: DispatchQueue = .global(qos: .userInitiated),
         resultDelivery: @escaping (@escaping () -> Void) -> Void = { DispatchQueue.main.async(execute: $0) }) {
        RawLabNativeBootstrap.registerAll()
        self.presetStore = presetStore ?? AdjustmentPresetStore()
        self.lookImportCoordinator = lookImportCoordinator
        self.resultDelivery = resultDelivery
        self.exportQueue = exportQueue
        self.importQueue = importQueue
        self.viewportEngine = ViewportRenderEngine(
            processor: processor,
            renderQueue: renderQueue,
            renderStateLock: renderStateLock,
            resultDelivery: resultDelivery
        )
        self.viewportEngine.attach(self)
        do {
            let store = try editPersistence ?? openEditPersistence()
            self.editPersistence = store
            if let quarantined = store.consumeQuarantinedError() {
                ErrorDiagnostics.log(quarantined, operation: .editPersistence, stage: "quarantineStore")
            }
            adjustmentSession = IOSAdjustmentTransferSession(store: store)
            recentLooksURL = store.directory.appendingPathComponent("recent-looks.json")
            recentLooks = RecentLooks.load(from: recentLooksURL!)
        }
        catch {
            self.editPersistence = nil
            ErrorDiagnostics.log(error, operation: .editPersistence, stage: "openStore")
            editSaveState = .failed(error.localizedDescription)
        }
        memoryWarningObserver = NotificationCenter.default.addObserver(
            forName: UIApplication.didReceiveMemoryWarningNotification,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            guard let self else { return }
            self.viewportEngine.reclaimMemory(
                releaseRaster: true,
                keepRequest: true,
                preservePrewarmFrameID: self.acceptedPreviewFrameID
            )
            InspectionSamplerCache.shared.clear()
            InspectionOverlayRenderer.shared.clear()
            self.clearSharpenMaskPreviewCache(); self.clearCaptureSharpeningMaskPreviewCache()
            self.clearLocalMaskOverlayCache()
            self.clearMasterRecipePreviews()
            self.clearReferenceView(evictCache: true)
            self.renderQueue.async { [weak self] in
                self?.processor.clearHDRSessionCache()
                self?.processor.clearSurfaceCaches()
            }
        }
    }

    deinit {
        if let memoryWarningObserver {
            NotificationCenter.default.removeObserver(memoryWarningObserver)
        }
        clearSharpenMaskPreviewCache(); clearCaptureSharpeningMaskPreviewCache()
        clearLocalMaskOverlayCache()
        clearMasterRecipePreviews()
    }

    var masterRecipePreviews: [String: UIImage] {
        get { settingsState.masterRecipePreviews }
        set { settingsState.masterRecipePreviews = newValue }
    }
    @ObservationIgnored var masterRecipePreviewCache = MasterRecipePreviewCache<UIImage>()
    @ObservationIgnored var masterRecipePreviewPanelVisible = false
    @ObservationIgnored var masterRecipePreviewDebounce: DispatchWorkItem?
    @ObservationIgnored var masterRecipePreviewRunning = false
    @ObservationIgnored var masterRecipePreviewQueue: [MasterRecipe] = []
    @ObservationIgnored var masterRecipePreviewBatchKey: MasterRecipePreviewKey?
    @ObservationIgnored var masterRecipePreviewBatchGeneration: UInt64 = 0
    @ObservationIgnored var masterRecipePreviewBaseSettings = RawSettings.default

    func clearSharpenMaskPreviewCache() {
        sharpenMaskRequestEpoch &+= 1
        sharpenMaskPreviewActive = false
        sharpenMaskOverlay = nil
        cachedMaskSourceFrameID = nil
        cachedMaskSourceSize = (0, 0)
        cachedMaskSourceData = nil
    }

    func setSharpenMaskPreview(_ active: Bool, settings: RawSettings) {
        if active == sharpenMaskPreviewActive {
            if active {
                updateSharpenMaskPreviewIfNeeded(
                    radius: settings.sharpenV2Settings.radius,
                    masking: settings.sharpenV2Settings.masking
                )
            }
            return
        }
        sharpenMaskPreviewActive = active
        if active {
            updateSharpenMaskPreviewIfNeeded(
                radius: settings.sharpenV2Settings.radius,
                masking: settings.sharpenV2Settings.masking
            )
        } else {
            sharpenMaskRequestEpoch &+= 1
            sharpenMaskOverlay = nil
        }
    }

    func updateSharpenMaskPreviewIfNeeded(radius: Double, masking: Double) {
        guard sharpenMaskPreviewActive, let cgImage = previewImage?.cgImage else {
            sharpenMaskOverlay = nil
            return
        }
        let source = sourceRevision
        let frameID = ObjectIdentifier(cgImage)
        sharpenMaskRequestEpoch &+= 1
        let epoch = sharpenMaskRequestEpoch
        let cached = (cachedMaskSourceFrameID == frameID) ? cachedMaskSourceData : nil
        let cachedSize = cachedMaskSourceSize
        let processor = self.processor
        sharpenMaskQueue.async { [weak self] in
            let prepared: (width: Int, height: Int, data: Data)? = if let cached, cachedSize.width > 0, cachedSize.height > 0 {
                (cachedSize.width, cachedSize.height, cached)
            } else {
                processor.extractRGBA8Preview(from: cgImage)
            }
            guard let prepared,
                  let maskImage = processor.renderSharpenMaskPreview(
                    fromRGBA8: prepared.data,
                    width: prepared.width,
                    height: prepared.height,
                    radius: radius,
                    masking: masking
                  ) else { return }
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == source, self.sharpenMaskRequestEpoch == epoch,
                      self.sharpenMaskPreviewActive else { return }
                self.cachedMaskSourceFrameID = frameID
                self.cachedMaskSourceSize = (prepared.width, prepared.height)
                self.cachedMaskSourceData = prepared.data
                self.sharpenMaskOverlay = maskImage
            }
        }
    }

    func projectFocusPoint(_ info: FocusPointInfo, geometry: GeometrySettings) -> FocusPointProjection? {
        if let sourceFile {
            return sourceFile.withReadAccess { url in
                processor.projectFocusPoint(info, inputURL: url, geometry: geometry)
            }
        }
        return processor.projectFocusPoint(info, inputURL: nil, geometry: geometry)
    }

}
