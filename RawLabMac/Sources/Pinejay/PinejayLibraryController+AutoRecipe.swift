import Foundation
import RawLabKit

/// 松鸦自动修过、用户还没动过的照片，问一句要不要接着修。
struct PinejayAutoRecipePrompt: Equatable, Sendable {
    let libraryID: String
    let fingerprint: String
    let epoch: String
    let recipeJSON: String
}

extension PinejayLibraryController {

    // MARK: - 接着松鸦的自动修图往下修

    /// 打开照片时调用：只记下可以接着修，不碰编辑。
    func offerAutoRecipe(
        _ response: PinejayFileEditResponse,
        libraryID: String,
        fingerprint: String,
        cacheURL: URL,
        in model: EditorModel
    ) {
        guard let recipeJSON = response.autoRecipeJSON, response.version == 0,
              !declinedAutoRecipes.contains("\(libraryID)|\(fingerprint)"),
              let record = try? model.editStore?.readState(for: cacheURL), !Self.countsAsEdit(record) else { return }
        autoRecipePrompt = PinejayAutoRecipePrompt(
            libraryID: libraryID, fingerprint: fingerprint, epoch: response.epoch, recipeJSON: recipeJSON
        )
    }

    /// 套用自动修图的参数，算一次可以撤销的修改，之后按普通编辑同步。
    func acceptAutoRecipe(in model: EditorModel) {
        guard let prompt = autoRecipePrompt, let active = model.activeRemotePhoto,
              active.libraryID == prompt.libraryID, active.fingerprint == prompt.fingerprint,
              !model.isEditingLocked, !model.exporting, !model.importing, !model.aiState.isRunning, model.geometryDraft == nil,
              ParameterValueField.resolvePendingInputs(), model.saveEdits(), let url = model.file,
              let record = try? model.editStore?.readState(for: url) else { return }
        autoRecipePrompt = nil
        // 刚才那下存进去了用户自己的修改，以用户的为准
        guard !Self.countsAsEdit(record) else { return }
        guard let recipe = PinejayAutoRecipe(json: prompt.recipeJSON, base: model.settings, canUseAI: model.canStartAI) else {
            noticeBanner = PinejaySyncNoticeBanner(
                fingerprint: prompt.fingerprint, kind: .autoRecipe,
                message: L10n.text("这份自动修图里有这个版本的 RawLab 不支持的内容，没法接着修，照片保持原样。")
            )
            return
        }
        if let unknown = recipe.unknownSlicesJSON {
            // 先记到基线上，接下来这次编辑进队列时会把它原样带给松鸦
            syncStore.recordAppliedBase(
                libraryID: prompt.libraryID, fingerprint: prompt.fingerprint, version: 0, epoch: prompt.epoch,
                stateJSON: nil, unknownSlicesJSON: unknown
            )
            noticeBanner = PinejaySyncNoticeBanner(
                fingerprint: prompt.fingerprint, kind: .autoRecipe,
                message: L10n.text("自动修图里有几项这个版本的 RawLab 认不出，画面可能和松鸦里不完全一样。这几项已经原样保留。")
            )
        }
        model.settings = recipe.settings
        _ = model.saveEdits()
    }

    /// 从原图开始：什么都不改，这次运行里不再问。
    func declineAutoRecipe() {
        guard let prompt = autoRecipePrompt else { return }
        declinedAutoRecipes.insert("\(prompt.libraryID)|\(prompt.fingerprint)")
        autoRecipePrompt = nil
    }
}
