import RawLabKit
import Foundation
import Observation

extension EditorModel {
    @Observable
    final class ExportState {
        static let includeLocationPreferenceKey = "rawlab.export.includeLocation"
        static let includeSerialNumbersPreferenceKey = "rawlab.export.includeSerialNumbers"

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
        var exportIncludeLocation: Bool {
            didSet { defaults.set(exportIncludeLocation, forKey: Self.includeLocationPreferenceKey) }
        }
        var exportIncludeSerialNumbers: Bool {
            didSet { defaults.set(exportIncludeSerialNumbers, forKey: Self.includeSerialNumbersPreferenceKey) }
        }

        init(defaults: UserDefaults = .standard) {
            self.defaults = defaults
            self.exportIncludeLocation = defaults.bool(forKey: Self.includeLocationPreferenceKey)
            self.exportIncludeSerialNumbers = defaults.bool(forKey: Self.includeSerialNumbersPreferenceKey)
        }
    }
}

extension EditorModel {
    var exporting: Bool {
        get { exportState.exporting }
        set { exportState.exporting = newValue }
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
}
