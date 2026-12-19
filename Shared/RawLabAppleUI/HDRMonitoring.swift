import RawLabKit
#if os(macOS)
import AppKit
#elseif canImport(UIKit)
import UIKit
import UIKit.UIGestureRecognizerSubclass
#endif
import SwiftUI
import UniformTypeIdentifiers

struct HDRMonitoringControls: View {
    @Bindable var state: HDRDisplayState
    var body: some View {
        VStack(alignment:.leading,spacing:6) {
            Picker(L10n.text("预览方式"),selection:$state.mode) {
                Text(L10n.text("自动 HDR")).tag(HDRPreviewMode.automatic)
                Text(L10n.text("SDR 兼容预览")).tag(HDRPreviewMode.sdr)
            }.pickerStyle(.segmented).accessibilityIdentifier("hdr.previewMode")
            Toggle(L10n.text("HDR 假色"),isOn:$state.falseColor).accessibilityIdentifier("hdr.falseColor")
            Text(state.displayFailed ? L10n.text("HDR 显示不可用，当前显示 SDR。") :
                L10n.format("屏幕容量 %@ EV",String(format:"%.2f",log2(max(1,state.headroom)))))
                .font(.caption).foregroundStyle(.secondary).accessibilityIdentifier("hdr.displayStatus")
            if state.displayFailed {
                Button(L10n.text("重试")) { state.retry &+= 1 }.accessibilityIdentifier("hdr.retry")
            }
            if !state.displayFailed && (state.mode == .sdr || state.headroom <= 1) {
                Text(L10n.text("当前显示 SDR 兼容预览。"))
                    .font(.caption).foregroundStyle(.secondary)
            }
            if state.falseColor {
                Text(L10n.text("假色：蓝色为暗部，琥珀色高于参考白，粉色超出屏幕容量。"))
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal:false,vertical:true)
            }
            Text(L10n.text("预览方式不会改变编辑或导出。"))
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal:false,vertical:true)
        }
    }
}

struct HDRRenditionResetPresentation: Equatable {
    let identifier: String
    let title: String
    let isEnabled: Bool

    static func make(settings: HDRRenditionSettings) -> Self {
        Self(identifier: "hdr.rendition.reset",
             title: L10n.text("重置"),
             isEnabled: !settings.isDefault)
    }
}

struct HDRRenditionResetControl: View {
    let presentation: HDRRenditionResetPresentation
    let onReset: () -> Void

    var body: some View {
        Button(presentation.title, action: onReset)
            .buttonStyle(.borderless)
            .disabled(!presentation.isEnabled)
            .accessibilityIdentifier(presentation.identifier)
    }
}

private struct HDRRenditionDoubleTapResetModifier: ViewModifier {
    let enabled: Bool
    let action: () -> Void

    @ViewBuilder func body(content: Content) -> some View {
        if enabled { content.onTapGesture(count: 2, perform: action) }
        else { content }
    }
}

struct HDRRenditionControls: View {
    @Binding var settings: HDRRenditionSettings
    let onEditingChanged: (Bool) -> Void
    let onCancelled: () -> Void
    var voiceOverOverride: Bool? = nil
    #if !os(macOS)
    @Environment(\.accessibilityVoiceOverEnabled) private var accessibilityVoiceOverEnabled
    #endif
    @State private var expanded: Bool
    @State private var editing = false

    init(settings: Binding<HDRRenditionSettings>,
         onEditingChanged: @escaping (Bool) -> Void,
         onCancelled: @escaping () -> Void,
         initiallyExpanded: Bool = false,
         voiceOverOverride: Bool? = nil) {
        self._settings = settings
        self.onEditingChanged = onEditingChanged
        self.onCancelled = onCancelled
        self._expanded = State(initialValue: initiallyExpanded)
        self.voiceOverOverride = voiceOverOverride
    }

    private var isVoiceOverEnabled: Bool {
        if let voiceOverOverride { return voiceOverOverride }
        #if os(macOS)
        return NSWorkspace.shared.isVoiceOverEnabled
        #else
        return accessibilityVoiceOverEnabled
        #endif
    }

    private var allowsDoubleTapReset: Bool {
        Self.allowsDoubleTapReset(voiceOverEnabled: isVoiceOverEnabled)
    }

    var resetPresentation: HDRRenditionResetPresentation {
        HDRRenditionResetPresentation.make(settings: settings)
    }

    static func allowsDoubleTapReset(voiceOverEnabled: Bool) -> Bool {
        !voiceOverEnabled
    }

    @discardableResult
    static func applySingleReset(_ keyPath: WritableKeyPath<HDRRenditionSettings, Double>,
                                 to settings: inout HDRRenditionSettings,
                                 isEditing: Bool) -> Bool {
        guard !isEditing else { return false }
        let baseline = HDRRenditionSettings()[keyPath: keyPath]
        guard settings[keyPath: keyPath] != baseline else { return false }
        settings[keyPath: keyPath] = baseline
        return true
    }

    func reset() {
        settings = HDRRenditionSettings()
    }

    @discardableResult
    func reset(_ keyPath: WritableKeyPath<HDRRenditionSettings, Double>, isEditing: Bool? = nil) -> Bool {
        var next = settings
        guard Self.applySingleReset(keyPath, to: &next, isEditing: isEditing ?? editing) else { return false }
        settings = next
        return true
    }

    var body: some View {
        DisclosureGroup(isExpanded: $expanded) {
            VStack(alignment: .leading, spacing: 8) {
                slider("HDR 亮度上限", value: $settings.peakLimitEV, range: 0...6, step: 0.1, id: "peakLimit",
                       unit: "EV", keyPath: \.peakLimitEV, unlimitedAtZero: true)
                slider("SDR 底图曝光", value: $settings.sdrExposureEV, range: -4...4, step: 0.1, id: "sdrExposure",
                       unit: "EV", keyPath: \.sdrExposureEV)
                slider("SDR 底图对比度", value: $settings.sdrContrast, range: -100...100, step: 1, id: "sdrContrast",
                       unit: "%", keyPath: \.sdrContrast)
                slider("SDR 底图饱和度", value: $settings.sdrSaturation, range: -100...100, step: 1, id: "sdrSaturation",
                       unit: "%", keyPath: \.sdrSaturation)
            }.padding(.top, 6)
                .onDisappear { if editing { editing = false; onCancelled() } }
        } label: {
            HStack {
                Text(L10n.text("HDR 输出与 SDR 底图")).accessibilityIdentifier("hdr.rendition")
                Spacer()
                // 与滑杆共用同一绑定，一次写回四个显示映射参数，进入同一撤销记录。
                HDRRenditionResetControl(presentation: resetPresentation, onReset: reset)
            }
        }
    }

    private func slider(_ title: String, value: Binding<Double>, range: ClosedRange<Double>, step: Double,
                        id: String, unit: String, keyPath: WritableKeyPath<HDRRenditionSettings, Double>,
                        unlimitedAtZero: Bool = false) -> some View {
        let current = value.wrappedValue
        let text = unlimitedAtZero && current == 0 ? L10n.text("不限") :
            String(format: unit == "EV" ? "%+.1f %@" : "%+.0f%@", locale: L10n.locale, current, unit)
        let doubleTapEnabled = allowsDoubleTapReset
        let resetField: () -> Void = { _ = reset(keyPath) }
        return VStack(alignment: .leading, spacing: 3) {
            HStack {
                Text(L10n.text(title))
                Spacer()
                Text(text).monospacedDigit()
            }
            .font(.caption)
            .contentShape(Rectangle())
            .modifier(HDRRenditionDoubleTapResetModifier(enabled: doubleTapEnabled, action: resetField))
            HDRRenditionSlider(
                value: value,
                range: range,
                step: step,
                allowsDoubleTap: doubleTapEnabled,
                accessibilityTitle: L10n.text(title),
                accessibilityValueText: text,
                accessibilityHintText: doubleTapEnabled ? L10n.text("双击名称或轨道恢复默认值。") : "",
                accessibilityIdentifierText: "hdr.rendition.\(id)",
                resetLabel: L10n.text("重置"),
                onEditingChanged: { active in
                    editing = active
                    onEditingChanged(active)
                },
                onCancelled: {
                    editing = false
                    onCancelled()
                },
                onDoubleTapReset: resetField
            )
            .accessibilityLabel(L10n.text(title))
            .accessibilityValue(text)
            .accessibilityAction(named: L10n.text("重置"), resetField)
            .accessibilityHint(doubleTapEnabled ? L10n.text("双击名称或轨道恢复默认值。") : "")
            .accessibilityIdentifier("hdr.rendition.\(id)")
        }
    }
}

enum HDRRenditionSliderMath {
    static func snap(_ raw: Double, to range: ClosedRange<Double>, step: Double) -> Double {
        let clamped = min(max(raw, range.lowerBound), range.upperBound)
        guard step > 0 else { return clamped }
        let steps = ((clamped - range.lowerBound) / step).rounded()
        let inverseStep = (1.0 / step).rounded()
        let stepped: Double
        if inverseStep > 0,
           abs(step * inverseStep - 1.0) < 1e-9,
           abs((range.lowerBound / step).rounded() - range.lowerBound / step) < 1e-9 {
            let baseSteps = (range.lowerBound / step).rounded()
            stepped = (baseSteps + steps) / inverseStep
        } else {
            stepped = range.lowerBound + steps * step
        }
        let result = min(max(stepped, range.lowerBound), range.upperBound)
        return result == 0 ? 0 : result
    }

    static func value(at fraction: CGFloat, in range: ClosedRange<Double>, step: Double) -> Double {
        let clamped = min(max(Double(fraction), 0), 1)
        return snap(range.lowerBound + clamped * (range.upperBound - range.lowerBound), to: range, step: step)
    }
}

struct HDRLookControls: View {
    @Binding var settings: HDRSettings
    let onEditingChanged: (Bool) -> Void
    let onCancelled: () -> Void
    var onResourceRestored: () -> Void = {}
    @State private var choosingFile = false
    @State private var importing = false
    @State private var failed = false
    @State private var editing = false

    private static func bundledSilver(master: Bool, target: HDRSettings) throws -> HDRSettings {
        let look = try HDRLookAssetStore.installHDRSilver()
        if !master {
            var result = target
            result.lookSettings = look
            return result
        }
        guard let recipe = Bundle.main.url(forResource: "HDR Silver Master", withExtension: "json", subdirectory: "BundledLooks/HDR") else {
            throw CocoaError(.fileNoSuchFile)
        }
        let payload = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: Data(contentsOf: recipe))
        guard payload[.hdrLook]?.hdrLookSettings == look else { throw CocoaError(.fileReadCorruptFile) }
        return try HDRAdjustmentTransfer.prepare(payload: payload, target: target)
    }

    private func load(_ apply: @escaping (HDRSettings) throws -> HDRSettings) {
        let before = settings
        let restoring = before.lookSettings.asset().map { !FileManager.default.isReadableFile(atPath: $0.path) } == true
        importing = true; failed = false
        Task { @MainActor in
            defer { importing = false }
            do {
                let result = try await Task.detached { try apply(before) }.value
                if settings == before {
                    settings = result
                    if restoring && result == before { onResourceRestored() }
                }
            } catch { failed = true }
        }
    }

    var body: some View {
        let look = settings.lookSettings
        VStack(alignment: .leading, spacing: 6) {
            Text(look.name ?? "HDR LUT").font(.caption.weight(.medium)).lineLimit(2)
                .accessibilityIdentifier("hdr.look.name")
            HStack {
                Button(L10n.text("导入外观…")) { choosingFile = true }
                    .accessibilityIdentifier("hdr.look.import")
                if look.sha256 != nil {
                    Button(L10n.text("中性")) { settings.lookSettings = HDRLookSettings() }
                        .accessibilityIdentifier("hdr.look.clear")
                }
            }
            HStack {
                Button("HDR Silver") { load { try Self.bundledSilver(master: false, target: $0) } }
                    .accessibilityIdentifier("hdr.look.silver")
                Button("HDR Silver Master") { load { try Self.bundledSilver(master: true, target: $0) } }
                    .accessibilityIdentifier("hdr.look.silver-master")
            }
            if look.sha256 != nil {
                let percent = String(format: "%.0f%%", locale: L10n.locale, look.strength * 100)
                Text(L10n.text("外观强度") + " " + percent).font(.caption).monospacedDigit()
                Slider(value: $settings.lookSettings.strength, in: 0...2, step: 0.01, onEditingChanged: { active in
                    editing = active; onEditingChanged(active)
                }).accessibilityLabel(L10n.text("外观强度")).accessibilityValue(percent)
                    .accessibilityIdentifier("hdr.look.strength")
            }
            if let asset = look.asset(), !FileManager.default.isReadableFile(atPath: asset.path) {
                Text(L10n.text("上次使用的外观不可用，请重新选择或导入外观。"))
                    .font(.caption).foregroundStyle(.secondary).accessibilityIdentifier("hdr.look.missing")
            }
            if failed {
                Text(L10n.text("无法读取外观文件。")).font(.caption).foregroundStyle(.secondary)
                    .accessibilityIdentifier("hdr.look.error")
            }
        }.disabled(importing)
            .fileImporter(isPresented: $choosingFile, allowedContentTypes: [UTType(filenameExtension: "cube") ?? .data]) { result in
                guard let url = try? result.get() else { return }
                load { target in
                    var result = target
                    result.lookSettings = try HDRLookAssetStore.install(url)
                    return result
                }
            }
            .onDisappear { if editing { editing = false; onCancelled() } }
    }
}

struct HDRCameraDevelopmentControls: View {
    let settings: HDRCameraDevelopmentSettings
    let supportsBayerDevelopment: Bool
    let apply: (HDRCameraDevelopmentSettings) -> Void
    let onResourceRestored: () -> Void
    @State private var draft: HDRCameraDevelopmentSettings
    @State private var choosingProfile = false
    @State private var importingProfile = false
    @State private var profileError: String?

    init(settings: HDRCameraDevelopmentSettings, supportsBayerDevelopment: Bool,
         apply: @escaping (HDRCameraDevelopmentSettings) -> Void,
         onResourceRestored: @escaping () -> Void = {}) {
        self.settings = settings
        self.supportsBayerDevelopment = supportsBayerDevelopment
        self.apply = apply
        self.onResourceRestored = onResourceRestored
        _draft = State(initialValue: settings)
    }

    var body: some View {
        DisclosureGroup("HDR RAW") {
            profileControls
            Picker(L10n.text("白平衡模式"), selection: Binding(get: { draft.whiteBalance }, set: { draft.selectWhiteBalance($0) })) {
                Text(L10n.text("相机白平衡（按目标照片）")).tag(HDRCameraDevelopmentSettings.WhiteBalance.asShot)
                Text(L10n.text("自定义")).tag(HDRCameraDevelopmentSettings.WhiteBalance.temperature)
            }
            .accessibilityIdentifier("hdr.camera.wb")
            if draft.whiteBalance == .temperature {
                cameraSlider("色温", value: $draft.temperature, range: 2000...50000, step: 50, unit: " K", id: "temperature")
                cameraSlider("色调", value: $draft.tint, range: -150...150, step: 1, unit: "", id: "tint")
            }
            Picker(L10n.text("曝光基准"), selection: $draft.exposureReference) {
                Text(L10n.text("场景")).tag(HDRCameraDevelopmentSettings.ExposureReference.metadata)
                Text(L10n.text("传感器基准")).tag(HDRCameraDevelopmentSettings.ExposureReference.sensor)
            }.accessibilityIdentifier("hdr.camera.exposure")
            if supportsBayerDevelopment {
                Picker(L10n.text("RAW 降噪"), selection: $draft.fbddLevel) {
                    Text(L10n.text("关闭")).tag(0)
                    Text("FBDD 1").tag(1)
                    Text("FBDD 2").tag(2)
                }.accessibilityIdentifier("hdr.camera.fbdd")
            }
            Toggle(L10n.text("畸变校正"), isOn: $draft.lensDistortion).accessibilityIdentifier("hdr.camera.distortion")
            Toggle(L10n.text("横向色差"), isOn: $draft.lensTCA).accessibilityIdentifier("hdr.camera.tca")
            Toggle(L10n.text("暗角校正"), isOn: $draft.lensVignetting).accessibilityIdentifier("hdr.camera.vignetting")
            Toggle(L10n.text("自动裁切"), isOn: $draft.lensAutoCrop).disabled(!draft.lensActive)
            HStack {
                Button(L10n.text("重置")) { draft = HDRCameraDevelopmentSettings() }.disabled(draft.isDefault)
                Button(L10n.text("应用")) {
                    if !draft.lensActive { draft.lensProfile = nil }
                    apply(draft)
                }.disabled(draft == settings).accessibilityIdentifier("hdr.camera.apply")
            }.buttonStyle(.borderless)
        }.disabled(importingProfile)
            .onChange(of: settings) { _, current in draft = current }
            .fileImporter(isPresented: $choosingProfile, allowedContentTypes: ["dcp", "rlook"].map {
                UTType(filenameExtension: $0, conformingTo: .data) ?? .data
            }) { result in
                guard let url = try? result.get() else { return }
                let restoring = draft == settings && draft.cameraProfile.map {
                    (try? HDRCameraProfileAssetStore.url(for: $0)) == nil
                } == true
                importingProfile = true
                profileError = nil
                Task { @MainActor in
                    defer { importingProfile = false }
                    do {
                        draft.cameraProfile = try await Task.detached { try HDRCameraProfileAssetStore.install(url) }.value
                        if restoring && draft.cameraProfile?.sha256 == settings.cameraProfile?.sha256 { onResourceRestored() }
                    } catch { profileError = error.localizedDescription }
                }
            }
    }

    @ViewBuilder private var profileControls: some View {
        if let profile = draft.cameraProfile {
            LabeledContent(L10n.text("HDR 相机配置"), value: profile.name)
                .accessibilityIdentifier("hdr.camera.profile.name")
        }
        HStack {
            Button(L10n.text("导入相机配置…")) { choosingProfile = true }
                .accessibilityIdentifier("hdr.camera.profile.import")
            if draft.cameraProfile != nil {
                Button(L10n.text("清除相机配置")) { draft.cameraProfile = nil; profileError = nil }
                    .accessibilityIdentifier("hdr.camera.profile.clear")
            }
        }.buttonStyle(.borderless)
        if let profile = draft.cameraProfile, (try? HDRCameraProfileAssetStore.url(for: profile)) == nil {
            Text(L10n.text("找不到 HDR 相机配置，请重新导入。"))
                .font(.caption).foregroundStyle(.secondary).accessibilityIdentifier("hdr.camera.profile.missing")
        }
        if let profileError { Text(profileError).font(.caption).foregroundStyle(.secondary) }
    }

    private func cameraSlider(_ title: String, value: Binding<Double>, range: ClosedRange<Double>,
                              step: Double, unit: String, id: String) -> some View {
        VStack(alignment: .leading, spacing: 3) {
            Text(L10n.text(title) + " " + String(Int(value.wrappedValue.rounded())) + unit).font(.caption)
            Slider(value: value, in: range, step: step)
                .accessibilityLabel(L10n.text(title)).accessibilityIdentifier("hdr.camera.\(id)")
        }
    }
}

struct HDRLuminanceHistogram: View {
    let statistics: HDRStatistics
    let headroom: Double
    var luminanceCursor: Double? = nil
    var body: some View {
        Canvas { context,size in
            let maximum=statistics.bins.max() ?? 1
            let width=size.width/256
            for (index,value) in statistics.bins.enumerated() {
                let height=maximum>0 ? size.height*log1p(value)/log1p(maximum) : 0
                context.fill(Path(CGRect(x:Double(index)*width,y:size.height-height,width:width+0.5,height:height)),
                    with:.color(.white.opacity(0.8)))
            }
            for (position,color,dash) in [(0.5,Color.white,[CGFloat]()),
                (HDRStatistics.position(headroom:headroom),Color.yellow,[CGFloat(3),2])] {
                var line=Path(); line.move(to:CGPoint(x:position*size.width,y:0))
                line.addLine(to:CGPoint(x:position*size.width,y:size.height))
                context.stroke(line,with:.color(.black.opacity(0.9)),style:StrokeStyle(lineWidth:3,dash:dash))
                context.stroke(line,with:.color(color),style:StrokeStyle(lineWidth:1,dash:dash))
            }
            if let cursor = luminanceCursor, cursor.isFinite {
                let x = min(1.0, max(0.0, cursor)) * size.width
                var line = Path()
                line.move(to: CGPoint(x: x, y: 0))
                line.addLine(to: CGPoint(x: x, y: size.height))
                context.stroke(line, with: .color(.black.opacity(0.9)), lineWidth: 3)
                context.stroke(line, with: .color(.cyan), lineWidth: 1.2)
            }
        }.accessibilityLabel(L10n.text("HDR 亮度直方图"))
    }
}
