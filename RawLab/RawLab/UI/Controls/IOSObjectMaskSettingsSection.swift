import RawLabKit
#if canImport(RawLabNative) && !RAWLAB_UI_CONTROLS_ONLY
import RawLabNative
#endif
import SwiftUI

/// 设置页中「选择物体的识别模型」占用空间与删除入口。支持设备的入口在 `ObjectMaskModelPackage.shared`。
struct IOSObjectMaskSettingsSection: View {
    var body: some View {
        #if canImport(RawLabNative) && !RAWLAB_UI_CONTROLS_ONLY
        if let package = ObjectMaskModelPackage.shared {
            IOSObjectMaskModelCard(manager: package.manager)
        }
        #endif
    }
}

struct IOSObjectMaskModelCard: View {
    @Environment(\.locale) private var localizationLocale
    @ObservedObject var manager: AIModelPackageManager
    @State private var confirmsRemoval = false

    var body: some View {
        let _ = localizationLocale
        Section(L10n.text("选择物体的识别模型")) {
            Text(manager.state.objectMaskText)
                .font(.footnote)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("settings.objectMask.model.status")

            if case .installed(_, let bytes, _) = manager.state {
                Button(L10n.text("删除已下载模型"), role: .destructive) {
                    confirmsRemoval = true
                }
                .frame(minHeight: 44)
                .accessibilityIdentifier("settings.objectMask.model.remove")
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
