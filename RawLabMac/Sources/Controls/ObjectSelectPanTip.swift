import RawLabKit
import SwiftUI

/// 打开「选择物体」时照片上方的提示：放大以后怎样移动照片。
struct ObjectSelectPanTip: View {
    @Environment(\.locale) private var localizationLocale
    let tool: ObjectSelectTool

    var body: some View {
        let _ = localizationLocale
        HStack(spacing: 10) {
            Image(systemName: "hand.draw")
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(.yellow)
                .accessibilityHidden(true)
            Text(L10n.text("放大后想移动照片：按住空格键或鼠标中键拖动，触控板用双指滑动。"))
                .font(.caption)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("localMasks.selectObject.panTip.text")
            Button { tool.closePanTip(forever: true) } label: {
                Text(L10n.text("不再提醒"))
                    .font(.caption.weight(.semibold))
                    .fixedSize()
                    .padding(.horizontal, 9)
                    .padding(.vertical, 4)
                    .background(Color.yellow.opacity(0.18), in: RoundedRectangle(cornerRadius: 5))
                    .foregroundStyle(.yellow)
            }
            .buttonStyle(.plain)
            .focusable(false)
            .accessibilityIdentifier("localMasks.selectObject.panTip.never")
            Button { tool.closePanTip() } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 10, weight: .semibold))
                    .foregroundStyle(.secondary)
                    .frame(width: 20, height: 20)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .focusable(false)
            .accessibilityLabel(L10n.text("关闭提示"))
            .accessibilityIdentifier("localMasks.selectObject.panTip.close")
        }
        .padding(.leading, 12)
        .padding(.trailing, 7)
        .padding(.vertical, 7)
        .background(Color.black.opacity(0.82), in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.primary.opacity(0.14), lineWidth: 1)
        }
        .contentShape(Rectangle())
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("localMasks.selectObject.panTip")
    }
}
