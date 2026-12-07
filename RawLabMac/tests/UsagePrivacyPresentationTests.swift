import RawLabKit
import AppKit
import SwiftUI

@main struct UsagePrivacyPresentationTests {
    @MainActor static func main() throws {
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        let suite = "rawlab-usage-ui-\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }

        // 1. Validate compact slim AboutView
        let aboutView = NSHostingView(rootView: AboutView(currentVersion: "0.5.0"))
        let aboutSize = aboutView.fittingSize
        guard aboutSize.width >= 360, aboutSize.height > 150, aboutSize.height < 320 else {
            fputs("FAIL: AboutView unexpected fittingSize \(aboutSize)\n", stderr)
            throw CocoaError(.validationMissingMandatoryProperty)
        }
        let aboutWindow = NSWindow(
            contentRect: NSRect(origin: .zero, size: aboutSize),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        aboutWindow.isReleasedWhenClosed = false
        defer { aboutWindow.contentView = nil; aboutWindow.close() }
        aboutWindow.contentView = aboutView
        aboutWindow.appearance = NSAppearance(named: .darkAqua)
        RunLoop.main.run(until: Date().addingTimeInterval(0.25))
        aboutView.layoutSubtreeIfNeeded()
        guard let aboutBitmap = aboutView.bitmapImageRepForCachingDisplay(in: aboutView.bounds) else {
            throw CocoaError(.fileWriteUnknown)
        }
        aboutView.cacheDisplay(in: aboutView.bounds, to: aboutBitmap)
        guard aboutBitmap.representation(using: .png, properties: [:]) != nil else {
            throw CocoaError(.fileWriteUnknown)
        }
        guard !aboutWindow.isVisible else {
            throw CocoaError(.validationMissingMandatoryProperty)
        }

        // 2. Validate MacPrivacyAndDiagnosticsSettingsSection
        let privacyView = NSHostingView(
            rootView: MacPrivacyAndDiagnosticsSettingsSection()
                .padding(24)
                .frame(width: 520)
                .fixedSize(horizontal: false, vertical: true)
        )
        let privacySize = privacyView.fittingSize
        guard privacySize.width >= 440, privacySize.height > 220, privacySize.height < 850 else {
            fputs("FAIL: MacPrivacyAndDiagnosticsSettingsSection unexpected fittingSize \(privacySize)\n", stderr)
            throw CocoaError(.validationMissingMandatoryProperty)
        }
        let privacyWindow = NSWindow(
            contentRect: NSRect(origin: .zero, size: privacySize),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        privacyWindow.isReleasedWhenClosed = false
        defer { privacyWindow.contentView = nil; privacyWindow.close() }
        privacyWindow.contentView = privacyView
        privacyWindow.appearance = NSAppearance(named: .darkAqua)
        RunLoop.main.run(until: Date().addingTimeInterval(0.35))
        privacyView.layoutSubtreeIfNeeded()
        guard let bitmap = privacyView.bitmapImageRepForCachingDisplay(in: privacyView.bounds) else {
            throw CocoaError(.fileWriteUnknown)
        }
        privacyView.cacheDisplay(in: privacyView.bounds, to: bitmap)
        guard let pngData = bitmap.representation(using: .png, properties: [:]), !pngData.isEmpty else {
            throw CocoaError(.fileWriteUnknown)
        }
        if CommandLine.arguments.count > 1 {
            try pngData.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))
        }
        guard !UsageAnalytics.shared.isAvailable else { throw CocoaError(.featureUnsupported) }
        guard !privacyWindow.isVisible else { throw CocoaError(.validationMissingMandatoryProperty) }
        print("PASS: slim AboutView \(Int(aboutSize.width))x\(Int(aboutSize.height)) & privacy section \(Int(privacySize.width))x\(Int(privacySize.height)), unavailable by default")
    }
}
