import RawLabKit
import RawLabNative
import Foundation

struct ManagedLook: Equatable {
    let record: UserLook
    let url: URL
}

enum LookImportFailureReason: Error, Equatable {
    case invalidLook
    case unreadableSource
    case invalidRegistry
    case invalidName
    case missingLook
    case missingColor, missingReference, unsupportedColor, conflictingColor, compatibilityChanged
    case dcp(DCPCompilerError)
    case xmp(XmpImportError)
    case system

    var localizedDescription: String {
        switch self {
        case .invalidLook:
            return LookLibraryError.invalidLook.localizedDescription
        case .unreadableSource:
            return LookLibraryError.unreadableSource.localizedDescription
        case .invalidRegistry:
            return LookLibraryError.invalidRegistry.localizedDescription
        case .invalidName:
            return LookLibraryError.invalidName.localizedDescription
        case .missingLook:
            return LookLibraryError.missingLook.localizedDescription
        case .missingColor: return LookLibraryError.missingColor.localizedDescription
        case .missingReference: return LookLibraryError.missingReference.localizedDescription
        case .unsupportedColor: return LookLibraryError.unsupportedColor.localizedDescription
        case .conflictingColor: return LookLibraryError.conflictingColor.localizedDescription
        case .compatibilityChanged: return LookLibraryError.compatibilityChanged.localizedDescription
        case .dcp(let error):
            return error.localizedDescription
        case .xmp(let error):
            return error.localizedDescription
        case .system:
            return L10n.text("无法读取外观文件。")
        }
    }
}

struct LookImportFailure: Equatable {
    let fileName: String
    let reason: LookImportFailureReason
}

struct LookImportBatchResult: Equatable {
    let imported: [ManagedLook]
    let failures: [LookImportFailure]
    let routedPresetDrafts: [XmpPresetImportDraft]

    init(imported: [ManagedLook], failures: [LookImportFailure], routedPresetDrafts: [XmpPresetImportDraft] = []) {
        self.imported = imported
        self.failures = failures
        self.routedPresetDrafts = routedPresetDrafts
    }
}

enum LookImportDecision: Equatable {
    case preserve(String?)
    case select(String)
}

enum LookImportSelection {
    static func decision(previousID: String?, imported: [ManagedLook]) -> LookImportDecision {
        guard let id = imported.last?.record.id else { return .preserve(previousID) }
        return .select(id)
    }
}

struct LookLibrarySnapshot {
    let looks: [ManagedLook]
    let unreadableLooks: [LookLibrary.UnreadableLook]
}

final class LookImportCoordinator {
    typealias Delivery = (@escaping () -> Void) -> Void
    typealias CompatibilityPrompt = (URL, LUTCompatibility, @escaping (LUTCompatibility?) -> Void) -> Void
    typealias DCPOptionsPrompt = (URL, DCPCompilerError, @escaping (DCPImportOptions?) -> Void) -> Void
    typealias XmpLookPrompt = (URL, XmpEnhancedProfileConversion, @escaping (Bool) -> Void) -> Void
    typealias XmpParametricRoutePrompt = (URL, XmpInspectionResult, @escaping (Bool) -> Void) -> Void

    private enum DCPResolution {
        case cancelled
        case imported(ManagedLook)
        case failed(LookImportFailureReason)
    }

    private let queue: DispatchQueue
    private let directory: URL
    private let delivery: Delivery
    private var library: LookLibrary?

    init(directory: URL = LookLibrary.defaultDirectory,
         delivery: @escaping Delivery = { DispatchQueue.main.async(execute: $0) }) {
        self.queue = DispatchQueue(label: "com.rawlab.look-library", qos: .userInitiated)
        self.directory = directory
        self.delivery = delivery
    }

    func load(completion: @escaping (Result<LookLibrarySnapshot, LookImportFailureReason>) -> Void) {
        queue.async {
            do {
                let library = try self.ensureLibrary()
                let snapshot = LookLibrarySnapshot(
                    looks: library.looks.map { ManagedLook(record: $0, url: library.url(for: $0)) },
                    unreadableLooks: library.unreadableLooks)
                self.deliver { completion(.success(snapshot)) }
            } catch {
                self.deliver { completion(.failure(Self.reason(for: error))) }
            }
        }
    }

    func importLooks(from sources: [URL], compatibilityPrompt: CompatibilityPrompt? = nil,
                     dcpOptionsPrompt: DCPOptionsPrompt? = nil,
                     xmpLookPrompt: XmpLookPrompt? = nil,
                     xmpParametricRoutePrompt: XmpParametricRoutePrompt? = nil,
                     completion: @escaping (LookImportBatchResult) -> Void) {
        queue.async {
            guard !sources.isEmpty else {
                self.deliver { completion(LookImportBatchResult(imported: [], failures: [])) }
                return
            }

            guard let library = try? self.ensureLibrary() else {
                let failures = sources.map {
                    LookImportFailure(fileName: $0.lastPathComponent, reason: .invalidRegistry)
                }
                self.deliver { completion(LookImportBatchResult(imported: [], failures: failures)) }
                return
            }

            self.importNext(sources, index: 0, library: library, prompt: compatibilityPrompt,
                            dcpPrompt: dcpOptionsPrompt,
                            xmpLookPrompt: xmpLookPrompt,
                            xmpParametricRoutePrompt: xmpParametricRoutePrompt,
                            imported: [], failures: [], routedPresetDrafts: [], completion: completion)
        }
    }

    private func importNext(_ sources: [URL], index: Int, library: LookLibrary, prompt: CompatibilityPrompt?,
                            dcpPrompt: DCPOptionsPrompt?,
                            xmpLookPrompt: XmpLookPrompt?,
                            xmpParametricRoutePrompt: XmpParametricRoutePrompt?,
                            imported: [ManagedLook], failures: [LookImportFailure],
                            routedPresetDrafts: [XmpPresetImportDraft],
                            completion: @escaping (LookImportBatchResult) -> Void) {
        guard index < sources.count else {
            deliver { completion(.init(imported: imported, failures: failures, routedPresetDrafts: routedPresetDrafts)) }; return
        }
        let source = sources[index]
        let access = source.startAccessingSecurityScopedResource()
        var nextImported = imported
        var nextFailures = failures
        let nextRoutedPresetDrafts = routedPresetDrafts
        do {
            if source.pathExtension.lowercased() == "xmp" {
                let backend = RawLabCoreBackends.xmpImport
                let inspection = try (backend?.inspectFile(at: source) ?? XmpImportNative.inspect(fileAt: source))
                switch inspection.report.kind {
                case .enhancedProfile:
                    let conversion = try (backend?.convertEnhancedProfileFile(at: source) ?? XmpImportNative.convertEnhancedProfile(fileAt: source))
                    guard let xmpLookPrompt else {
                        throw LookLibraryError.missingReference
                    }
                    deliver {
                        xmpLookPrompt(source, conversion) { confirmed in
                            self.queue.async {
                                var resolved = imported
                                var rejected = failures
                                if confirmed {
                                    do {
                                        let record = try library.importEnhancedProfileXmp(from: source, conversion: conversion, confirmed: true)
                                        resolved.append(.init(record: record, url: library.url(for: record)))
                                    } catch {
                                        rejected.append(.init(fileName: source.lastPathComponent, reason: Self.reason(for: error)))
                                    }
                                }
                                if access { source.stopAccessingSecurityScopedResource() }
                                self.importNext(sources, index: index + 1, library: library, prompt: prompt,
                                                dcpPrompt: dcpPrompt, xmpLookPrompt: xmpLookPrompt,
                                                xmpParametricRoutePrompt: xmpParametricRoutePrompt,
                                                imported: resolved, failures: rejected,
                                                routedPresetDrafts: nextRoutedPresetDrafts, completion: completion)
                            }
                        }
                    }
                    return
                case .parametricPreset:
                    guard inspection.report.presetPayload != nil else {
                        throw XmpImportError.nothingMappable
                    }
                    guard let xmpParametricRoutePrompt else {
                        throw XmpImportError.notEnhancedProfile
                    }
                    deliver {
                        xmpParametricRoutePrompt(source, inspection) { routeToPresets in
                            self.queue.async {
                                var updatedRouted = routedPresetDrafts
                                if routeToPresets {
                                    updatedRouted.append(XmpPresetImportDraft(sourceURL: source, inspection: inspection))
                                }
                                if access { source.stopAccessingSecurityScopedResource() }
                                self.importNext(sources, index: index + 1, library: library, prompt: prompt,
                                                dcpPrompt: dcpPrompt, xmpLookPrompt: xmpLookPrompt,
                                                xmpParametricRoutePrompt: xmpParametricRoutePrompt,
                                                imported: imported, failures: failures,
                                                routedPresetDrafts: updatedRouted, completion: completion)
                            }
                        }
                    }
                    return
                case .unknown:
                    throw XmpImportError.nothingMappable
                }
            }
            let record = try library.importLook(from: source)
            nextImported.append(.init(record: record, url: library.url(for: record)))
        } catch {
            if (error as? LookLibraryError)?.needsCompatibility == true,
               let prompt, let draft = try? LUTCompatibility.inspect(source) {
                deliver {
                    prompt(source, draft) { confirmed in
                        self.queue.async {
                            var resolved = imported
                            var rejected = failures
                            if let confirmed {
                                do {
                                    let record = try library.importLook(from: source, compatibility: confirmed)
                                    resolved.append(.init(record: record, url: library.url(for: record)))
                                } catch {
                                    rejected.append(.init(fileName: source.lastPathComponent, reason: Self.reason(for: error)))
                                }
                            }
                            if access { source.stopAccessingSecurityScopedResource() }
                            self.importNext(sources, index: index + 1, library: library, prompt: prompt,
                                            dcpPrompt: dcpPrompt, xmpLookPrompt: xmpLookPrompt,
                                            xmpParametricRoutePrompt: xmpParametricRoutePrompt,
                                            imported: resolved, failures: rejected,
                                            routedPresetDrafts: nextRoutedPresetDrafts, completion: completion)
                        }
                    }
                }
                return
            }
            if let dcpError = error as? DCPCompilerError,
               Self.isInteractiveDCPError(dcpError), let dcpPrompt {
                resolveDCP(source: source, library: library, error: dcpError, prompt: dcpPrompt) { resolution in
                    var resolved = imported
                    var rejected = failures
                    switch resolution {
                    case .cancelled:
                        break
                    case .imported(let managed):
                        resolved.append(managed)
                    case .failed(let reason):
                        rejected.append(.init(fileName: source.lastPathComponent, reason: reason))
                    }
                    if access { source.stopAccessingSecurityScopedResource() }
                    self.importNext(sources, index: index + 1, library: library, prompt: prompt,
                                    dcpPrompt: dcpPrompt, xmpLookPrompt: xmpLookPrompt,
                                    xmpParametricRoutePrompt: xmpParametricRoutePrompt,
                                    imported: resolved, failures: rejected,
                                    routedPresetDrafts: nextRoutedPresetDrafts, completion: completion)
                }
                return
            }
            nextFailures.append(.init(fileName: source.lastPathComponent, reason: Self.reason(for: error)))
        }
        if access { source.stopAccessingSecurityScopedResource() }
        importNext(sources, index: index + 1, library: library, prompt: prompt,
                   dcpPrompt: dcpPrompt, xmpLookPrompt: xmpLookPrompt,
                   xmpParametricRoutePrompt: xmpParametricRoutePrompt,
                   imported: nextImported, failures: nextFailures,
                   routedPresetDrafts: nextRoutedPresetDrafts, completion: completion)
    }

    private func resolveDCP(source: URL, library: LookLibrary, error: DCPCompilerError,
                            prompt: @escaping DCPOptionsPrompt,
                            previousOptions: DCPImportOptions? = nil,
                            completion: @escaping (DCPResolution) -> Void) {
        deliver {
            prompt(source, error) { options in
                self.queue.async {
                    guard let options else {
                        completion(.cancelled)
                        return
                    }
                    let merged = DCPImportOptions(
                        toneCurveJSON: options.toneCurveJSON ?? previousOptions?.toneCurveJSON,
                        omitAutomaticBlack: options.omitAutomaticBlack || previousOptions?.omitAutomaticBlack == true)
                    do {
                        let record = try library.importLook(from: source, dcpOptions: merged)
                        completion(.imported(.init(record: record, url: library.url(for: record))))
                    } catch let nextError as DCPCompilerError
                                where Self.isInteractiveDCPError(nextError) && nextError != error {
                        self.resolveDCP(source: source, library: library, error: nextError, prompt: prompt,
                                        previousOptions: merged, completion: completion)
                    } catch let importError {
                        completion(.failed(Self.reason(for: importError)))
                    }
                }
            }
        }
    }

    private static func isInteractiveDCPError(_ error: DCPCompilerError) -> Bool {
        [.missingToneCurve, .automaticBlack].contains(error)
    }

    private func ensureLibrary() throws -> LookLibrary {
        if let library { return library }
        let library = try LookLibrary(directory: directory)
        self.library = library
        return library
    }

    func rename(id: String, name: String, completion: @escaping (Result<ManagedLook, LookImportFailureReason>) -> Void) {
        queue.async {
            do {
                let library = try self.ensureLibrary()
                try library.rename(id: id, to: name)
                guard let record = library.looks.first(where: { $0.id == id }) else { throw LookLibraryError.missingLook }
                self.deliver { completion(.success(.init(record: record, url: library.url(for: record)))) }
            } catch { self.deliver { completion(.failure(Self.reason(for: error))) } }
        }
    }

    func removeUnreadable(_ entry: LookLibrary.UnreadableLook,
                          completion: @escaping (Result<[LookLibrary.UnreadableLook], LookImportFailureReason>) -> Void) {
        queue.async {
            do {
                let library = try self.ensureLibrary()
                try library.remove(entry)
                let remaining = library.unreadableLooks
                self.deliver { completion(.success(remaining)) }
            } catch { self.deliver { completion(.failure(Self.reason(for: error))) } }
        }
    }

    func remove(id: String, completion: @escaping (Result<Void, LookImportFailureReason>) -> Void) {
        queue.async {
            do {
                let library = try self.ensureLibrary()
                try library.remove(id: id)
                self.deliver { completion(.success(())) }
            } catch { self.deliver { completion(.failure(Self.reason(for: error))) } }
        }
    }

    private func deliver(_ work: @escaping () -> Void) {
        delivery(work)
    }

    private static func reason(for error: Error) -> LookImportFailureReason {
        if let error = error as? DCPCompilerError { return .dcp(error) }
        if let error = error as? XmpImportError { return .xmp(error) }
        switch error as? LookLibraryError {
        case .invalidLook: return .invalidLook
        case .unreadableSource: return .unreadableSource
        case .invalidRegistry: return .invalidRegistry
        case .invalidName: return .invalidName
        case .missingLook: return .missingLook
        case .missingColor: return .missingColor
        case .missingReference: return .missingReference
        case .unsupportedColor: return .unsupportedColor
        case .conflictingColor: return .conflictingColor
        case .compatibilityChanged: return .compatibilityChanged
        case nil: return .system
        }
    }
}
