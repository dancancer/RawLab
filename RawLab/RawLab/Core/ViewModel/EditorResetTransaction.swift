import RawLabKit
import Foundation

struct EditorEditSource: Equatable {
    let file: PhotoSourceFile
    let identity: PhotoIdentity
    let revision: UUID
}

struct EditorDraftSnapshot: Equatable {
    var geometry: GeometrySettings?
    var lens: RawSettings?
    var tool: EditorToolSelection
    var destination: EditorToolSelection? = nil
    var workspace: EditorToolDraft? = nil

    var workspaceTool: IOSEditorWorkspaceTool {
        workspace?.workspaceTool ?? .standard(tool)
    }

    var isActive: Bool { workspace != nil || tool == .geometry || tool == .lens }

    func projecting(on settings: RawSettings) -> RawSettings {
        var result = workspace?.projecting(on: settings) ?? settings
        if let lens { result.lensCorrection = lens.lensCorrection }
        if let geometry { result.setGeometrySettings(geometry) }
        return result
    }

    func isChanged(from settings: RawSettings) -> Bool {
        let projected = projecting(on: settings)
        return projected != settings
    }
}

struct EditorEditSnapshot: Equatable {
    let source: EditorEditSource
    let editRevision: UUID
    let committed: PhotoEditState
    let draft: EditorDraftSnapshot
    let context: EditorAdjustmentContext
    let whiteBalance: Sony2FujiProcessor.RawWhiteBalance?

    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.source == rhs.source && lhs.editRevision == rhs.editRevision &&
        lhs.committed == rhs.committed && lhs.draft == rhs.draft && lhs.whiteBalance == rhs.whiteBalance &&
        lhs.context.isRaw == rhs.context.isRaw &&
        lhs.context.isX3f == rhs.context.isX3f &&
        lhs.context.isCameraRawHDR == rhs.context.isCameraRawHDR &&
        lhs.context.defaultExposureMode == rhs.context.defaultExposureMode &&
        lhs.context.cameraTemperature == rhs.context.cameraTemperature &&
        lhs.context.cameraTint == rhs.context.cameraTint &&
        lhs.context.analogAvailable == rhs.context.analogAvailable &&
        lhs.context.defaultCaptureSharpening == rhs.context.defaultCaptureSharpening &&
        lhs.context.defaultWaveletDenoise == rhs.context.defaultWaveletDenoise
    }
}

struct PreparedEditorReset {
    let scope: EditorAdjustmentScope
    let original: EditorEditSnapshot
    let candidate: PhotoEditState
    let updatesDraft: Bool
    let requiresConfirmation: Bool
}

enum EditorResetBlock: Equatable {
    case sourceNotReady
    case draftConflict
    case adjustment(EditorAdjustmentResetBlock)
}

extension EditorAdjustmentResetBlock {
    var message: String {
        switch self {
        case .invalidInput: return L10n.text("当前照片或调整记录无效，无法安全重置。")
        case .unknownRecipe: return L10n.text("当前配方不可用，无法安全重置外观。")
        case .missingCameraWhiteBalance: return L10n.text("缺少拍摄时白平衡数据，无法保留配方效果。")
        case .unrepresentable: return L10n.text("现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。")
        }
    }
}

extension EditorResetBlock {
    var message: String {
        switch self {
        case .sourceNotReady: return L10n.text("预览尚未就绪，请稍后重试。")
        case .draftConflict: return L10n.text("请先应用或放弃未完成的输入和几何草稿。")
        case .adjustment(let reason): return reason.message
        }
    }
}

enum EditorResetPreparation {
    case unchanged
    case blocked(EditorResetBlock)
    case prepared(PreparedEditorReset)
}

struct PreparedEditorDraft {
    let original: EditorEditSnapshot
    let candidate: PhotoEditState
}

struct EditorRecordMetadata {
    var source: EditorEditSource
    let filmID: String?
    let updatedAt: Date
    let lutID: String?
    let recipeID: String?

    init(source: EditorEditSource, record: PhotoEditState) {
        self.source = source
        filmID = record.filmID
        updatedAt = record.updatedAt
        lutID = record.settings.lutID
        recipeID = record.settings.masterRecipeID
    }

    func state(settings: RawSettings) -> PhotoEditState {
        let sameLook = settings.lutID == lutID && settings.masterRecipeID == recipeID
        return PhotoEditState(settings: settings, updatedAt: updatedAt)
            .replacing(settings: settings, preservingFilmID: sameLook ? filmID : settings.lutID)
    }
}

struct PersistedEditorSettings {
    let source: EditorEditSource
    let settings: RawSettings
}

protocol EditorResetSourceCapabilities {
    var sourceIsX3f: Bool { get }
    var isCameraRawHDR: Bool { get }
}

extension RawEditorViewModel {
    static func neutralComparisonSettings(
        for settings: RawSettings,
        baseline: CaptureSharpeningSettings = .v4LegacyDefault,
        baselineWavelet: WaveletDenoiseSettings = WaveletDenoiseSettings()
    ) -> RawSettings {
        var neutral = RawSettings.default
        neutral.processing = settings.processing
        neutral.captureSharpening = baseline
        neutral.waveletNoiseReduction = baselineWavelet
        neutral.x3fMode = settings.x3fMode
        neutral.inputProfile = settings.inputProfile
        if settings.exposureMode == .preview { neutral.exposureMode = .preview }
        neutral.setGeometrySettings(settings.geometrySettings)
        neutral.lensCorrection = settings.lensCorrection
        return neutral
    }

    var editorEditSource: EditorEditSource? {
        guard let sourceFile, let sourceIdentity, sourceKind != nil, activeImportRevision == nil else { return nil }
        return EditorEditSource(file: sourceFile, identity: sourceIdentity, revision: sourceRevision)
    }

    func retainEditMetadata(_ record: PhotoEditState) {
        guard let source = editorEditSource else { return }
        editRecordMetadata = EditorRecordMetadata(source: source, record: record)
    }

    func currentEditState(settings: RawSettings) -> PhotoEditState {
        guard let metadata = editRecordMetadata, metadata.source == editorEditSource else {
            return PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
        }
        return metadata.state(settings: settings)
    }

    func editSnapshot(settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> EditorEditSnapshot? {
        guard !isBusy, hasImage, let source = editorEditSource else { return nil }
        let caps = (self as Any) as? any EditorResetSourceCapabilities
        let context = EditorAdjustmentContext(isRaw: sourceKind == .raw,
                                             defaultExposureMode: RawSettings.default.exposureMode,
                                             cameraTemperature: rawWhiteBalance?.isCalibrated == true ? rawWhiteBalance?.temperature : nil,
                                             cameraTint: rawWhiteBalance?.isCalibrated == true ? rawWhiteBalance?.tint : nil,
                                             analogAvailable: adjustmentAnalogAvailable,
                                             defaultCaptureSharpening: defaultCaptureSharpening,
                                             isX3f: caps?.sourceIsX3f ?? false,
                                             isCameraRawHDR: caps?.isCameraRawHDR ?? false,
                                             defaultWaveletDenoise: defaultWaveletDenoise)
        return EditorEditSnapshot(source: source, editRevision: revision,
                                  committed: currentEditState(settings: settings), draft: draft,
                                  context: context, whiteBalance: rawWhiteBalance)
    }

    func prepareReset(_ scope: EditorAdjustmentScope, settings: RawSettings, revision: UUID,
                      draft: EditorDraftSnapshot) -> EditorResetPreparation {
        guard let original = editSnapshot(settings: settings, revision: revision, draft: draft) else { return .blocked(.sourceNotReady) }
        let geometryScope: Bool
        switch scope {
        case .tool(.geometry):
            guard draft.tool == .geometry else { return .blocked(.draftConflict) }
            geometryScope = true
        case .tool(.lens):
            guard draft.tool == .lens else { return .blocked(.draftConflict) }
            geometryScope = true
        default: geometryScope = false
        }
        if draft.isActive {
            guard !draft.workspaceTool.isLocalWorkspace else { return .blocked(.draftConflict) }
            let belongs: Bool
            switch scope {
            case .tool(let tool): belongs = tool == draft.tool
            case .hslChannel, .allHSL: belongs = draft.tool == .adjustment(.hsl)
            case .gradingZone, .gradingGlobal, .allGrading: belongs = draft.tool == .adjustment(.colorGrading)
            case .group(.geometry): belongs = draft.tool == .geometry || draft.tool == .lens
            default: belongs = false
            }
            guard belongs else { return .blocked(.draftConflict) }
        } else if geometryScope { return .blocked(.draftConflict) }
        let snapshot = draft.isActive
            ? original.committed.replacing(settings: draft.projecting(on: settings), preservingFilmID: original.committed.filmID)
            : original.committed
        switch EditorAdjustmentRules.prepareReset(scope, snapshot: snapshot, context: original.context) {
        case .unchanged: return .unchanged
        case .blocked(let reason): return .blocked(.adjustment(reason))
        case .candidate(let candidate, let confirmation):
            return .prepared(PreparedEditorReset(scope: scope, original: original, candidate: candidate,
                                                 updatesDraft: draft.isActive, requiresConfirmation: confirmation))
        }
    }

    func commitReset(_ prepared: PreparedEditorReset, settings: RawSettings, revision: UUID,
                     draft: EditorDraftSnapshot) -> PhotoEditState? {
        guard prepared.original == editSnapshot(settings: settings, revision: revision, draft: draft) else { return nil }
        if !prepared.updatesDraft {
            retainEditMetadata(prepared.candidate)
            pendingResetMigrationClear = prepared.scope == .all ? (prepared.original.source, prepared.candidate, false) : nil
        }
        return prepared.candidate
    }

    func prepareDraft(settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PreparedEditorDraft? {
        guard draft.isActive, draft.isChanged(from: settings),
              let original = editSnapshot(settings: settings, revision: revision, draft: draft) else { return nil }
        let candidate = draft.projecting(on: settings)
        let changedLook = candidate.lutID != settings.lutID || candidate.masterRecipeID != settings.masterRecipeID
        return PreparedEditorDraft(original: original,
            candidate: original.committed.replacing(settings: candidate,
                                                     preservingFilmID: changedLook ? candidate.lutID : original.committed.filmID))
    }

    func saveDraft(_ prepared: PreparedEditorDraft, settings: RawSettings, revision: UUID,
                   draft: EditorDraftSnapshot) -> Bool {
        guard prepared.original == editSnapshot(settings: settings, revision: revision, draft: draft) else { return false }
        let source = prepared.original.source
        cancelQueuedSettingsSave()
        guard persistEditCandidate(prepared.candidate, source: source) else {
            failedDraftSource = source
            return false
        }
        failedDraftSource = nil
        pendingResetMigrationClear = nil
        persistedEditorSettings = PersistedEditorSettings(source: source, settings: prepared.candidate.settings)
        return true
    }

    func consumePersistedEditorSettings(_ settings: RawSettings) -> Bool {
        let saved = persistedEditorSettings
        persistedEditorSettings = nil
        return saved?.source == editorEditSource && saved?.settings == settings
    }

    var hasFailedDraftSave: Bool { failedDraftSource != nil && failedDraftSource == editorEditSource }

    func discardDraftSaveFailure(settings: RawSettings) {
        guard hasFailedDraftSave else { return }
        failedDraftSource = nil
        editSaveState = .idle
        if pendingSettings != nil { queueSettingsSave(settings) }
    }
}
