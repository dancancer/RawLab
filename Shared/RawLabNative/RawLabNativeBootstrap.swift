import CSony2Fuji
import Foundation
import RawLabKit

public enum RawLabNativeBootstrap {
    private static let lock = NSLock()
    private static var registered = false

    public static func registerAll() {
        lock.lock()
        defer { lock.unlock() }
        guard !registered else { return }
        registered = true
        RawLabCoreBackends.editStore = CoreEditStoreFactoryImpl()
        RawLabCoreBackends.presetStore = CorePresetStoreFactoryImpl()
        RawLabCoreBackends.transfer = CoreTransferBackendImpl()
        RawLabCoreBackends.editRecipe = CoreEditRecipeBackendImpl()
        RawLabCoreBackends.batchJournal = CoreBatchJournalBackendImpl()
        RawLabCoreBackends.diagnostics = CoreDiagnosticsBackendImpl()
        RawLabCoreBackends.aiModelPackage = CoreAIModelPackageBackendImpl()
        RawLabCoreBackends.xmpImport = CoreXmpImportBackendImpl()
        RawLabCoreBackends.fileDetect = CoreFileDetectBackendImpl()
        RawLabCoreBackends.waveletDenoiseAvailableProvider = { sony2fuji_wavelet_denoise_available() != 0 }
        RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider = {
            sony2fuji_default_new_tone_curve_algorithm() == SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING
                ? .huePreserving
                : .perChannel
        }
    }
}
