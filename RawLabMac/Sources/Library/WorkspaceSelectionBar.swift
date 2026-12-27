import AppKit
import RawLabKit
import SwiftUI

/// 选片模式底部的“已选 N 张 / 清空选择 / 加入选片集合”操作条（本地文件与松鸦图库共用）。
struct WorkspaceSelectionBar: View {
    let count: Int
    let canAdd: Bool
    let onClear: () -> Void
    let onAdd: () -> Void

    var body: some View {
        VStack(spacing: 0) {
            Divider()
            HStack(spacing: 8) {
                Text(L10n.format("已选 %@ 张", count.formatted())).monospacedDigit()
                    .accessibilityIdentifier("workspace.selection.count")
                Spacer()
                Button(L10n.text("清空选择"), action: onClear)
                    .accessibilityIdentifier("workspace.selection.clear")
                Button(L10n.text("加入选片集合"), action: onAdd)
                    .buttonStyle(.borderedProminent).tint(.yellow).disabled(!canAdd)
                    .accessibilityIdentifier("workspace.selection.add")
            }
            .padding(10)
            .background(Color(nsColor: .windowBackgroundColor))
        }
    }
}
