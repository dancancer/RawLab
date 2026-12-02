import RawLabKit
import RawLabNative
import SwiftUI

struct MacAnalogLicenseSheet: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: EditorModel

    @State private var tokenInput = ""
    @State private var feedbackMessage: String?
    @State private var feedbackIsError = false

    private var status: AnalogLicenseStatus {
        let _ = model.analogLicenseVersion
        return AnalogBridge.licenseStatus()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Label(L10n.text("RawLab Analog 离线授权"), systemImage: "film.stack")
                    .font(.headline)
                Spacer()
                Text(status.licensed ? L10n.text("Pro 已激活") : L10n.text("免费体验版"))
                    .font(.caption.weight(.semibold))
                    .padding(.horizontal, 8)
                    .padding(.vertical, 3)
                    .background(
                        status.licensed ? Color.green.opacity(0.18) : Color.yellow.opacity(0.18),
                        in: Capsule()
                    )
                    .foregroundStyle(status.licensed ? Color.green : Color.yellow)
            }

            if status.licensed {
                VStack(alignment: .leading, spacing: 6) {
                    labeledRow(L10n.text("版本"), value: "RawLab Analog Pro (v\(status.maxMajor).x)")
                    if !status.uid.isEmpty {
                        labeledRow(L10n.text("授权编号"), value: status.uid)
                    }
                    if let exp = status.expiresAt {
                        let date = Date(timeIntervalSince1970: TimeInterval(exp))
                        labeledRow(L10n.text("有效期至"), value: DateFormatter.localizedString(from: date, dateStyle: .medium, timeStyle: .none))
                    } else {
                        labeledRow(L10n.text("授权类型"), value: L10n.text("永久离线授权"))
                    }
                }
                .padding(10)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.green.opacity(0.08), in: RoundedRectangle(cornerRadius: 8))
            } else {
                Text(L10n.text("免费体验版包含 Black Pro-Mist 1/4、Glimmer Glass 1、Portra 160 与 Tri-X 400 的无限制导出，其余全部 50 款柔光镜与 18 款胶卷均支持实时预览。粘贴您的 Ed25519 离线授权码（RLA1-...）即可本地解锁全量导出，无需联网。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }

            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text("授权码（RLA1-...）"))
                    .font(.caption.weight(.medium))
                    .foregroundStyle(.secondary)
                TextEditor(text: $tokenInput)
                    .font(.system(.caption, design: .monospaced))
                    .frame(height: 68)
                    .overlay(RoundedRectangle(cornerRadius: 6).stroke(Color.secondary.opacity(0.3)))
                    .accessibilityIdentifier("analog.license.input")
            }

            if let feedbackMessage {
                Text(feedbackMessage)
                    .font(.caption)
                    .foregroundStyle(feedbackIsError ? Color.red : Color.green)
                    .accessibilityIdentifier("analog.license.feedback")
            }

            HStack {
                if status.licensed {
                    Button(L10n.text("移除当前授权"), role: .destructive) {
                        AnalogBridge.clearLicense()
                        model.analogLicenseVersion &+= 1
                        feedbackIsError = false
                        feedbackMessage = L10n.text("已移除授权，恢复为免费体验版。")
                    }
                    .accessibilityIdentifier("analog.license.clear")
                }
                Spacer()
                Button(L10n.text("关闭")) { dismiss() }
                    .keyboardShortcut(.cancelAction)
                Button(L10n.text("离线激活")) { activate() }
                    .keyboardShortcut(.defaultAction)
                    .disabled(tokenInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    .accessibilityIdentifier("analog.license.activate")
            }
        }
        .padding(20)
        .frame(width: 480)
    }

    private func labeledRow(_ label: String, value: String) -> some View {
        HStack {
            Text(label).font(.caption).foregroundStyle(.secondary).frame(width: 72, alignment: .leading)
            Text(value).font(.caption.monospaced()).textSelection(.enabled)
        }
    }

    private func activate() {
        let result = AnalogBridge.activateLicense(tokenInput)
        model.analogLicenseVersion &+= 1
        if result.ok {
            feedbackIsError = false
            feedbackMessage = L10n.text("授权验证通过，已解锁全部 RawLab Analog Pro 导出功能。")
            tokenInput = ""
        } else {
            feedbackIsError = true
            switch result.status.reason {
            case "expired":
                feedbackMessage = L10n.text("此授权码已过期。")
            case "version_unsupported":
                feedbackMessage = L10n.text("此授权码不支持当前主版本。")
            case "invalid_signature":
                feedbackMessage = L10n.text("授权码签名校验失败，请检查是否完整复制。")
            default:
                feedbackMessage = L10n.text("授权码格式无效，应以 RLA1- 开头。")
            }
        }
    }
}
