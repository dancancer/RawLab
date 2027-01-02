import RawLabKit
import SwiftUI

/// “选择主体 / 选择背景”的状态和操作，由编辑页面传给蒙版面板。
struct IOSSubjectMaskInput {
    let selecting: Bool
    let available: Bool
    let failure: SubjectMaskFailure?
    var selectsOnlyObjects = false
    let select: () -> Void
    var selectBackground: () -> Void = {}
    let cancel: () -> Void
}

/// 图层菜单操作与“只看这一层”状态输入。
struct IOSMaskLayerActionsInput {
    let canDuplicate: Bool
    let isolatedLayerID: String?
    let duplicate: (String, Bool) -> Void
    let toggleIsolate: (String) -> Void
    let exitIsolate: () -> Void

    static let disabled = IOSMaskLayerActionsInput(
        canDuplicate: false,
        isolatedLayerID: nil,
        duplicate: { _, _ in },
        toggleIsolate: { _ in },
        exitIsolate: {}
    )
}

/// 三个自动识别按钮（选择主体、选择背景、选择物体）：一行放得下就一行，放不下逐级换行，不截断。
struct IOSMaskDetectionButtons: View {
    @Environment(\.locale) private var localizationLocale
    let subjectMask: IOSSubjectMaskInput
    let objectSelect: IOSObjectSelectInput
    var onLayout: (([String: CGRect]) -> Void)? = nil
    @State private var measuredFrames: [String: CGRect] = [:]

    var body: some View {
        let _ = localizationLocale
        ViewThatFits(in: .horizontal) {
            HStack(spacing: 6) {
                subjectButton(wrapping: false)
                backgroundButton(wrapping: false)
                objectButton(wrapping: false)
            }
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 6) {
                    subjectButton(wrapping: false)
                    backgroundButton(wrapping: false)
                }
                objectButton(wrapping: false)
            }
            VStack(alignment: .leading, spacing: 4) {
                subjectButton(wrapping: false)
                backgroundButton(wrapping: false)
                objectButton(wrapping: false)
            }
            VStack(alignment: .leading, spacing: 4) {
                subjectButton(wrapping: true)
                backgroundButton(wrapping: true)
                objectButton(wrapping: true)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.horizontal, 12)
    }

    private func subjectButton(wrapping: Bool) -> some View {
        detectionButton(
            title: L10n.text("选择主体"),
            symbol: "person.and.background.dotted",
            enabled: subjectMask.available,
            identifier: "localMask.selectSubject",
            key: "subject",
            wrapping: wrapping,
            action: subjectMask.select
        )
    }

    private func backgroundButton(wrapping: Bool) -> some View {
        detectionButton(
            title: L10n.text("选择背景"),
            symbol: "person.and.background.striped.horizontal",
            enabled: subjectMask.available,
            identifier: "localMask.selectBackground",
            key: "background",
            wrapping: wrapping,
            action: subjectMask.selectBackground
        )
    }

    private func objectButton(wrapping: Bool) -> some View {
        detectionButton(
            title: L10n.text("选择物体"),
            symbol: "lasso.badge.sparkles",
            enabled: objectSelect.available,
            identifier: "localMask.selectObject",
            key: "object",
            wrapping: wrapping,
            action: objectSelect.select
        )
    }

    private func detectionButton(
        title: String,
        symbol: String,
        enabled: Bool,
        identifier: String,
        key: String,
        wrapping: Bool,
        action: @escaping () -> Void
    ) -> some View {
        Button(action: action) {
            Label {
                Text(title)
                    .lineLimit(wrapping ? nil : 1)
                    .multilineTextAlignment(.leading)
                    .fixedSize(horizontal: !wrapping, vertical: true)
            } icon: {
                Image(systemName: symbol)
            }
            .font(.caption.weight(.semibold))
            .padding(.horizontal, 10)
            .padding(.vertical, wrapping ? 6 : 0)
            .frame(minWidth: 44, minHeight: 36)
        }
        .buttonStyle(.bordered)
        .tint(.yellow)
        .frame(minWidth: 44, minHeight: 44)
        .contentShape(Rectangle())
        .disabled(!enabled)
        .modifier(MaskControlFrameProbe(enabled: onLayout != nil) { rect in
            measuredFrames[key] = rect
            onLayout?(measuredFrames)
        })
        .accessibilityIdentifier(identifier)
    }
}

/// “只看这一层”开启时显示在图层条上方的提示条；窄屏或特大字号下自动折行，保证“显示全部”始终可点。
struct IOSMaskLayerIsolationBanner: View {
    @Environment(\.locale) private var localizationLocale
    let layerName: String
    let showAll: () -> Void
    var onLayout: (([String: CGRect]) -> Void)? = nil
    @State private var measuredFrames: [String: CGRect] = [:]

    var body: some View {
        let _ = localizationLocale
        ViewThatFits(in: .horizontal) {
            HStack(spacing: 8) {
                bannerLabel
                Spacer(minLength: 4)
                showAllButton
            }
            VStack(alignment: .leading, spacing: 4) {
                bannerLabel
                HStack {
                    Spacer(minLength: 0)
                    showAllButton
                }
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 4)
        .background(Color.orange.opacity(0.16), in: RoundedRectangle(cornerRadius: 8))
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.orange.opacity(0.55), lineWidth: 1)
        )
        .padding(.horizontal, 12)
        .modifier(MaskControlFrameProbe(enabled: onLayout != nil) { rect in
            measuredFrames["banner"] = rect
            onLayout?(measuredFrames)
        })
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("localMask.isolate.banner")
    }

    private var bannerLabel: some View {
        HStack(spacing: 6) {
            Image(systemName: "eye.fill")
                .font(.caption.weight(.semibold))
                .foregroundStyle(.orange)
                .accessibilityHidden(true)
            Text(L10n.format("只显示“%@”这一层的效果", layerName))
                .font(.caption.weight(.medium))
                .foregroundStyle(.primary)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("localMask.isolate.text")
        }
    }

    private var showAllButton: some View {
        Button(action: showAll) {
            Text(L10n.text("显示全部"))
                .lineLimit(1)
                .fixedSize()
        }
        .buttonStyle(EditorCompactActionStyle(selected: true))
        .modifier(MaskControlFrameProbe(enabled: onLayout != nil) { rect in
            measuredFrames["showAll"] = rect
            onLayout?(measuredFrames)
        })
        .accessibilityIdentifier("localMask.isolate.showAll")
    }
}

/// 图层控制行“⋯”菜单与图层条长按菜单共用的操作项。
struct IOSMaskLayerActionMenuItems: View {
    @Environment(\.locale) private var localizationLocale
    let layer: LocalMaskLayer
    let index: Int
    let actions: IOSMaskLayerActionsInput

    var body: some View {
        let _ = localizationLocale
        Button(L10n.text("复制图层")) {
            actions.duplicate(layer.id, false)
        }
        .disabled(!actions.canDuplicate)
        .accessibilityIdentifier("localMask.layer.duplicate.\(index)")

        Button(L10n.text("复制并反转")) {
            actions.duplicate(layer.id, true)
        }
        .disabled(!actions.canDuplicate)
        .accessibilityIdentifier("localMask.layer.duplicateInvert.\(index)")

        Divider()

        Button {
            actions.toggleIsolate(layer.id)
        } label: {
            if actions.isolatedLayerID == layer.id {
                Label(L10n.text("只看这一层"), systemImage: "checkmark")
            } else {
                Text(L10n.text("只看这一层"))
            }
        }
        .accessibilityIdentifier("localMask.layer.isolate.\(index)")
    }
}

/// 图层控制行：原有按钮不动，最右加“⋯”更多图层操作菜单；窄屏德文或大字号下自动分两行且“⋯”仍在最右。
struct IOSMaskLayerHeaderActionRow: View {
    let layer: LocalMaskLayer
    let index: Int
    let layerCount: Int
    let actions: IOSMaskLayerActionsInput
    let onInvert: () -> Void
    let onRename: () -> Void
    let onMoveUp: () -> Void
    let onMoveDown: () -> Void
    let onDelete: () -> Void

    var body: some View {
        ViewThatFits(in: .horizontal) {
            HStack(spacing: 4) {
                invertButton
                renameButton
                moveUpButton
                moveDownButton
                Spacer(minLength: 2)
                deleteButton
                moreMenuButton
            }
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 4) {
                    invertButton
                    renameButton
                    Spacer(minLength: 2)
                    deleteButton
                    moreMenuButton
                }
                HStack(spacing: 4) {
                    moveUpButton
                    moveDownButton
                    Spacer(minLength: 0)
                }
            }
        }
        .padding(.horizontal, 12)
    }

    private var invertButton: some View {
        Button(action: onInvert) {
            Label(L10n.text("反相"), systemImage: "circle.lefthalf.filled")
                .lineLimit(1)
                .fixedSize()
        }
        .buttonStyle(EditorCompactActionStyle(selected: layer.inverted))
        .accessibilityIdentifier("localMask.layer.invert")
    }

    private var renameButton: some View {
        Button(action: onRename) {
            Label(L10n.text("重命名"), systemImage: "pencil")
                .lineLimit(1)
                .fixedSize()
        }
        .buttonStyle(EditorCompactActionStyle())
        .accessibilityIdentifier("localMask.layer.rename")
    }

    private var moveUpButton: some View {
        Button(action: onMoveUp) {
            Image(systemName: "arrow.left")
        }
        .buttonStyle(EditorCompactActionStyle())
        .disabled(index <= 0)
        .accessibilityLabel(L10n.text("上移图层"))
        .accessibilityIdentifier("localMask.layer.moveUp")
    }

    private var moveDownButton: some View {
        Button(action: onMoveDown) {
            Image(systemName: "arrow.right")
        }
        .buttonStyle(EditorCompactActionStyle())
        .disabled(index >= layerCount - 1)
        .accessibilityLabel(L10n.text("下移图层"))
        .accessibilityIdentifier("localMask.layer.moveDown")
    }

    private var deleteButton: some View {
        Button(role: .destructive, action: onDelete) {
            Image(systemName: "trash")
                .foregroundStyle(.red)
                .frame(minWidth: 44, minHeight: 44)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(L10n.text("删除蒙版"))
        .accessibilityIdentifier("localMask.layer.delete")
    }

    private var moreMenuButton: some View {
        Menu {
            IOSMaskLayerActionMenuItems(layer: layer, index: index, actions: actions)
        } label: {
            Image(systemName: "ellipsis")
                .font(.callout.weight(.semibold))
                .foregroundStyle(actions.isolatedLayerID == layer.id ? Color.orange : Color.primary)
                .frame(minWidth: 44, minHeight: 44)
                .contentShape(Rectangle())
        }
        .accessibilityLabel(L10n.text("更多图层操作"))
        .accessibilityIdentifier("localMask.layer.more")
    }
}

private struct MaskControlFrameProbe: ViewModifier {
    let enabled: Bool
    let onChange: (CGRect) -> Void

    func body(content: Content) -> some View {
        if enabled {
            content.onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { onChange($0) }
        } else {
            content
        }
    }
}
