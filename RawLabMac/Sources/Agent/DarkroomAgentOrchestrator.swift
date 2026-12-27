import Foundation
import RawLabKit

public struct AgentRegionAnchor: Equatable, Codable, Sendable {
    public var id: String
    public var x: Double
    public var y: Double
    public var r: UInt8
    public var g: UInt8
    public var b: UInt8
    public var luma: Double
    public var hueDeg: Double
    public var satPct: Double
    public var kind: String

    public init(
        id: String,
        x: Double,
        y: Double,
        r: UInt8,
        g: UInt8,
        b: UInt8,
        luma: Double,
        hueDeg: Double,
        satPct: Double,
        kind: String = "sample"
    ) {
        self.id = id
        self.x = x.isFinite ? min(1.0, max(0.0, x)) : x
        self.y = y.isFinite ? min(1.0, max(0.0, y)) : y
        self.r = r
        self.g = g
        self.b = b
        self.luma = luma
        self.hueDeg = hueDeg
        self.satPct = satPct
        self.kind = kind
    }

    public func toJSONObject() -> [String: JSONValue] {
        [
            "id": .string(id),
            "x": .number(x),
            "y": .number(y),
            "kind": .string(kind),
            "rgb": .array([.number(Double(r)), .number(Double(g)), .number(Double(b))]),
            "luma": .number(luma),
            "hue_deg": .number(hueDeg),
            "sat_pct": .number(satPct),
        ]
    }
}

public struct DarkroomStepTrace: Equatable, Sendable {
    public enum Phase: String, Equatable, Sendable {
        case reasoning
        case convergence
    }

    public let stepIndex: Int
    public let phase: String
    public let summary: String
    public let reasoning: String
    public let proposedChanges: [String: JSONValue]
    public let scopesAfter: AgentScopesMetrics
}

public struct DarkroomAgentRunResult: Equatable, Sendable {
    public var proposedChanges: [String: JSONValue]
    public var finalUIState: [String: JSONValue]
    public var clampedFields: [String]
    public var finalScopes: AgentScopesMetrics
    public var steps: [DarkroomStepTrace]
    public var convergenceTriggered: Bool
    public var jumpCheck: AgentJumpCheckResult
    public var requiresJumpConfirmation: Bool
    public var zeroWrite: Bool
    public var previewJPEGBase64: String?

    public init(
        proposedChanges: [String: JSONValue],
        finalUIState: [String: JSONValue] = [:],
        clampedFields: [String] = [],
        finalScopes: AgentScopesMetrics,
        steps: [DarkroomStepTrace],
        convergenceTriggered: Bool,
        jumpCheck: AgentJumpCheckResult,
        requiresJumpConfirmation: Bool,
        zeroWrite: Bool = true,
        previewJPEGBase64: String? = nil
    ) {
        self.proposedChanges = proposedChanges
        self.finalUIState = finalUIState
        self.clampedFields = clampedFields
        self.finalScopes = finalScopes
        self.steps = steps
        self.convergenceTriggered = convergenceTriggered
        self.jumpCheck = jumpCheck
        self.requiresJumpConfirmation = requiresJumpConfirmation
        self.zeroWrite = zeroWrite
        self.previewJPEGBase64 = previewJPEGBase64
    }
}

public struct DarkroomEnvironmentAdapter: Sendable {
    public let isHDREditing: @Sendable () async -> Bool
    public let currentSettings: @Sendable () async -> Adjustments
    public let currentStateUI: @Sendable () async -> [String: JSONValue]
    public let currentScopes: @Sendable () async throws -> AgentScopesMetrics
    public let renderZeroWritePreview: @Sendable (_ changes: [String: JSONValue]) async throws -> (scopes: AgentScopesMetrics, jpegBase64: String?)
    public let onStepProgress: @Sendable (_ step: AgentStepRecord) -> Void
    public let isCancelled: @Sendable () -> Bool
    public let isKnownLook: (@Sendable (_ look: JSONValue) -> Bool)?

    public init(
        isHDREditing: @escaping @Sendable () async -> Bool,
        currentSettings: @escaping @Sendable () async -> Adjustments,
        currentStateUI: @escaping @Sendable () async -> [String: JSONValue],
        currentScopes: @escaping @Sendable () async throws -> AgentScopesMetrics,
        renderZeroWritePreview: @escaping @Sendable (_ changes: [String: JSONValue]) async throws -> (scopes: AgentScopesMetrics, jpegBase64: String?),
        onStepProgress: @escaping @Sendable (_ step: AgentStepRecord) -> Void = { _ in },
        isCancelled: @escaping @Sendable () -> Bool = { false },
        isKnownLook: (@Sendable (_ look: JSONValue) -> Bool)? = nil
    ) {
        self.isHDREditing = isHDREditing
        self.currentSettings = currentSettings
        self.currentStateUI = currentStateUI
        self.currentScopes = currentScopes
        self.renderZeroWritePreview = renderZeroWritePreview
        self.onStepProgress = onStepProgress
        self.isCancelled = isCancelled
        self.isKnownLook = isKnownLook
    }
}

public final class DarkroomAgentOrchestrator: @unchecked Sendable {
    public static let maxReasoningSteps = AgentPolicy.nominalMaxPlanSteps
    public static let maxConvergenceSteps = AgentPolicy.maxAutoConvergenceSteps
    public static let highlightClipThresholdPct = AgentPolicy.highlightClipThresholdPct
    public static let oversatThresholdPct = AgentPolicy.oversatThresholdPct

    public static let systemPrompt = """
    You are RawLab's Darkroom Assistant (#784). Propose non-destructive photo adjustments in UI units matching v25 AdjustmentFieldSpec.
    Follow B -> S -> H order: Brightness/Exposure/Tones -> Saturation/Color Balance/Skin -> Hue/Local Contrast/HSL.
    Respond strictly as JSON: {"step_summary": str, "reasoning": str, "changes": {field_id: value}, "done": bool}.
    Keep highlight_clip_pct <= \(highlightClipThresholdPct), oversat_pct <= \(oversatThresholdPct), and skin_anchor.in_target_window == true when skin is detected.
    Never emit NaN, Infinity, or out-of-range values. Max \(maxReasoningSteps) reasoning steps.
    """

    private let vlmClient: AgentVlmClientProtocol
    private let maxReasoningSteps: Int

    public init(vlmClient: AgentVlmClientProtocol, maxReasoningSteps: Int = DarkroomAgentOrchestrator.maxReasoningSteps) {
        self.vlmClient = vlmClient
        self.maxReasoningSteps = max(1, min(Self.maxReasoningSteps, maxReasoningSteps))
    }

    public static func convergenceIssues(for scopes: AgentScopesMetrics) -> [String] {
        var issues: [String] = []
        if scopes.highlightClipPct > highlightClipThresholdPct {
            issues.append(String(format: "highlight_clip_pct=%.2f%% > %.1f%%", scopes.highlightClipPct, highlightClipThresholdPct))
        }
        if scopes.oversatPct > oversatThresholdPct {
            issues.append(String(format: "oversat_pct=%.2f%% > %.1f%%", scopes.oversatPct, oversatThresholdPct))
        }
        if scopes.skinAnchor.detected && !scopes.skinAnchor.inTargetWindow {
            issues.append(String(format: "skin_anchor out of target window (luma=%.2f, hue=%.1f°)", scopes.skinAnchor.luma, scopes.skinAnchor.hueDeg ?? 0))
        }
        return issues
    }

    public static func needsAutoConvergence(_ scopes: AgentScopesMetrics) -> Bool {
        !convergenceIssues(for: scopes).isEmpty
    }

    public static func packTelemetryJSON(
        userPrompt: String,
        stepIndex: Int,
        phase: DarkroomStepTrace.Phase,
        scopes: AgentScopesMetrics,
        anchors: [AgentRegionAnchor],
        currentParameters: [String: JSONValue],
        convergenceIssues: [String] = [],
        skillProfile: DarkroomSkillProfile = .auto
    ) -> String {
        let clampedAnchors = Array(anchors.prefix(InspectionAnchor.maxCount))
        let effectiveSkill = DarkroomSkillGuide.inferEffectiveProfile(requested: skillProfile, intent: userPrompt, anchors: clampedAnchors)
        let scopeHints = DarkroomSkillGuide.scopeHints(from: scopes)
        var obj: [String: JSONValue] = [
            "user_prompt": .string(userPrompt),
            "skill_profile": .string(effectiveSkill.rawValue),
            "step": .number(Double(stepIndex)),
            "phase": .string(phase.rawValue),
            "units": .string("ui"),
            "scopes": .object(scopes.toJSONObject()),
            "region_anchors": .array(clampedAnchors.map { .object($0.toJSONObject()) }),
            "current_parameters": .object(currentParameters.mapValues(AgentV25AdvancedMapper.withoutRasterData)),
            "constraints": .object([
                "max_reasoning_steps": .number(Double(maxReasoningSteps)),
                "max_convergence_steps": .number(Double(maxConvergenceSteps)),
                "highlight_clip_threshold_pct": .number(highlightClipThresholdPct),
                "oversat_threshold_pct": .number(oversatThresholdPct),
                "max_anchors": .number(Double(InspectionAnchor.maxCount)),
            ]),
        ]
        if !scopeHints.isEmpty {
            obj["scope_hints"] = .array(scopeHints.map(JSONValue.string))
        }
        if !convergenceIssues.isEmpty {
            obj["convergence_issues"] = .array(convergenceIssues.map(JSONValue.string))
        }
        let foundation = obj.mapValues(\.foundationObject)
        guard let data = try? JSONSerialization.data(withJSONObject: foundation, options: [.sortedKeys]) else {
            return "{}"
        }
        return String(decoding: data, as: UTF8.self)
    }

    public func run(
        userPrompt: String,
        anchors: [AgentRegionAnchor],
        adapter: DarkroomEnvironmentAdapter,
        initialPreviewJPEGBase64: String? = nil,
        confirmLargeJump: Bool = false,
        skillProfile: DarkroomSkillProfile = .auto,
        customSkillMarkdown: String? = nil
    ) async throws -> DarkroomAgentRunResult {
        try checkCancellation(adapter)
        let isHDR = await adapter.isHDREditing()
        let baseSettings = await adapter.currentSettings()
        let currentState = await adapter.currentStateUI()
        let initialParams = (currentState["state_ui"]?.objectValue) ?? (currentState["parameters"]?.objectValue) ?? [:]
        var currentParams = initialParams
        var scopes = try await adapter.currentScopes()
        var previewB64 = initialPreviewJPEGBase64
        var touchedKeys = Set<String>(), allClampedFields = Set<String>()
        var effectiveConfirmJump = confirmLargeJump
        var traces: [DarkroomStepTrace] = []
        var stepNumber = 0
        let planPrompt = DarkroomSkillGuide.buildSystemPrompt(
            requestedProfile: skillProfile,
            intent: userPrompt,
            anchors: anchors,
            customSkillMarkdown: customSkillMarkdown
        )
        let convPrompt = DarkroomSkillGuide.buildSystemPrompt(
            requestedProfile: skillProfile,
            intent: userPrompt,
            anchors: anchors,
            customSkillMarkdown: customSkillMarkdown,
            isConvergence: true
        )

        // HDR 下 localMaskSettings 是空的，差异必须和起点取同一份，否则没改过的 SDR 蒙版会被当成新增。
        let baseMasks = baseSettings.localMasks ?? .init()
        var workingMasks = baseMasks
        for idx in 1...maxReasoningSteps {
            try checkCancellation(adapter)
            stepNumber = idx
            adapter.onStepProgress(AgentStepRecord(
                stepIndex: idx,
                title: "Analyze & plan step \(idx)",
                detail: "Reasoning from scopes & anchors",
                status: .running
            ))

            let telemetry = Self.packTelemetryJSON(
                userPrompt: userPrompt,
                stepIndex: idx,
                phase: .reasoning,
                scopes: scopes,
                anchors: anchors,
                currentParameters: currentParams,
                skillProfile: skillProfile
            )
            let response = try await vlmClient.planNextStep(
                input: AgentVlmTurnInput(
                    systemPrompt: planPrompt,
                    telemetryJSON: telemetry,
                    previewJPEGBase64: previewB64
                )
            )
            try checkCancellation(adapter)
            if response.confirmLargeJump { effectiveConfirmJump = true }
            let (report, nextMasks, refusal) = Self.sanitize(response, currentParams: currentParams, stored: workingMasks, isHDR: isHDR, isKnownLook: adapter.isKnownLook)
            workingMasks = nextMasks
            allClampedFields.formUnion(report.clampedOrScrubbedFields)
            if refusal != nil { allClampedFields.insert("local.masks") }
            currentParams = report.nextUIState
            if !isHDR, let maskJSON = AgentV25ParameterMapper.localMasksJSON(workingMasks) {
                currentParams["local.masks"] = workingMasks.isEmpty ? nil : AgentV25AdvancedMapper.withoutRasterData(maskJSON)
            }
            touchedKeys.formUnion(report.sanitizedChanges.keys)
            var netDiff = Self.computeNetDiff(touchedKeys: touchedKeys, initialParams: initialParams, currentParams: currentParams)
            netDiff["local.masks"] = AgentV25AdvancedMapper.diffMaskEditList(from: baseMasks, to: workingMasks)
            let previewResult = try await adapter.renderZeroWritePreview(netDiff)
            scopes = previewResult.scopes
            if let nextB64 = previewResult.jpegBase64 {
                previewB64 = nextB64
            }

            traces.append(DarkroomStepTrace(
                stepIndex: idx,
                phase: DarkroomStepTrace.Phase.reasoning.rawValue,
                summary: response.stepSummary,
                reasoning: response.reasoning,
                proposedChanges: report.sanitizedChanges,
                scopesAfter: scopes
            ))
            adapter.onStepProgress(AgentStepRecord(
                stepIndex: idx,
                title: response.stepSummary.isEmpty ? "Step \(idx)" : response.stepSummary,
                detail: refusal ?? response.reasoning,
                status: refusal == nil ? .completed : .failed
            ))

            if response.done {
                break
            }
        }

        var convergenceTriggered = false
        let issues = Self.convergenceIssues(for: scopes)
        if !issues.isEmpty {
            try checkCancellation(adapter)
            convergenceTriggered = true
            let convStep = stepNumber + 1
            adapter.onStepProgress(AgentStepRecord(
                stepIndex: convStep,
                title: "Auto-convergence pass",
                detail: issues.joined(separator: "; "),
                status: .running
            ))

            let telemetry = Self.packTelemetryJSON(userPrompt: userPrompt, stepIndex: convStep, phase: .convergence, scopes: scopes, anchors: anchors, currentParameters: currentParams, convergenceIssues: issues, skillProfile: skillProfile)
            let response = try await vlmClient.planNextStep(input: AgentVlmTurnInput(systemPrompt: convPrompt, telemetryJSON: telemetry, previewJPEGBase64: previewB64))
            try checkCancellation(adapter)
            if response.confirmLargeJump { effectiveConfirmJump = true }
            let (report, nextMasks, refusal) = Self.sanitize(response, currentParams: currentParams, stored: workingMasks, isHDR: isHDR, isKnownLook: adapter.isKnownLook)
            workingMasks = nextMasks
            allClampedFields.formUnion(report.clampedOrScrubbedFields)
            if refusal != nil { allClampedFields.insert("local.masks") }
            currentParams = report.nextUIState
            if !isHDR, let maskJSON = AgentV25ParameterMapper.localMasksJSON(workingMasks) {
                currentParams["local.masks"] = workingMasks.isEmpty ? nil : AgentV25AdvancedMapper.withoutRasterData(maskJSON)
            }
            touchedKeys.formUnion(report.sanitizedChanges.keys)
            var netDiff = Self.computeNetDiff(touchedKeys: touchedKeys, initialParams: initialParams, currentParams: currentParams)
            netDiff["local.masks"] = AgentV25AdvancedMapper.diffMaskEditList(from: baseMasks, to: workingMasks)
            let previewResult = try await adapter.renderZeroWritePreview(netDiff)
            scopes = previewResult.scopes
            if let nextB64 = previewResult.jpegBase64 {
                previewB64 = nextB64
            }

            traces.append(DarkroomStepTrace(
                stepIndex: convStep,
                phase: DarkroomStepTrace.Phase.convergence.rawValue,
                summary: response.stepSummary,
                reasoning: response.reasoning,
                proposedChanges: report.sanitizedChanges,
                scopesAfter: scopes
            ))
            adapter.onStepProgress(AgentStepRecord(
                stepIndex: convStep,
                title: response.stepSummary.isEmpty ? "Auto-convergence" : response.stepSummary,
                detail: refusal ?? response.reasoning,
                status: refusal == nil ? .completed : .failed
            ))
        }

        var finalDiff = Self.computeNetDiff(touchedKeys: touchedKeys, initialParams: initialParams, currentParams: currentParams)
        finalDiff["local.masks"] = AgentV25AdvancedMapper.diffMaskEditList(from: baseMasks, to: workingMasks)
        let jumpCheck = AgentV25ParameterMapper.checkLargeJump(
            changes: finalDiff,
            mode: "diff",
            currentSettings: baseSettings
        )
        return DarkroomAgentRunResult(
            proposedChanges: finalDiff,
            finalUIState: currentParams,
            clampedFields: allClampedFields.sorted(),
            finalScopes: scopes,
            steps: traces,
            convergenceTriggered: convergenceTriggered,
            jumpCheck: jumpCheck,
            requiresJumpConfirmation: jumpCheck.requiresConfirmation && !effectiveConfirmJump,
            zeroWrite: true,
            previewJPEGBase64: previewB64
        )
    }

    /// 蒙版修改没被接受时只去掉蒙版这一项，refusal 是本地化原因；接受时返回新蒙版供下一步继续叠加（规则 8）。
    private static func sanitize(
        _ response: AgentVlmPlannerResponse,
        currentParams: [String: JSONValue],
        stored: LocalMaskStackSettings,
        isHDR: Bool,
        isKnownLook: ((JSONValue) -> Bool)? = nil
    ) -> (report: AgentV25ParameterMapper.ClampReport, nextMasks: LocalMaskStackSettings, refusal: String?) {
        let rawChanges = response.changes.mapValues(\.foundationObject)
        let resolved = AgentV25AdvancedMapper.resolveMaskEdit(in: rawChanges, stored: stored, isHDREditing: isHDR)
        let nextMasks = (!resolved.isRefused ? resolved.stack : nil) ?? stored
        let baseReport = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            resolved.changes, mode: response.mode, currentUIState: currentParams, isHDREditing: isHDR
        )
        var sanitized = baseReport.sanitizedChanges
        var nextState = baseReport.nextUIState
        var clamped = baseReport.clampedOrScrubbedFields
        if let isKnownLook, let lookVal = sanitized["looks.reference"], !isKnownLook(lookVal) {
            sanitized.removeValue(forKey: "looks.reference")
            nextState["looks.reference"] = currentParams["looks.reference"]
            clamped.append("looks.reference")
        }
        if resolved.isRefused {
            clamped.append("local.masks")
        } else if resolved.hasChanges, let diff = AgentV25AdvancedMapper.diffMaskEditList(from: stored, to: nextMasks) {
            sanitized["local.masks"] = diff
            if let maskJSON = AgentV25ParameterMapper.localMasksJSON(nextMasks) {
                nextState["local.masks"] = nextMasks.isEmpty ? nil : AgentV25AdvancedMapper.withoutRasterData(maskJSON)
            }
        }
        let report = AgentV25ParameterMapper.ClampReport(
            sanitizedChanges: sanitized,
            nextUIState: nextState,
            clampedOrScrubbedFields: Array(Set(clamped)).sorted()
        )
        return (report, nextMasks, resolved.uiRefusal)
    }

    private static func computeNetDiff(touchedKeys: Set<String>, initialParams: [String: JSONValue], currentParams: [String: JSONValue]) -> [String: JSONValue] {
        var diff: [String: JSONValue] = [:]
        for k in touchedKeys {
            guard let nextVal = currentParams[k] else { continue }
            if let nextNum = nextVal.numberValue {
                let baseNum = initialParams[k]?.numberValue ?? AdjustmentFieldSpec.v25ParametersById[k]?.macosUI.defaultValue.numberValue ?? 0.0
                diff[k] = .number(((nextNum - baseNum) * 1_000_000).rounded() / 1_000_000)
            } else { diff[k] = nextVal }
        }
        return diff
    }

    private func checkCancellation(_ adapter: DarkroomEnvironmentAdapter) throws {
        if Task.isCancelled || adapter.isCancelled() {
            throw AgentRpcError(code: .userRevoked, message: "Agent session was cancelled by user")
        }
    }
}
