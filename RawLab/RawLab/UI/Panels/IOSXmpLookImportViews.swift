import RawLabKit
import RawLabNative
import SwiftUI

struct IOSXmpEnhancedProfileImportView: View {
    let source: URL
    let conversion: XmpEnhancedProfileConversion
    let finish: (Bool) -> Void

    @State private var skippedExpanded = true

    private var report: XmpImportReport { conversion.report }
    private var warnings: [String] { report.localizedWarnings }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    HStack(alignment: .top, spacing: 12) {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(conversion.displayName)
                                .font(.headline)
                                .fixedSize(horizontal: false, vertical: true)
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
                        HStack(spacing: 4) {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .foregroundStyle(.yellow)
                            Text(L10n.text("近似基础 · 未验证"))
                                .font(.caption.weight(.semibold))
                                .foregroundStyle(.yellow)
                        }
                        .fixedSize()
                        .padding(.horizontal, 8)
                        .padding(.vertical, 4)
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
                    Text(L10n.text("Adobe Enhanced Profile 将转换为基于 RawLab 中性显影（sRGB）的 LUT 外观，视觉效果可能与 Camera Raw / Lightroom 存在差异。"))
                        .font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                    Text(L10n.text("导入后将保存至 RawLab 外观库，与原 XMP 文件完全脱离；不会向原文件或照片目录写入任何 sidecar 文件。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                if !warnings.isEmpty {
                    Section {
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
                    .accessibilityIdentifier("xmpLook.warnings")
                }

                if !report.skippedItems.isEmpty {
                    Section {
                        DisclosureGroup(
                            L10n.format("已忽略 / 不支持项（%@ 项）", String(report.skippedItems.count)),
                            isExpanded: $skippedExpanded
                        ) {
                            ForEach(report.skippedItems) { item in
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(item.key)
                                        .font(.callout.weight(.medium))
                                    Text(item.localizedReason)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                        .fixedSize(horizontal: false, vertical: true)
                                }
                                .padding(.vertical, 2)
                            }
                        }
                    }
                    .accessibilityIdentifier("xmpLook.skipped")
                }
            }
            .navigationTitle(L10n.text("导入 Enhanced Profile 外观"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(L10n.text("取消")) { finish(false) }
                        .accessibilityIdentifier("xmpLook.cancel")
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button(L10n.text("导入外观")) { finish(true) }
                        .accessibilityIdentifier("xmpLook.confirm")
                }
            }
        }
        .preferredColorScheme(.dark)
        .tint(.yellow)
    }
}

struct IOSXmpParametricLookRoutingView: View {
    let source: URL
    let inspection: XmpInspectionResult
    let finish: (Bool) -> Void

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    HStack(alignment: .top, spacing: 10) {
                        Image(systemName: "slider.horizontal.3")
                            .font(.title3)
                            .foregroundStyle(.yellow)
                            .padding(.top, 2)
                        Text(L10n.text("此 XMP 文件为参数预设，不含 LUT 查找表"))
                            .font(.headline)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Text(L10n.format("“%@”包含 %@ 项可映射的调色参数（crs:*），但不含 RGBTable 或 LookTable。你可以将其导入「我的预设」，导入后与原文件完全脱离。", source.lastPathComponent, String(inspection.report.mappedFields.count)))
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                Section {
                    Button(L10n.text("导入到我的预设…")) { finish(true) }
                        .accessibilityIdentifier("xmpLookRouting.importPreset")
                }
            }
            .navigationTitle(L10n.text("参数预设 XMP 文件"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(L10n.text("取消")) { finish(false) }
                        .accessibilityIdentifier("xmpLookRouting.cancel")
                }
            }
        }
        .preferredColorScheme(.dark)
        .tint(.yellow)
    }
}
