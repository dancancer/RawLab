import RawLabKit
import Foundation
import Observation

extension EditorModel {
    @Observable
    final class ExportState {
        static let includeLocationPreferenceKey = "rawlab.export.includeLocation"
        static let includeSerialNumbersPreferenceKey = "rawlab.export.includeSerialNumbers"
        static let jpegQualityPreferenceKey = "rawlab.export.jpegQuality"

        struct SizeEstimateCacheKey: Hashable {
            let fileURL: URL
            let sourceRevision: UUID
            let editRevision: UUID
            let format: ExportFormat
            let longEdge: Int?
            let jpegQuality: Int
            let colorSpace: ExportColorSpace
            let isHDREditing: Bool
            let nativeWidth: Int
            let nativeHeight: Int
        }

        private let defaults: UserDefaults
        var exporting = false
        var batch: BatchExportModel?
        var batchSelection = BatchSelectionSession<String>()
        var batchSelectionPhotos: [String: MacCollectionPhoto] = [:]
        var collectionExportPreparing = false
        var collectionExportReview: MacCollectionExportReview?
        var collectionExportError: String?
        var collectionError: String?
        var exportLongEdge: Int?
        var exportOutputSharpening: OutputSharpening = .off
        var exportTiffCompression: TiffCompression = .deflate
        var exportColorSpace: ExportColorSpace = .sRGB
        var exportJpegQuality: Int {
            didSet {
                let clamped = ExportJPEGQuality.clamped(exportJpegQuality)
                if clamped != exportJpegQuality {
                    exportJpegQuality = clamped
                    return
                }
                defaults.set(clamped, forKey: Self.jpegQualityPreferenceKey)
            }
        }
        var exportSizeEstimateState: JpegSizeEstimateState = .idle
        @ObservationIgnored var exportSizeEstimateGeneration = UUID()
        @ObservationIgnored var exportSizeEstimateTask: DispatchWorkItem?
        @ObservationIgnored var exportSizeEstimateCache: [SizeEstimateCacheKey: JpegSizeEstimate] = [:]
        var exportIncludeLocation: Bool {
            didSet { defaults.set(exportIncludeLocation, forKey: Self.includeLocationPreferenceKey) }
        }
        var exportIncludeSerialNumbers: Bool {
            didSet { defaults.set(exportIncludeSerialNumbers, forKey: Self.includeSerialNumbersPreferenceKey) }
        }

        init(defaults: UserDefaults = .standard) {
            self.defaults = defaults
            let storedQuality = defaults.object(forKey: Self.jpegQualityPreferenceKey) as? Int
            self.exportJpegQuality = ExportJPEGQuality.normalized(storedQuality)
            self.exportIncludeLocation = defaults.bool(forKey: Self.includeLocationPreferenceKey)
            self.exportIncludeSerialNumbers = defaults.bool(forKey: Self.includeSerialNumbersPreferenceKey)
        }
    }
}

extension EditorModel {
    var exporting: Bool {
        get { exportState.exporting }
        set {
            guard exportState.exporting != newValue else { return }
            exportState.exporting = newValue
            editStore?.setPhotoIdentityBackfillPaused(newValue)
            if newValue {
                pauseLookPreviews()
            } else {
                pumpNextLookPreview()
            }
        }
    }
    var batch: BatchExportModel? {
        get { exportState.batch }
        set { exportState.batch = newValue }
    }
    var batchSelection: BatchSelectionSession<String> {
        get { exportState.batchSelection }
        set { exportState.batchSelection = newValue }
    }
    var batchSelectionPhotos: [String: MacCollectionPhoto] {
        get { exportState.batchSelectionPhotos }
        set { exportState.batchSelectionPhotos = newValue }
    }
    var collectionExportPreparing: Bool {
        get { exportState.collectionExportPreparing }
        set { exportState.collectionExportPreparing = newValue }
    }
    var collectionExportReview: MacCollectionExportReview? {
        get { exportState.collectionExportReview }
        set { exportState.collectionExportReview = newValue }
    }
    var collectionExportError: String? {
        get { exportState.collectionExportError }
        set { exportState.collectionExportError = newValue }
    }
    var collectionError: String? {
        get { exportState.collectionError }
        set { exportState.collectionError = newValue }
    }
    var exportLongEdge: Int? {
        get { exportState.exportLongEdge }
        set { exportState.exportLongEdge = newValue }
    }
    var exportOutputSharpening: OutputSharpening {
        get { exportState.exportOutputSharpening }
        set { exportState.exportOutputSharpening = newValue }
    }
    var exportTiffCompression: TiffCompression {
        get { exportState.exportTiffCompression }
        set { exportState.exportTiffCompression = newValue }
    }
    var exportColorSpace: ExportColorSpace {
        get { exportState.exportColorSpace }
        set { exportState.exportColorSpace = newValue }
    }
    var exportIncludeLocation: Bool {
        get { exportState.exportIncludeLocation }
        set { exportState.exportIncludeLocation = newValue }
    }
    var exportIncludeSerialNumbers: Bool {
        get { exportState.exportIncludeSerialNumbers }
        set { exportState.exportIncludeSerialNumbers = newValue }
    }
    var exportJpegQuality: Int {
        get { exportState.exportJpegQuality }
        set { exportState.exportJpegQuality = newValue }
    }
    var exportSizeEstimateState: JpegSizeEstimateState {
        get { exportState.exportSizeEstimateState }
        set { exportState.exportSizeEstimateState = newValue }
    }

    func clearExportSizeEstimate() {
        exportState.exportSizeEstimateTask?.cancel()
        exportState.exportSizeEstimateTask = nil
        exportState.exportSizeEstimateGeneration = UUID()
        exportState.exportSizeEstimateState = .idle
        exportState.exportSizeEstimateCache.removeAll()
    }

    func scheduleExportSizeEstimate(format: ExportFormat) {
        exportState.exportSizeEstimateTask?.cancel()
        exportState.exportSizeEstimateTask = nil
        let generation = UUID()
        exportState.exportSizeEstimateGeneration = generation

        guard format.supportsJpegSizeEstimation, let file else {
            exportState.exportSizeEstimateState = .idle
            return
        }

        let quality = ExportJPEGQuality.clamped(exportJpegQuality)
        let longEdge = exportLongEdge
        let isHDREditing = settings.isHDREditing
        let colorSpace: ExportColorSpace = (!isHDREditing && format.supportsExportColorSpace) ? exportColorSpace : .sRGB
        let nativeWidth = result?.nativeWidth ?? result?.pixelWidth ?? sourceNativeSize.map { Int($0.width) }
        let nativeHeight = result?.nativeHeight ?? result?.pixelHeight ?? sourceNativeSize.map { Int($0.height) }
        let currentSourceRevision = sourceRevision
        let currentEditRevision = editRevision

        if let nativeWidth, let nativeHeight, nativeWidth > 0, nativeHeight > 0 {
            let key = ExportState.SizeEstimateCacheKey(
                fileURL: file,
                sourceRevision: currentSourceRevision,
                editRevision: currentEditRevision,
                format: format,
                longEdge: longEdge,
                jpegQuality: quality,
                colorSpace: colorSpace,
                isHDREditing: isHDREditing,
                nativeWidth: nativeWidth,
                nativeHeight: nativeHeight
            )
            if let cached = exportState.exportSizeEstimateCache[key] {
                exportState.exportSizeEstimateState = .ready(cached)
                return
            }
        }

        exportState.exportSizeEstimateState = .estimating
        let previewSurface = result?.gpuSurface
        let previewImage = result?.image
        let currentSettings = settings
        let isHDR = format == .hdrJPEG

        let work = DispatchWorkItem { [weak self] in
            let resolvedSize: (width: Int, height: Int)? = {
                if let nativeWidth, let nativeHeight, nativeWidth > 0, nativeHeight > 0 {
                    return (nativeWidth, nativeHeight)
                }
                return RenderEngine.probeExportNativeSize(for: file, settings: currentSettings)
            }()
            let estimate: JpegSizeEstimate? = resolvedSize.flatMap { size in
                JpegSizeEstimatorNative.estimate(
                    nativeWidth: size.width,
                    nativeHeight: size.height,
                    longEdge: longEdge,
                    jpegQuality: quality,
                    colorSpace: colorSpace,
                    isHDR: isHDR,
                    previewSurface: previewSurface,
                    previewImage: previewImage
                )
            }
            DispatchQueue.main.async {
                guard let self, self.exportState.exportSizeEstimateGeneration == generation else { return }
                if let estimate, let size = resolvedSize {
                    let key = ExportState.SizeEstimateCacheKey(
                        fileURL: file,
                        sourceRevision: currentSourceRevision,
                        editRevision: currentEditRevision,
                        format: format,
                        longEdge: longEdge,
                        jpegQuality: quality,
                        colorSpace: colorSpace,
                        isHDREditing: isHDREditing,
                        nativeWidth: size.width,
                        nativeHeight: size.height
                    )
                    if self.exportState.exportSizeEstimateCache.count >= 32 {
                        self.exportState.exportSizeEstimateCache.removeAll()
                    }
                    self.exportState.exportSizeEstimateCache[key] = estimate
                    self.exportState.exportSizeEstimateState = .ready(estimate)
                } else {
                    self.exportState.exportSizeEstimateState = .unavailable
                }
            }
        }
        exportState.exportSizeEstimateTask = work
        DispatchQueue.global(qos: .userInitiated).asyncAfter(deadline: .now() + .milliseconds(80), execute: work)
    }
}
