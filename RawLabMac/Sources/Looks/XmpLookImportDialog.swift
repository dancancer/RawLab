import AppKit
import RawLabKit
import RawLabNative
import SwiftUI

enum XmpLookImportDialog {
    @MainActor
    static func presentEnhancedProfile(
        source: URL,
        conversion: XmpEnhancedProfileConversion,
        finish: @escaping (Bool) -> Void
    ) {
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 540, height: 480),
            styleMask: [.titled, .resizable],
            backing: .buffered,
            defer: false
        )
        window.title = L10n.text("导入 Enhanced Profile 外观")
        window.minSize = NSSize(width: 480, height: 380)
        window.isReleasedWhenClosed = false
        let parent = NSApp.mainWindow
        window.contentView = NSHostingView(
            rootView: XmpEnhancedProfileImportView(source: source, conversion: conversion) { accepted in
                if let parent, parent.attachedSheet == window { parent.endSheet(window) }
                window.orderOut(nil)
                window.contentView = nil
                finish(accepted)
            }
        )
        if let parent, parent.attachedSheet == nil { parent.beginSheet(window) }
        else { window.center(); window.makeKeyAndOrderFront(nil) }
    }

    @MainActor
    static func presentParametricRouting(
        source: URL,
        inspection: XmpInspectionResult,
        finish: @escaping (Bool) -> Void
    ) {
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 480, height: 300),
            styleMask: [.titled],
            backing: .buffered,
            defer: false
        )
        window.title = L10n.text("参数预设 XMP 文件")
        window.isReleasedWhenClosed = false
        let parent = NSApp.mainWindow
        window.contentView = NSHostingView(
            rootView: XmpParametricLookRoutingView(source: source, inspection: inspection) { routeToPresets in
                if let parent, parent.attachedSheet == window { parent.endSheet(window) }
                window.orderOut(nil)
                window.contentView = nil
                finish(routeToPresets)
            }
        )
        if let parent, parent.attachedSheet == nil { parent.beginSheet(window) }
        else { window.center(); window.makeKeyAndOrderFront(nil) }
    }
}

struct XmpEnhancedProfileImportView: View {
    let source: URL
    let conversion: XmpEnhancedProfileConversion
    let finish: (Bool) -> Void
    @State private var skippedExpanded = true

    private var report: XmpImportReport { conversion.report }
    private var warnings: [String] { report.localizedWarnings }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(alignment: .top, spacing: 12) {
                VStack(alignment: .leading, spacing: 4) {
                    Text(L10n.text("导入 Enhanced Profile 外观"))
                        .font(.title3.weight(.semibold))
                    Text(conversion.displayName)
                        .font(.headline)
                        .accessibilityIdentifier("xmpLook.profileName")
                    Text(source.lastPathComponent)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    if let copyright = report.copyright, !copyright.isEmpty {
                        Text(copyright)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
                Spacer(minLength: 8)
                HStack(spacing: 5) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundStyle(.yellow)
                    Text(L10n.text("近似基础 · 未验证"))
                        .font(.caption.weight(.semibold))
                        .foregroundStyle(.yellow)
                }
                .fixedSize()
                .padding(.horizontal, 10)
                .padding(.vertical, 5)
                .background(
                    RoundedRectangle(cornerRadius: 6, style: .continuous)
                        .fill(Color.yellow.opacity(0.14))
                )
                .overlay {
                    RoundedRectangle(cornerRadius: 6, style: .continuous)
                        .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
                }
                .accessibilityIdentifier("xmpLook.approximateBadge")
            }

            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text("Adobe Enhanced Profile 将转换为基于 RawLab 中性显影（sRGB）的 LUT 外观，视觉效果可能与 Camera Raw / Lightroom 存在差异。"))
                    .font(.callout)
                    .fixedSize(horizontal: false, vertical: true)
                Text(L10n.text("导入后将保存至 RawLab 外观库，与原 XMP 文件完全脱离；不会向原文件或照片目录写入任何 sidecar 文件。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(12)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.secondary.opacity(0.1), in: RoundedRectangle(cornerRadius: 8))

            if !warnings.isEmpty || !report.skippedItems.isEmpty {
                ScrollView {
                    VStack(alignment: .leading, spacing: 10) {
                        if !warnings.isEmpty {
                            VStack(alignment: .leading, spacing: 6) {
                                ForEach(Array(warnings.enumerated()), id: \.offset) { _, warning in
                                    HStack(alignment: .top, spacing: 8) {
                                        Image(systemName: "exclamationmark.triangle.fill")
                                            .foregroundStyle(.yellow)
                                            .font(.caption)
                                            .padding(.top, 2)
                                        Text(warning)
                                            .font(.callout)
                                            .fixedSize(horizontal: false, vertical: true)
                                    }
                                }
                            }
                            .padding(10)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .background(Color.yellow.opacity(0.1), in: RoundedRectangle(cornerRadius: 8))
                        }
                        if !report.skippedItems.isEmpty {
                            DisclosureGroup(
                                L10n.format("已忽略 / 不支持项（%@ 项）", String(report.skippedItems.count)),
                                isExpanded: $skippedExpanded
                            ) {
                                VStack(alignment: .leading, spacing: 6) {
                                    ForEach(report.skippedItems) { item in
                                        VStack(alignment: .leading, spacing: 2) {
                                            Text(item.key)
                                                .font(.caption.weight(.medium))
                                            Text(item.localizedReason)
                                                .font(.caption)
                                                .foregroundStyle(.secondary)
                                                .fixedSize(horizontal: false, vertical: true)
                                        }
                                        .padding(.vertical, 2)
                                    }
                                }
                                .frame(maxWidth: .infinity, alignment: .leading)
                            }
                            .font(.callout)
                        }
                    }
                }
                .frame(maxHeight: 180)
            }

            Spacer(minLength: 0)

            HStack {
                Button(L10n.text("取消")) { finish(false) }
                    .keyboardShortcut(.cancelAction)
                    .accessibilityIdentifier("xmpLook.cancel")
                Spacer()
                Button(L10n.text("导入外观")) { finish(true) }
                    .buttonStyle(.borderedProminent)
                    .keyboardShortcut(.defaultAction)
                    .accessibilityIdentifier("xmpLook.confirm")
            }
        }
        .padding(24)
        .frame(width: 540)
        .frame(minHeight: 340, maxHeight: 540)
        .tint(.yellow)
    }
}

struct XmpParametricLookRoutingView: View {
    let source: URL
    let inspection: XmpInspectionResult
    let finish: (Bool) -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 10) {
                Image(systemName: "slider.horizontal.3")
                    .font(.title2)
                    .foregroundStyle(.yellow)
                Text(L10n.text("此 XMP 文件为参数预设，不含 LUT 查找表"))
                    .font(.headline)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Text(L10n.format("“%@”包含 %@ 项可映射的调色参数（crs:*），但不含 RGBTable 或 LookTable。你可以将其导入「我的预设」，导入后与原文件完全脱离。", source.lastPathComponent, String(inspection.report.mappedFields.count)))
            .font(.callout)
            .foregroundStyle(.secondary)
            .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
            HStack {
                Button(L10n.text("取消")) { finish(false) }
                    .keyboardShortcut(.cancelAction)
                    .accessibilityIdentifier("xmpLookRouting.cancel")
                Spacer()
                Button(L10n.text("导入到我的预设…")) { finish(true) }
                    .buttonStyle(.borderedProminent)
                    .keyboardShortcut(.defaultAction)
                    .accessibilityIdentifier("xmpLookRouting.importPreset")
            }
        }
        .padding(24)
        .frame(width: 480, height: 260)
        .tint(.yellow)
    }
}
