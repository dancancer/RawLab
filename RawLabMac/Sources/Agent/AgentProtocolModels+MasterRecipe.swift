import Foundation
import RawLabKit

extension AgentV25ParameterMapper {
    /// Exposes read-only v6 recipe overlay metadata so agents see what the active master recipe adds
    /// on top of user base adjustments and do not double-apply exposure/highlights/shadows/tint.
    public static func recipeOverlaySnapshotJSON(from settings: Adjustments) -> JSONValue? {
        guard settings.hasActiveRecipeOverlay, let ov = settings.recipeOverlay else { return nil }
        return .object([
            "id": .string(ov.id),
            "exposure": .number(ov.exposure),
            "highlights": .number(ov.highlights),
            "shadows": .number(ov.shadows),
            "tint": .number(ov.tint),
            "strength": .number(settings.recipeScale),
        ])
    }

    /// 找不到或停用该外观时返回 false：照片保持原样，由调用方告诉代理这一项没有应用。
    internal static func applyLookReference(
        _ val: Any,
        to settings: inout Adjustments,
        filmID: inout String,
        films: [Film],
        heldFilmID: String,
        heldLutID: String?,
        isRaster: Bool = false
    ) -> Bool {
        func clearExistingRecipe() {
            if settings.hasActiveRecipeOverlay {
                settings.clearMasterRecipeV6()
            } else {
                settings.masterRecipeID = nil
                settings.recipeOverlay = nil
            }
        }
        if val is NSNull {
            clearExistingRecipe(); settings.lutID = nil; filmID = ""; return true
        }
        var rawID: String? = nil, rawKind: String? = nil
        if !(val is NSNumber), let s = val as? String {
            rawID = s
        } else if let obj = val as? [String: Any] {
            if let kVal = obj["kind"] {
                guard let kStr = kVal as? String else { return false }
                rawKind = kStr.trimmingCharacters(in: .whitespacesAndNewlines)
            }
            if let idVal = obj["id"] {
                if idVal is NSNull { rawID = "" }
                else if !(idVal is NSNumber), let idStr = idVal as? String { rawID = idStr }
            }
        } else { return false }
        let kind = rawKind?.lowercased(), isNeutral = (kind == "neutral")
        if rawID == nil && !isNeutral { return false }
        let refID = rawID?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if isNeutral || refID.isEmpty {
            clearExistingRecipe(); settings.lutID = nil; filmID = ""; return true
        }
        if kind == nil || kind == "recipe" || kind == "master_recipe" {
            if let recipe = MasterRecipe.recipe(for: refID) {
                guard !recipe.isRetired else { return false }
                guard settings.applyMasterRecipe(recipe, fromOriginal: false, isRaw: !isRaster) else { return false }
                filmID = ""; return true
            }
            if kind != nil { return false }
        }
        guard kind == nil || kind == "managed" || kind == "builtin" || kind == "recipe_lut" else { return false }
        if let matched = films.first(where: { f in
            f.name.caseInsensitiveCompare(refID) == .orderedSame || f.id.caseInsensitiveCompare(refID) == .orderedSame ||
            (f.managedID?.caseInsensitiveCompare(refID) == .orderedSame) || f.browserID.caseInsensitiveCompare(refID) == .orderedSame ||
            f.url.lastPathComponent.caseInsensitiveCompare(refID) == .orderedSame ||
            f.url.deletingPathExtension().lastPathComponent.caseInsensitiveCompare(refID) == .orderedSame
        }) {
            clearExistingRecipe(); settings.lutID = matched.id; filmID = matched.id; return true
        }
        if kind == "recipe_lut" || refID.hasPrefix("recipe-lut:"),
           let indep = Film.independentRecipe(refID.hasPrefix("recipe-lut:") ? refID : "recipe-lut:\(refID)") {
            clearExistingRecipe(); settings.lutID = indep.id; filmID = indep.id; return true
        }
        if !heldFilmID.isEmpty && heldFilmID.caseInsensitiveCompare(refID) == .orderedSame {
            clearExistingRecipe(); settings.lutID = heldLutID ?? heldFilmID; filmID = heldFilmID; return true
        }
        return false
    }
}
