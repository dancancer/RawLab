import RawLabKit
import SwiftUI
import UIKit

struct IOSAboutView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.locale) private var localizationLocale
    var showsDismissButton = false
    @State private var showingNotices = false

    private var currentVersion: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "unknown"
    }

    private static func resolveBundleIcon(bundle: Bundle = .main) -> UIImage? {
        for key in ["CFBundleIcons", "CFBundleIcons~ipad"] {
            if let icons = bundle.infoDictionary?[key] as? [String: Any],
               let primary = icons["CFBundlePrimaryIcon"] as? [String: Any] {
                if let files = primary["CFBundleIconFiles"] as? [String],
                   let iconName = files.last,
                   let image = UIImage(named: iconName, in: bundle, compatibleWith: nil) {
                    return image
                }
                if let iconName = primary["CFBundleIconName"] as? String,
                   let image = UIImage(named: iconName, in: bundle, compatibleWith: nil) {
                    return image
                }
            }
        }
        return UIImage(named: "AppIcon", in: bundle, compatibleWith: nil)
    }

    var body: some View {
        let _ = localizationLocale
        Form {
            Section {
                HStack(spacing: 14) {
                    if let icon = Self.resolveBundleIcon() {
                        Image(uiImage: icon)
                            .resizable()
                            .scaledToFit()
                            .frame(width: 48, height: 48)
                            .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                            .overlay {
                                RoundedRectangle(cornerRadius: 12, style: .continuous)
                                    .strokeBorder(Color.white.opacity(0.12), lineWidth: 0.5)
                            }
                            .accessibilityHidden(true)
                    } else {
                        Text("R")
                            .font(.system(size: 24, weight: .bold, design: .rounded))
                            .foregroundStyle(.yellow)
                            .frame(width: 48, height: 48)
                            .background(Color(white: 0.14), in: RoundedRectangle(cornerRadius: 12, style: .continuous))
                            .overlay {
                                RoundedRectangle(cornerRadius: 12, style: .continuous)
                                    .strokeBorder(Color.white.opacity(0.12), lineWidth: 1)
                            }
                            .accessibilityHidden(true)
                    }
                    VStack(alignment: .leading, spacing: 4) {
                        Text("RawLab")
                            .font(.headline)
                        Text("v\(currentVersion)")
                            .font(.subheadline.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }
                .padding(.vertical, 4)
            }

            Section {
                Link(destination: URL(string: "https://github.com/dancancer/RawLab")!) {
                    HStack {
                        Label(L10n.text("GitHub 仓库"), systemImage: "chevron.left.forwardslash.chevron.right")
                        Spacer()
                        Image(systemName: "arrow.up.right")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                }
                .accessibilityIdentifier("about.github")

                Link(destination: URL(string: "https://www.xiaohongshu.com/user/profile/6474b1560000000010037c8e")!) {
                    HStack {
                        Label(L10n.text("作者的小红书主页"), systemImage: "person.crop.circle")
                        Spacer()
                        Image(systemName: "arrow.up.right")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                }
                .accessibilityIdentifier("about.xiaohongshu")

                Button {
                    showingNotices = true
                } label: {
                    HStack {
                        Label(L10n.text("第三方开源声明"), systemImage: "doc.text")
                        Spacer()
                        Image(systemName: "chevron.right")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                }
                .accessibilityIdentifier("about.notices")
            }
        }
        .navigationTitle(L10n.text("关于 RawLab"))
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            if showsDismissButton {
                ToolbarItem(placement: .confirmationAction) {
                    Button(L10n.text("完成")) { dismiss() }
                        .accessibilityIdentifier("about.done")
                }
            }
        }
        .sheet(isPresented: $showingNotices) {
            NavigationStack {
                IOSThirdPartyNoticesView()
            }
        }
    }
}

struct IOSThirdPartyNoticesView: View {
    @Environment(\.dismiss) private var dismiss
    @State private var text = Self.loadNotices()

    static func loadNotices() -> String {
        var candidates: [URL] = []
        if let fw = Bundle.main.privateFrameworksPath {
            let fwURL = URL(fileURLWithPath: fw)
                .appendingPathComponent("sony2fuji.framework/Licenses/ThirdPartyNotices.md")
            candidates.append(fwURL)
        }
        if let fwBundle = Bundle(identifier: "com.sony2fuji.lib"),
           let url = fwBundle.url(forResource: "ThirdPartyNotices", withExtension: "md", subdirectory: "Licenses") {
            candidates.append(url)
        }
        if let mainURL = Bundle.main.url(forResource: "ThirdPartyNotices", withExtension: "md") {
            candidates.append(mainURL)
        }
        for url in candidates {
            if let content = try? String(contentsOf: url, encoding: .utf8), !content.isEmpty {
                return content
            }
        }
        return ""
    }

    var body: some View {
        ScrollView {
            Text(text)
                .font(.caption.monospaced())
                .textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(16)
        }
        .navigationTitle(L10n.text("第三方开源声明"))
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .confirmationAction) {
                Button(L10n.text("关闭")) { dismiss() }
                    .accessibilityIdentifier("notices.close")
            }
        }
        .accessibilityIdentifier("notices.sheet")
    }
}
