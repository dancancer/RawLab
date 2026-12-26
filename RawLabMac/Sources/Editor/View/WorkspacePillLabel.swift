import SwiftUI

/// 工具栏“编辑 / 选片 / 纯预览”和侧栏“本地文件 / 松鸦”共用的切换按钮外观：
/// 图标 + 文字、12 号字，选中时半粗并铺 `Color.primary.opacity(0.14)`，圆角 4，最小高 25。
struct WorkspacePillLabel: View {
    let title: String
    let symbol: String?
    let active: Bool

    var body: some View {
        HStack(spacing: 4) {
            if let symbol { Image(systemName: symbol) }
            Text(title)
        }
        .font(.system(size: 12, weight: active ? .semibold : .regular)).fixedSize()
        .padding(.horizontal, 8).frame(minHeight: 25)
        .background(active ? Color.primary.opacity(0.14) : .clear, in: RoundedRectangle(cornerRadius: 4))
        .contentShape(Rectangle())
    }
}
