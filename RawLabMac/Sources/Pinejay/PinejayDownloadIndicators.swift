import RawLabKit
import SwiftUI

/// 贴着缩略图底边或画布顶边的 2 点高黄色横条。有总大小时按进度从左往右走，没有时用系统的不确定进度。
/// 不画圆环（`DESIGN.md` 禁止）；“减弱动态效果”打开时不确定进度改成静止的整条。
struct PinejayDownloadBar: View {
    let fraction: Double?
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        Group {
            if let fraction {
                GeometryReader { area in
                    Rectangle().fill(Color.yellow)
                        .frame(width: area.size.width * fraction)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }
            } else if reduceMotion {
                Rectangle().fill(Color.yellow.opacity(0.7))
            } else {
                ProgressView().progressViewStyle(.linear).tint(.yellow).clipped()
            }
        }
        .frame(height: 2)
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

/// 浮在照片列表底部、状态行上方的出错提示，不占布局。
struct PinejayOpenErrorToast: View {
    let message: String
    let dismiss: () -> Void

    var body: some View {
        HStack(alignment: .top, spacing: 6) {
            Image(systemName: "exclamationmark.triangle.fill")
                .font(.system(size: 11))
                .foregroundStyle(.yellow)
            Text(message)
                .font(.system(size: 11))
                .foregroundStyle(.white)
                .fixedSize(horizontal: false, vertical: true)
                .frame(maxWidth: .infinity, alignment: .leading)
            Button(action: dismiss) {
                Image(systemName: "xmark")
                    .font(.system(size: 9, weight: .semibold))
                    .foregroundStyle(.white.opacity(0.8))
                    .frame(width: 16, height: 16)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .help(L10n.text("关闭"))
            .accessibilityLabel(L10n.text("关闭"))
            .accessibilityIdentifier("pinejay.openError.dismiss")
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 6)
        .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 4))
        .padding(6)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.openError")
    }
}
