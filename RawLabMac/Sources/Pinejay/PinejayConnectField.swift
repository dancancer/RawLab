import RawLabKit
import SwiftUI

/// 连接松鸦用的输入框：占位文字点进去就消失，免得被当成已经填好、要先删掉的内容。
struct PinejayConnectField: View {
    /// 示例地址要走 `prompt`：直接写成 `TextField` 的标题，SwiftUI 会把网址当链接染成蓝色。
    static var addressHint: String { L10n.format("例如 %@", "http://192.168.1.10:8686") }

    let title: String
    let hint: String
    @Binding var text: String
    var isSecure = false

    @FocusState private var isFocused: Bool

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
