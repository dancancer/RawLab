import RawLabKit
import SwiftUI

struct PinejayImportView: View {
    let pinejay: PinejayLibraryController
    @Bindable var state: PinejayImportState

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(L10n.text("导入以前修过的照片")).font(.headline)
            switch state.phase {
            case .idle:
                Text(L10n.text("先查找这台 Mac 上的编辑，确认后才导入。不会覆盖松鸦已有的编辑。"))
                Button(L10n.text("查找本机编辑")) { state.scan(in: pinejay) }
                    .disabled(pinejay.attachedModel == nil)
                    .accessibilityIdentifier("pinejay.import.scan")
            case .scanning:
                progress("正在查找本机编辑…")
            case .uploading:
                progress("正在导入编辑…")
            case .review(let plan):
                review(plan)
            case .done(let count, let skipped):
                Text(L10n.format("已导入 %@ 张，松鸦已有记录，跳过 %@ 张。打开照片时再补传成片。", String(count), String(skipped)))
                Button(L10n.text("完成")) { state.cancel() }
            case .failed(let message):
                Text(L10n.text("请重新查找，已导入的照片会自动跳过。"))
                Text(message).foregroundStyle(.secondary)
                Button(L10n.text("重试")) { state.scan(in: pinejay) }
            }
        }
        .font(.callout)
        .fixedSize(horizontal: false, vertical: true)
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
    }

    private func progress(_ message: String) -> some View {
        HStack {
            ProgressView().controlSize(.small)
            Text(L10n.text(message))
            Spacer()
            Button(L10n.text("取消")) { state.cancel() }
        }
    }

    @ViewBuilder
    private func review(_ plan: PinejayImportPlan) -> some View {
        let count = plan.ready.count + state.selected.count
        Text(L10n.format("可以导入 %@ 张", String(count))).bold()
        Text(L10n.format("松鸦已有记录（含清除过的），跳过 %@ 张", String(plan.existing)))
        Text(L10n.format("松鸦里没找到 %@ 张", String(plan.absent)))
        Text(L10n.format("本机文件找不到或已变更 %@ 张，可稍后再试", String(plan.missing)))
        if plan.unreadable > 0 {
            Text(L10n.format("无法读取或过大的编辑 %@ 张，已跳过", String(plan.unreadable)))
        }
        Text(L10n.format("有不同修法的照片 %@ 张，请选择要保留的版本", String(plan.choices.count)))
        ForEach(plan.choices, id: \.first?.fingerprint) { group in
            if let first = group.first {
                Picker(URL(fileURLWithPath: first.path).lastPathComponent, selection: Binding(
                    get: { state.selected[first.fingerprint] ?? "" },
                    set: { state.selected[first.fingerprint] = $0.isEmpty ? nil : $0 }
                )) {
                    Text(L10n.text("跳过")).tag("")
                    ForEach(group, id: \.path) { variant in Text(variant.path).tag(variant.path) }
                }
            }
        }
        HStack {
            Button(L10n.format("确认导入 %@ 张", String(count))) { state.confirm(in: pinejay) }
                .disabled(count == 0)
                .accessibilityIdentifier("pinejay.import.confirm")
            Button(L10n.text("取消")) { state.cancel() }
        }
    }
}
