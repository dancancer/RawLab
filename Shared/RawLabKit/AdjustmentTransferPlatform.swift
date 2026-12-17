import Foundation

public enum IOSAdjustmentTransfer {
    public typealias Field = AdjustmentTransferField; public typealias Value = AdjustmentTransferValue; public typealias ResolvedWB = AdjustmentTransfer.ResolvedWB
    public static func previewCapture(scope: AdjustmentTransferScope, snapshot: PhotoEditState, committed: PhotoEditState, context: AdjustmentTransferContext) throws -> AdjustmentTransferPayload {
        try AdjustmentTransfer.previewCapture(scope: scope, snapshot: snapshot, committed: committed, context: context.withIOSCapabilities())
    }
    public static func capture(scope: AdjustmentTransferScope, snapshot: PhotoEditState, context: AdjustmentTransferContext) throws -> AdjustmentTransferPayload {
        try AdjustmentTransfer.capture(scope: scope, snapshot: snapshot, context: context.withIOSCapabilities())
    }
    public static func prepare(payload: AdjustmentTransferPayload, target: PhotoEditState, context: AdjustmentTransferContext) throws -> PhotoEditState {
        try AdjustmentTransfer.prepare(payload: payload, target: target, context: context.withIOSCapabilities())
    }
    public static func validate(_ settings: Adjustments) throws { try AdjustmentTransfer.validate(settings) }
    public static func values(_ settings: Adjustments, context: AdjustmentTransferContext) -> [String: Value] {
        AdjustmentTransfer.values(PhotoEditState(settings: settings), context: context.withIOSCapabilities())
    }
}

public enum MacAdjustmentTransfer {
    public typealias Field = AdjustmentTransferField; public typealias Value = AdjustmentTransferValue; public typealias ResolvedWB = AdjustmentTransfer.ResolvedWB
    public static func previewCapture(scope: AdjustmentTransferScope, snapshot: PhotoEditState, committed: PhotoEditState?, context: AdjustmentTransferContext) throws -> AdjustmentTransferPayload {
        try AdjustmentTransfer.previewCapture(scope: scope, snapshot: snapshot, committed: committed, context: context.withMacCapabilities())
    }
    public static func capture(scope: AdjustmentTransferScope, snapshot: PhotoEditState, context: AdjustmentTransferContext) throws -> AdjustmentTransferPayload {
        try AdjustmentTransfer.capture(scope: scope, snapshot: snapshot, context: context.withMacCapabilities())
    }
    public static func prepare(payload: AdjustmentTransferPayload, target: PhotoEditState, context: AdjustmentTransferContext) throws -> PhotoEditState {
        try AdjustmentTransfer.prepare(payload: payload, target: target, context: context.withMacCapabilities())
    }
    public static func values(_ snapshot: PhotoEditState, isRaw: Bool) -> [String: Value] {
        AdjustmentTransfer.values(snapshot, context: AdjustmentTransferContext(identifier: "", isRaw: isRaw).withMacCapabilities())
    }
    public static func sourceEffective(_ value: Double, field: Field, recipe: AdjustmentRecipeContext?) -> Double { AdjustmentTransfer.sourceEffective(value, field: field, recipe: recipe) }
    public static func assignEffective(_ value: Double, field: Field, to settings: inout Adjustments) throws { try AdjustmentTransfer.assignEffective(value, field: field, to: &settings) }
    public static func renderWB(_ settings: Adjustments) -> ResolvedWB { AdjustmentTransfer.renderWB(settings, context: AdjustmentTransferContext(identifier: "", isRaw: true).withMacCapabilities()) }
    public static func applyResolvedWB(_ desired: ResolvedWB, to settings: inout Adjustments) throws {
        try AdjustmentTransfer.applyResolvedWB(desired, to: &settings, context: AdjustmentTransferContext(identifier: "", isRaw: true).withMacCapabilities())
    }
}

public enum IOSAdjustmentPasteNoticeDisplay {
    public static func showsInSheet(notices: [String], hasPasteResults: Bool) -> Bool { !notices.isEmpty && hasPasteResults }
}
