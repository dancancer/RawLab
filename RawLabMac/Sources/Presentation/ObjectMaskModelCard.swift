import RawLabKit
import SwiftUI

/// 设置里「选择物体」的模型：占多少空间，可以删掉。下载在工具里做。
struct ObjectMaskModelCard: View {
    @Environment(\.locale) private var localizationLocale
    @ObservedObject var manager: AIModelPackageManager
    @State private var confirmsRemoval = false

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 10) {
            Text(L10n.text("选择物体的识别模型")).font(.headline)
            Text(manager.state.objectMaskText)
                .font(.callout)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("settings.objectMask.model.status")
            if case .installed(_, let bytes, _) = manager.state {
                HStack {
                    Spacer(minLength: 0)
                    Button(L10n.text("删除已下载模型"), role: .destructive) { confirmsRemoval = true }
                        .accessibilityIdentifier("settings.objectMask.model.remove")
                }
                .alert(L10n.text("删除已下载模型"), isPresented: $confirmsRemoval) {
                    Button(L10n.text("删除"), role: .destructive, action: manager.removeDownloadedModel)
                    Button(L10n.text("取消"), role: .cancel) {}
                } message: {
                    Text(L10n.format("删除后将释放约 %@ MB 磁盘空间，需要时可重新下载。", AIModelPackageError.formatMegabytes(bytes)))
                }
            }
        }
        .onAppear(perform: manager.refresh)
    }
}
