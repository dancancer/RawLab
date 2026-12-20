import AppKit
import RawLabKit
import SwiftUI
import UniformTypeIdentifiers

enum DarkroomSkillFilePicker {
    @MainActor
    static func pickMarkdownFile() -> String? {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        var types: [UTType] = [.plainText]
        if let mdType = UTType(filenameExtension: "md") {
            types.insert(mdType, at: 0)
        }
        if let markdownType = UTType(filenameExtension: "markdown") {
            types.append(markdownType)
        }
        panel.allowedContentTypes = types
        panel.title = L10n.text("自定义技能文件")
        return panel.runModal() == .OK ? panel.url?.path : nil
    }
}

struct MacAgentSkillSettingsSection: View {
    @Bindable var settings: DarkroomAgentSettingsStore

    private var activeSkillDisplayName: String {
        let path = settings.customSkillPath.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !path.isEmpty else {
            return L10n.text("未挂载自定义技能（使用内置暗房知识库）")
        }
        return URL(fileURLWithPath: path).lastPathComponent
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(L10n.text("调色技能与知识库"))
                .font(.callout.weight(.semibold))

            Text(L10n.text("内置 B→S→H 影调与色彩知识库，可按场景切换流派或挂载本地 Markdown 技能文件指导调色。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Picker(L10n.text("调色技能"), selection: $settings.skillProfile) {
                ForEach(DarkroomSkillProfile.allCases) { profile in
                    Text(profile.localizedTitle).tag(profile)
                }
            }
            .pickerStyle(.menu)
            .accessibilityIdentifier("settings.agent.skillPicker")

            Divider()

            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text("自定义技能文件"))
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.secondary)

                Text(activeSkillDisplayName)
                    .font(.caption)
                    .foregroundStyle(settings.customSkillPath.isEmpty ? .secondary : .primary)
                    .lineLimit(1)
                    .truncationMode(.middle)

                HStack(spacing: 8) {
                    Button(L10n.text("选择技能 (.md)…")) {
                        if let path = DarkroomSkillFilePicker.pickMarkdownFile() {
                            settings.customSkillPath = path
                        }
                    }
                    .controlSize(.small)
                    .accessibilityIdentifier("settings.agent.chooseSkillButton")

                    if !settings.customSkillPath.isEmpty {
                        Button(L10n.text("移除自定义技能"), role: .destructive) {
                            settings.customSkillPath = ""
                        }
                        .controlSize(.small)
                        .accessibilityIdentifier("settings.agent.clearSkillButton")
                    }
                }
            }
        }
    }
}
