import Foundation

public enum InspectorExpansionMode: String, CaseIterable, Identifiable, Sendable {
    case exclusive
    case groupExclusive
    case multiByType

    public static let preferenceKey = "workspace.inspector.expansionMode"

    public var id: String { rawValue }

    public var allowsToolCoExpansion: Bool {
        self != .exclusive
    }

    public var allowsGroupCoExpansion: Bool {
        self == .multiByType
    }

    public static func parse(_ raw: String?) -> Self {
        guard let trimmed = raw?.trimmingCharacters(in: .whitespacesAndNewlines), !trimmed.isEmpty else {
            return .exclusive
        }
        switch trimmed.lowercased() {
        case "multibytype", "multi_by_type", "multi":
            return .multiByType
        case "groupexclusive", "group_exclusive", "group":
            return .groupExclusive
        case "exclusive":
            return .exclusive
        default:
            return .exclusive
        }
    }
}

public enum AdjustmentExpansionCategory: Equatable, Sendable {
    case coExpandable
    case modalExclusive
}

public extension EditorAdjustmentGroup {
    var expansionCategory: AdjustmentExpansionCategory {
        self == .geometry ? .modalExclusive : .coExpandable
    }

    var isCoExpandable: Bool {
        expansionCategory == .coExpandable
    }
}

public extension EditorAdjustmentTool {
    var usesCanvasProbe: Bool {
        switch self {
        case .whiteBalance, .pointColor, .hsl, .toneCurve:
            return true
        default:
            return false
        }
    }

    var isAvailableInHDREditing: Bool {
        self == .geometry || self == .whiteBalance || self == .hsl || self == .colorGrading ||
            self == .vignette || self == .grain || hdrRenditionKeyPath != nil || parameter?.hdrKeyPath != nil
    }

    var isInlineSingleParameter: Bool {
        switch self {
        case .saturation, .vibrance,
             .clarity, .dehaze, .texture,
             .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation:
            return true
        default:
            return false
        }
    }
}

public struct InspectorExpansionSnapshot: Equatable, Sendable {
    public var groups: Set<EditorAdjustmentGroup>
    public var tools: Set<EditorAdjustmentTool>
    public var primaryGroup: EditorAdjustmentGroup?
    public var primaryTool: EditorAdjustmentTool

    public init(
        groups: Set<EditorAdjustmentGroup>,
        tools: Set<EditorAdjustmentTool>,
        primaryGroup: EditorAdjustmentGroup?,
        primaryTool: EditorAdjustmentTool
    ) {
        self.groups = groups
        self.tools = tools
        self.primaryGroup = primaryGroup
        self.primaryTool = primaryTool
    }
}

public struct DesktopInspectorExpansionState: Equatable, Sendable {
    public var mode: InspectorExpansionMode
    public var expandedGroups: Set<EditorAdjustmentGroup>
    public var expandedTools: Set<EditorAdjustmentTool>
    public var suspendedSnapshot: InspectorExpansionSnapshot?

    public init(
        mode: InspectorExpansionMode = .exclusive,
        expandedGroups: Set<EditorAdjustmentGroup> = [],
        expandedTools: Set<EditorAdjustmentTool> = [],
        suspendedSnapshot: InspectorExpansionSnapshot? = nil
    ) {
        self.mode = mode
        self.expandedGroups = expandedGroups
        self.expandedTools = expandedTools
        self.suspendedSnapshot = suspendedSnapshot
    }

    public static func seeded(
        mode: InspectorExpansionMode,
        navigation: EditorAdjustmentNavigation,
        isHDREditing: Bool = false
    ) -> Self {
        var state = Self(mode: .exclusive)
        var nav = navigation
        state.setMode(mode, navigation: &nav, inModalMode: false, isHDREditing: isHDREditing)
        return state
    }

    public static func defaultOpenTool(for group: EditorAdjustmentGroup, isHDREditing: Bool) -> EditorAdjustmentTool? {
        guard group.isCoExpandable, group.isVisible(isHDREditing: isHDREditing) else { return nil }
        if group == .looks && isHDREditing { return nil }
        let candidates = group.tools.filter { $0 != .strength }
        if isHDREditing {
            return candidates.first(where: \.isAvailableInHDREditing)
        }
        return candidates.first
    }

    public mutating func setMode(
        _ next: InspectorExpansionMode,
        navigation: inout EditorAdjustmentNavigation,
        inModalMode: Bool,
        collapsedTool: EditorAdjustmentTool? = nil,
        isHDREditing: Bool = false
    ) {
        guard mode != next else { return }
        let previous = mode
        mode = next
        switch next {
        case .multiByType:
            if previous == .groupExclusive {
                if inModalMode {
                    if var snap = suspendedSnapshot {
                        snap.tools = snap.tools.filter { snap.groups.contains($0.group) }
                        suspendedSnapshot = snap
                    } else {
                        seedModalSnapshot(from: navigation, isHDREditing: isHDREditing)
                    }
                } else {
                    expandedTools = expandedTools.filter { expandedGroups.contains($0.group) }
                }
            } else {
                expandedGroups.removeAll()
                expandedTools.removeAll()
                if inModalMode {
                    seedModalSnapshot(from: navigation, isHDREditing: isHDREditing)
                } else if let group = navigation.expandedGroup, group.isCoExpandable, group.isVisible(isHDREditing: isHDREditing) {
                    expandedGroups.insert(group)
                    if navigation.tool.group == group,
                       navigation.tool != .strength,
                       collapsedTool != navigation.tool,
                       (!isHDREditing || navigation.tool.isAvailableInHDREditing) {
                        expandedTools.insert(navigation.tool)
                    }
                }
            }
        case .groupExclusive:
            if previous == .multiByType {
                if inModalMode {
                    if var snap = suspendedSnapshot {
                        let primaryGroup = snap.primaryGroup.flatMap { snap.groups.contains($0) ? $0 : nil }
                            ?? EditorAdjustmentGroup.allCases.first(where: { snap.groups.contains($0) })
                        snap.groups = primaryGroup.map { [$0] } ?? []
                        snap.tools = snap.tools.filter { snap.groups.contains($0.group) }
                        snap.primaryGroup = primaryGroup
                        if let pg = primaryGroup, snap.primaryTool.group != pg {
                            snap.primaryTool = pg.tools.first(where: { snap.tools.contains($0) })
                                ?? Self.defaultOpenTool(for: pg, isHDREditing: isHDREditing)
                                ?? pg.defaultTool
                        }
                        suspendedSnapshot = snap
                    } else {
                        seedModalSnapshot(from: navigation, isHDREditing: isHDREditing)
                    }
                } else {
                    let primaryGroup: EditorAdjustmentGroup? =
                        navigation.expandedGroup.flatMap { expandedGroups.contains($0) ? $0 : nil }
                        ?? EditorAdjustmentGroup.allCases.first(where: { expandedGroups.contains($0) })
                    expandedGroups = primaryGroup.map { [$0] } ?? []
                    expandedTools = expandedTools.filter { expandedGroups.contains($0.group) }
                    navigation.expandedGroup = primaryGroup
                    if let primaryGroup {
                        if navigation.tool.group != primaryGroup ||
                            (!expandedTools.contains(navigation.tool) && !(primaryGroup == .looks && isHDREditing)) {
                            navigation.tool = primaryGroup.tools.first(where: { expandedTools.contains($0) })
                                ?? Self.defaultOpenTool(for: primaryGroup, isHDREditing: isHDREditing)
                                ?? primaryGroup.defaultTool
                        }
                    }
                }
            } else {
                expandedGroups.removeAll()
                expandedTools.removeAll()
                if inModalMode {
                    seedModalSnapshot(from: navigation, isHDREditing: isHDREditing)
                } else if let group = navigation.expandedGroup, group.isCoExpandable, group.isVisible(isHDREditing: isHDREditing) {
                    expandedGroups = [group]
                    if navigation.tool.group == group,
                       navigation.tool != .strength,
                       collapsedTool != navigation.tool,
                       (!isHDREditing || navigation.tool.isAvailableInHDREditing) {
                        expandedTools.insert(navigation.tool)
                    }
                }
            }
        case .exclusive:
            if !inModalMode {
                let primaryGroup: EditorAdjustmentGroup? =
                    navigation.expandedGroup.flatMap { expandedGroups.contains($0) ? $0 : nil }
                    ?? EditorAdjustmentGroup.allCases.first(where: { expandedGroups.contains($0) })
                navigation.expandedGroup = primaryGroup
                if let primaryGroup {
                    if navigation.tool.group == primaryGroup && expandedTools.contains(navigation.tool) {
                        // Keep current primary tool.
                    } else if let firstOpen = primaryGroup.tools.first(where: { expandedTools.contains($0) }) {
                        navigation.tool = firstOpen
                    } else {
                        navigation.tool = Self.defaultOpenTool(for: primaryGroup, isHDREditing: isHDREditing) ?? primaryGroup.defaultTool
                    }
                }
            }
            expandedGroups.removeAll()
            expandedTools.removeAll()
            suspendedSnapshot = nil
        }
    }

    private mutating func seedModalSnapshot(from navigation: EditorAdjustmentNavigation, isHDREditing: Bool) {
        guard suspendedSnapshot == nil else { return }
        let seedGroup: EditorAdjustmentGroup? = navigation.expandedGroup.flatMap {
            $0.isCoExpandable && $0.isVisible(isHDREditing: isHDREditing) ? $0 : nil
        } ?? .light
        let defaultSeedTool = seedGroup.flatMap { Self.defaultOpenTool(for: $0, isHDREditing: isHDREditing) }
        let seedTool = defaultSeedTool ?? seedGroup?.defaultTool ?? .exposure
        suspendedSnapshot = InspectorExpansionSnapshot(
            groups: seedGroup.map { [$0] } ?? [],
            tools: defaultSeedTool.map { [$0] } ?? [],
            primaryGroup: seedGroup,
            primaryTool: seedTool
        )
    }

    @discardableResult
    public mutating func toggleGroup(
        _ group: EditorAdjustmentGroup,
        navigation: inout EditorAdjustmentNavigation,
        isHDREditing: Bool
    ) -> Set<EditorAdjustmentTool> {
        guard mode.allowsToolCoExpansion, group.isCoExpandable, group.isVisible(isHDREditing: isHDREditing) else {
            return []
        }
        if mode == .groupExclusive {
            if expandedGroups.contains(group) {
                let hiddenTools = Set(group.tools.filter { expandedTools.contains($0) })
                expandedGroups.remove(group)
                if navigation.expandedGroup == group {
                    navigation.expandedGroup = nil
                }
                return hiddenTools
            }
            let hiddenPreviousTools = Set(expandedTools.filter { expandedGroups.contains($0.group) })
            expandedGroups = [group]
            var chosen = group.tools.first(where: { expandedTools.contains($0) })
            if chosen == nil, let defaultTool = Self.defaultOpenTool(for: group, isHDREditing: isHDREditing) {
                expandedTools.insert(defaultTool)
                chosen = defaultTool
            }
            navigation.expandedGroup = group
            navigation.tool = chosen ?? group.defaultTool
            return hiddenPreviousTools
        }
        if expandedGroups.contains(group) {
            expandedGroups.remove(group)
            let removed = Set(group.tools.filter { expandedTools.contains($0) })
            expandedTools.subtract(removed)
            if navigation.expandedGroup == group {
                let fallbackGroup = EditorAdjustmentGroup.allCases.first(where: { expandedGroups.contains($0) })
                navigation.expandedGroup = fallbackGroup
                if let fallbackGroup {
                    navigation.tool = fallbackGroup.tools.first(where: { expandedTools.contains($0) })
                        ?? Self.defaultOpenTool(for: fallbackGroup, isHDREditing: isHDREditing)
                        ?? fallbackGroup.defaultTool
                }
            }
            return removed
        }
        expandedGroups.insert(group)
        var chosen = group.tools.first(where: { expandedTools.contains($0) })
        if chosen == nil, let defaultTool = Self.defaultOpenTool(for: group, isHDREditing: isHDREditing) {
            expandedTools.insert(defaultTool)
            chosen = defaultTool
        }
        navigation.expandedGroup = group
        navigation.tool = chosen ?? group.defaultTool
        return []
    }

    @discardableResult
    public mutating func toggleTool(
        _ tool: EditorAdjustmentTool,
        navigation: inout EditorAdjustmentNavigation,
        isHDREditing: Bool
    ) -> Bool {
        guard mode.allowsToolCoExpansion,
              tool.group.isCoExpandable,
              tool != .strength,
              tool.group.isVisible(isHDREditing: isHDREditing) else {
            return false
        }
        if expandedGroups.contains(tool.group) && expandedTools.contains(tool) {
            expandedTools.remove(tool)
            if navigation.tool == tool {
                if let sibling = tool.group.tools.first(where: { expandedTools.contains($0) }) {
                    navigation.tool = sibling
                } else if mode == .multiByType,
                          let otherGroup = EditorAdjustmentGroup.allCases.first(where: { group in
                              expandedGroups.contains(group) && group.tools.contains(where: { expandedTools.contains($0) })
                          }), let otherTool = otherGroup.tools.first(where: { expandedTools.contains($0) }) {
                    navigation.expandedGroup = otherGroup
                    navigation.tool = otherTool
                }
            }
            return false
        }
        guard !isHDREditing || tool.isAvailableInHDREditing else { return false }
        if mode == .groupExclusive {
            expandedGroups = [tool.group]
        } else {
            expandedGroups.insert(tool.group)
        }
        expandedTools.insert(tool)
        navigation.expandedGroup = tool.group
        navigation.tool = tool
        return true
    }

    public mutating func ensureToolExpanded(
        _ tool: EditorAdjustmentTool,
        navigation: inout EditorAdjustmentNavigation,
        isHDREditing: Bool
    ) {
        guard mode.allowsToolCoExpansion,
              tool.group.isCoExpandable,
              tool.group.isVisible(isHDREditing: isHDREditing) else {
            return
        }
        if mode == .groupExclusive {
            expandedGroups = [tool.group]
        } else {
            expandedGroups.insert(tool.group)
        }
        if tool != .strength && (!isHDREditing || tool.isAvailableInHDREditing) {
            expandedTools.insert(tool)
        }
        navigation.expandedGroup = tool.group
        navigation.tool = tool
    }

    public mutating func suspendForModal(navigation: EditorAdjustmentNavigation) {
        guard mode.allowsToolCoExpansion, suspendedSnapshot == nil else { return }
        let safeGroups = expandedGroups.filter(\.isCoExpandable)
        let safeTools: Set<EditorAdjustmentTool>
        if mode == .groupExclusive {
            safeTools = expandedTools.filter(\.group.isCoExpandable)
        } else {
            safeTools = expandedTools.filter { $0.group.isCoExpandable && safeGroups.contains($0.group) }
        }
        let primaryGroup = navigation.expandedGroup.flatMap { safeGroups.contains($0) ? $0 : nil }
            ?? EditorAdjustmentGroup.allCases.first(where: { safeGroups.contains($0) })
        let primaryTool = navigation.tool.group.isCoExpandable ? navigation.tool : (primaryGroup?.defaultTool ?? .exposure)
        suspendedSnapshot = InspectorExpansionSnapshot(
            groups: safeGroups,
            tools: safeTools,
            primaryGroup: primaryGroup,
            primaryTool: primaryTool
        )
    }

    @discardableResult
    public mutating func restoreFromModal(
        navigation: inout EditorAdjustmentNavigation,
        isHDREditing: Bool
    ) -> Bool {
        guard mode.allowsToolCoExpansion, let snapshot = suspendedSnapshot else { return false }
        suspendedSnapshot = nil
        expandedGroups = snapshot.groups
        expandedTools = snapshot.tools
        navigation.expandedGroup = snapshot.primaryGroup
        navigation.tool = snapshot.primaryTool
        normalize(navigation: &navigation, isHDREditing: isHDREditing)
        return true
    }

    public mutating func restoreFromModalAndEnsureGroup(
        _ group: EditorAdjustmentGroup,
        navigation: inout EditorAdjustmentNavigation,
        isHDREditing: Bool
    ) {
        guard mode.allowsToolCoExpansion, group.isCoExpandable, group.isVisible(isHDREditing: isHDREditing) else { return }
        _ = restoreFromModal(navigation: &navigation, isHDREditing: isHDREditing)
        if !expandedGroups.contains(group) {
            _ = toggleGroup(group, navigation: &navigation, isHDREditing: isHDREditing)
        } else {
            navigation.expandedGroup = group
            navigation.tool = group.tools.first(where: { expandedTools.contains($0) })
                ?? Self.defaultOpenTool(for: group, isHDREditing: isHDREditing)
                ?? group.defaultTool
        }
    }

    public mutating func restoreFromModalAndEnsureTool(
        _ tool: EditorAdjustmentTool,
        navigation: inout EditorAdjustmentNavigation,
        isHDREditing: Bool
    ) {
        guard mode.allowsToolCoExpansion, tool.group.isCoExpandable, tool.group.isVisible(isHDREditing: isHDREditing) else { return }
        _ = restoreFromModal(navigation: &navigation, isHDREditing: isHDREditing)
        ensureToolExpanded(tool, navigation: &navigation, isHDREditing: isHDREditing)
    }

    public mutating func normalize(navigation: inout EditorAdjustmentNavigation, isHDREditing: Bool) {
        guard mode.allowsToolCoExpansion else {
            navigation.normalize(isHDREditing: isHDREditing)
            return
        }
        let hadOnlyHdr = expandedGroups == [.hdrRendition]
        expandedGroups = expandedGroups.filter { $0.isCoExpandable && $0.isVisible(isHDREditing: isHDREditing) }
        if mode == .groupExclusive && expandedGroups.count > 1 {
            let kept = navigation.expandedGroup.flatMap { expandedGroups.contains($0) ? $0 : nil }
                ?? EditorAdjustmentGroup.allCases.first(where: { expandedGroups.contains($0) })
            expandedGroups = kept.map { [$0] } ?? []
        }
        if mode == .groupExclusive {
            expandedTools = expandedTools.filter {
                $0.group.isCoExpandable && $0 != .strength && $0.group.isVisible(isHDREditing: isHDREditing) &&
                    (!isHDREditing || $0.isAvailableInHDREditing)
            }
        } else {
            expandedTools = expandedTools.filter {
                $0.group.isCoExpandable && $0 != .strength && expandedGroups.contains($0.group) &&
                    (!isHDREditing || $0.isAvailableInHDREditing)
            }
        }
        if !isHDREditing && hadOnlyHdr {
            if mode == .groupExclusive {
                expandedGroups = [.light]
            } else {
                expandedGroups.insert(.light)
            }
            expandedTools.insert(.exposure)
            navigation.expandedGroup = .light
            navigation.tool = .exposure
        } else {
            navigation.normalize(isHDREditing: isHDREditing)
            if let current = navigation.expandedGroup, current.isCoExpandable, !expandedGroups.contains(current) {
                navigation.expandedGroup = EditorAdjustmentGroup.allCases.first(where: { expandedGroups.contains($0) })
            }
            if navigation.expandedGroup == nil, let first = EditorAdjustmentGroup.allCases.first(where: { expandedGroups.contains($0) }) {
                navigation.expandedGroup = first
            }
            if let primary = navigation.expandedGroup, primary.isCoExpandable {
                let toolValidInPrimary = navigation.tool.group == primary &&
                    (expandedTools.contains(navigation.tool) || (primary == .looks && isHDREditing))
                if !toolValidInPrimary {
                    navigation.tool = primary.tools.first(where: { expandedTools.contains($0) })
                        ?? Self.defaultOpenTool(for: primary, isHDREditing: isHDREditing)
                        ?? primary.defaultTool
                }
            }
        }
        if var snap = suspendedSnapshot {
            let snapHadOnlyHdr = snap.groups == [.hdrRendition]
            snap.groups = snap.groups.filter { $0.isCoExpandable && $0.isVisible(isHDREditing: isHDREditing) }
            if mode == .groupExclusive && snap.groups.count > 1 {
                let kept = snap.primaryGroup.flatMap { snap.groups.contains($0) ? $0 : nil }
                    ?? EditorAdjustmentGroup.allCases.first(where: { snap.groups.contains($0) })
                snap.groups = kept.map { [$0] } ?? []
            }
            if mode == .groupExclusive {
                snap.tools = snap.tools.filter {
                    $0.group.isCoExpandable && $0 != .strength && $0.group.isVisible(isHDREditing: isHDREditing) &&
                        (!isHDREditing || $0.isAvailableInHDREditing)
                }
            } else {
                snap.tools = snap.tools.filter {
                    $0.group.isCoExpandable && $0 != .strength && snap.groups.contains($0.group) &&
                        (!isHDREditing || $0.isAvailableInHDREditing)
                }
            }
            if !isHDREditing && snapHadOnlyHdr {
                snap.groups = [.light]
                if mode == .groupExclusive {
                    snap.tools.insert(.exposure)
                } else {
                    snap.tools = [.exposure]
                }
                snap.primaryGroup = .light
                snap.primaryTool = .exposure
            } else {
                if let pg = snap.primaryGroup, !snap.groups.contains(pg) {
                    snap.primaryGroup = EditorAdjustmentGroup.allCases.first(where: { snap.groups.contains($0) })
                }
                if let pg = snap.primaryGroup {
                    let toolValid = snap.primaryTool.group == pg &&
                        (snap.tools.contains(snap.primaryTool) || (pg == .looks && isHDREditing)) &&
                        (!isHDREditing || snap.primaryTool.isAvailableInHDREditing || (pg == .looks && isHDREditing))
                    if !toolValid {
                        snap.primaryTool = pg.tools.first(where: { snap.tools.contains($0) })
                            ?? Self.defaultOpenTool(for: pg, isHDREditing: isHDREditing)
                            ?? pg.defaultTool
                    }
                } else if !isHDREditing && snap.primaryTool.group == .hdrRendition {
                    snap.primaryTool = .exposure
                }
            }
            suspendedSnapshot = snap
        }
    }

    public func isGroupExpanded(
        _ group: EditorAdjustmentGroup,
        navigation: EditorAdjustmentNavigation,
        inModalMode: Bool = false
    ) -> Bool {
        if inModalMode { return false }
        if mode == .exclusive { return navigation.expandedGroup == group }
        return group.isCoExpandable && expandedGroups.contains(group)
    }

    public func isToolExpanded(
        _ tool: EditorAdjustmentTool,
        navigation: EditorAdjustmentNavigation,
        collapsedTool: EditorAdjustmentTool? = nil,
        inModalMode: Bool = false
    ) -> Bool {
        if inModalMode || tool.usesGeometryDraft { return false }
        if mode == .exclusive {
            return navigation.expandedGroup == tool.group && navigation.tool == tool && collapsedTool != tool
        }
        return tool.group.isCoExpandable && expandedGroups.contains(tool.group) && expandedTools.contains(tool)
    }

    public func orderedExpandedGroups(
        visibleGroups: [EditorAdjustmentGroup],
        navigation: EditorAdjustmentNavigation
    ) -> [EditorAdjustmentGroup] {
        if mode == .exclusive {
            guard let group = navigation.expandedGroup, visibleGroups.contains(group) else { return [] }
            return [group]
        }
        return visibleGroups.filter { $0.isCoExpandable && expandedGroups.contains($0) }
    }
}
