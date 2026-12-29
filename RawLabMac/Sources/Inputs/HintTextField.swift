import RawLabKit
import SwiftUI

/// 占位文字点进去就消失的输入框，免得占位被当成已经填好、要先删掉的内容。
/// 占位要走 `prompt`：把网址直接写成 `TextField` 的标题，SwiftUI 会把它当链接染成蓝色。
struct HintTextField: View {
    let title: String
    let hint: String
    @Binding var text: String
    var isSecure = false

    @FocusState private var isFocused: Bool

    static func example(_ value: String) -> String { L10n.format("例如 %@", value) }

    var body: some View {
        let prompt = Text(verbatim: isFocused ? "" : hint)
        Group {
            if isSecure {
                SecureField(title, text: $text, prompt: prompt)
            } else {
                TextField(title, text: $text, prompt: prompt)
            }
        }
        .textFieldStyle(.roundedBorder)
        .focused($isFocused)
    }
}
