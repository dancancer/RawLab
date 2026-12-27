import AppKit
import RawLabKit
import SwiftUI

/// 设置页：松鸦图库连接与状态管理。
struct MacPinejaySettingsTab: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    weak var model: EditorModel?

    @State private var urlInput = ""
    @State private var passwordInput = ""
    @State private var confirmingDisconnect = false

    var body: some View {
        let _ = localizationLocale
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                VStack(alignment: .leading, spacing: 12) {
                    HStack {
                        Text(L10n.text("松鸦图库"))
                            .font(.headline)
                        Spacer()
                        statusBadge
                    }

                    if pinejay.connection.isConnected {
                        connectedDetails
                    } else {
                        connectForm
                    }
                }
                .padding(16)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
                .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Color(nsColor: .separatorColor), lineWidth: 1) }

                if pinejay.connection.isConnected {
                    PinejayImportView(pinejay: pinejay, state: pinejay.localImport)
                }
                MacPinejayCacheSettingsCard(pinejay: pinejay)
            }
            .padding(20)
        }
        .onAppear {
            if urlInput.isEmpty { urlInput = pinejay.connection.serverURLString }
            Task { await pinejay.refreshCacheStats() }
        }
    }

    private var connectedDetails: some View {
        VStack(alignment: .leading, spacing: 12) {
            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text(L10n.text("服务地址")).foregroundStyle(.secondary)
                    Spacer()
                    Text(pinejay.connection.serverURLString)
                        .font(.callout.monospacedDigit())
                        .textSelection(.enabled)
                }
                HStack {
                    Text(L10n.text("图库编号")).foregroundStyle(.secondary)
                    Spacer()
                    Text(String(pinejay.connection.libraryID.prefix(12)))
                        .font(.callout.monospacedDigit())
                }
                if pinejay.connection.lastPhotoCount > 0 {
                    HStack {
                        Text(L10n.text("照片数")).foregroundStyle(.secondary)
                        Spacer()
                        Text(L10n.format("%@ 张", String(pinejay.connection.lastPhotoCount)))
                            .font(.callout.monospacedDigit())
                    }
                }
            }
            .font(.callout)

            Divider()

            VStack(alignment: .leading, spacing: 4) {
                Toggle(L10n.text("把修好的全尺寸图传回松鸦"), isOn: Binding(
                    get: { pinejay.connection.sendsFullSizeRender },
                    set: { pinejay.connection.sendsFullSizeRender = $0 }
                ))
                    .accessibilityIdentifier("settings.pinejay.fullSizeRender")
                Text(L10n.text("关掉后只传长边 2048 的图，松鸦里仍能看到修好的样子。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Divider()

            HStack {
                Text(L10n.text("访问令牌已保存在本机钥匙串中，不保存密码。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Spacer()
                Button(L10n.text("断开连接"), role: .destructive) {
                    if pinejay.pendingSyncCount > 0 {
                        confirmingDisconnect = true
                    } else {
                        pinejay.disconnect(clearingRemoteSelectionIn: model)
                        passwordInput = ""
                    }
                }
                .accessibilityIdentifier("settings.pinejay.disconnect")
                .alert(L10n.text("还有修改未同步"), isPresented: $confirmingDisconnect) {
                    Button(L10n.text("仍然断开"), role: .destructive) {
                        pinejay.disconnect(clearingRemoteSelectionIn: model)
                        passwordInput = ""
                    }
                    Button(L10n.text("取消"), role: .cancel) {}
                } message: {
                    Text(L10n.format(
                        "还有 %@ 张照片的修改还没同步到松鸦，断开后会留在这台 Mac 上，下次重连同一个松鸦时会继续发送。",
                        String(pinejay.pendingSyncCount)
                    ))
                }
            }
        }
    }

    private var connectForm: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(L10n.text("连接局域网或本机松鸦服务（支持 http:// 与 https://）。桌面版松鸦暂不支持。"))
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 10) {
                GridRow {
                    Text(L10n.text("地址"))
                        .foregroundStyle(.secondary)
                    TextField("http://192.168.1.10:8080", text: $urlInput)
                        .textFieldStyle(.roundedBorder)
                        .accessibilityIdentifier("settings.pinejay.url")
                }
                GridRow {
                    Text(L10n.text("密码"))
                        .foregroundStyle(.secondary)
                    SecureField(L10n.text("请输入松鸦密码"), text: $passwordInput)
                        .textFieldStyle(.roundedBorder)
                        .onSubmit { connect() }
                        .accessibilityIdentifier("settings.pinejay.password")
                }
            }

            if let err = pinejay.connectionError {
                Text(err)
                    .font(.callout)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("settings.pinejay.error")
            }

            HStack {
                Text(L10n.text("令牌将存放在 macOS 钥匙串，密码不落盘。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Spacer()
                Button {
                    connect()
                } label: {
                    HStack(spacing: 6) {
                        if pinejay.connecting { ProgressView().controlSize(.mini) }
                        Text(L10n.text(pinejay.connecting ? "正在连接…" : "连接"))
                    }
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .disabled(pinejay.connecting || urlInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                .accessibilityIdentifier("settings.pinejay.connect")
            }
        }
    }

    @ViewBuilder
    private var statusBadge: some View {
        if pinejay.connection.isConnected {
            Text(L10n.text("已连接"))
                .font(.caption.weight(.medium))
                .foregroundStyle(.yellow)
                .padding(.horizontal, 8)
                .padding(.vertical, 2)
                .background(Color.yellow.opacity(0.14), in: RoundedRectangle(cornerRadius: 4))
        } else if pinejay.connection.sessionExpired {
            Text(L10n.text("登录已失效"))
                .font(.caption.weight(.medium))
                .foregroundStyle(.red)
                .padding(.horizontal, 8)
                .padding(.vertical, 2)
                .background(Color.red.opacity(0.14), in: RoundedRectangle(cornerRadius: 4))
        } else {
            Text(L10n.text("未连接"))
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }

    private func connect() {
        let pwd = passwordInput
        passwordInput = ""
        Task { _ = await pinejay.connect(serverURL: urlInput, password: pwd) }
    }
}

/// 设置页「存储与缓存」中的松鸦原图缓存卡片。
struct MacPinejayCacheSettingsCard: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @State private var clearing = false
    @State private var clearedCount: Int?

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    Text(L10n.text("松鸦原图缓存"))
                        .font(.headline)
                    Text(L10n.format(
                        "%@ · %@ 张（受保护 %@ 张）",
                        PinejaySidebarView.formatBytes(pinejay.cacheStats.totalBytes),
                        String(pinejay.cacheStats.fileCount),
                        String(pinejay.cacheStats.protectedCount)
                    ))
                    .font(.callout.monospacedDigit())
                    .foregroundStyle(.secondary)
                    .accessibilityIdentifier("settings.pinejay.cache.stats")
                }
                Spacer()
                Button(L10n.text("清理可回收缓存")) {
                    clearing = true
                    Task {
                        clearedCount = await pinejay.clearEvictableCache()
                        clearing = false
                    }
                }
                .disabled(clearing)
                .accessibilityIdentifier("settings.pinejay.cache.clear")
            }

            Picker(L10n.text("缓存容量上限"), selection: Binding(
                get: { pinejay.connection.cacheLimitGB },
                set: { pinejay.updateCacheLimit($0) }
            )) {
                ForEach(PinejayCacheLimitGB.allCases) { option in
                    Text(option.label).tag(option)
                }
            }
            .pickerStyle(.segmented)
            .accessibilityIdentifier("settings.pinejay.cache.limit")

            if let clearedCount {
                Text(L10n.format("已清理 %@ 项未受保护的原图缓存。", String(clearedCount)))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Text(L10n.text("达到上限时优先清理最久未访问的原图；正在查看以及等待同步到松鸦的原图不会被删除。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
        .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Color(nsColor: .separatorColor), lineWidth: 1) }
        .onAppear {
            Task { await pinejay.refreshCacheStats() }
        }
    }
}
