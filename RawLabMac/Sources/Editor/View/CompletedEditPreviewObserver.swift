import SwiftUI

/// 把编辑器里已经完成的画面交给缩略图。只改了不起作用的蒙版时画面还是同一张，所以调整变了也要再交一次。
struct CompletedEditPreviewObserver: ViewModifier {
    let model: EditorModel
    let previews: MacEditedPhotoPreviews

    func body(content: Content) -> some View {
        content.onChange(of: model.completedEditPreview) { _, preview in
            guard let preview else { return }
            previews.accept(record: preview.record, image: preview.image)
        }
    }
}
