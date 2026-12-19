import Foundation

// 此 harness 只运行探测决策；RAW 解码和原生探测由其他原生测试覆盖。
@_cdecl("sony2fuji_hdr_probe_apple_proraw")
func unusedAppleProRAWProbe(_ path: UnsafePointer<CChar>?, _ info: UnsafeMutablePointer<sony2fuji_hdr_source_info_v1>?,
                            _ diagnostic: UnsafeMutablePointer<sony2fuji_hdr_diagnostic_v1>?) -> sony2fuji_status {
    fatalError("unexpected Apple ProRAW probe")
}

@_cdecl("sony2fuji_hdr_probe")
func unusedNativeProbe(_ path: UnsafePointer<CChar>?, _ info: UnsafeMutablePointer<sony2fuji_hdr_source_info_v1>?,
                       _ diagnostic: UnsafeMutablePointer<sony2fuji_hdr_diagnostic_v1>?) -> sony2fuji_status {
    fatalError("native probe must be injected")
}

@_cdecl("sony2fuji_hdr_probe_camera_raw_with_processing")
func unusedCameraProbe(_ path: UnsafePointer<CChar>?, _ processing: sony2fuji_processing_version,
                       _ info: UnsafeMutablePointer<sony2fuji_hdr_source_info_v1>?,
                       _ diagnostic: UnsafeMutablePointer<sony2fuji_hdr_diagnostic_v1>?) -> sony2fuji_status {
    fatalError("camera RAW probe must be injected")
}

var simulatedShortfall: (needed: UInt64, available: UInt64)?

@_cdecl("sony2fuji_hdr_get_last_memory_shortfall")
func unusedMemoryShortfall(_ outNeeded: UnsafeMutablePointer<UInt64>?,
                           _ outAvailable: UnsafeMutablePointer<UInt64>?) -> Int32 {
    guard let simulatedShortfall else {
        outNeeded?.pointee = 0
        outAvailable?.pointee = 0
        return 0
    }
    outNeeded?.pointee = simulatedShortfall.needed
    outAvailable?.pointee = simulatedShortfall.available
    return 1
}

@_cdecl("sony2fuji_hdr_format_memory_pair")
func unusedFormatMemoryPair(_ needed: UInt64, _ available: UInt64,
                            _ outNeeded: UnsafeMutablePointer<CChar>?, _ neededCapacity: UInt32,
                            _ outAvailable: UnsafeMutablePointer<CChar>?, _ availableCapacity: UInt32) -> sony2fuji_status {
    let neededText = "\(needed / (1024 * 1024)) MiB"
    let availableText = "\(available / (1024 * 1024)) MiB"
    guard let outNeeded, let outAvailable,
          neededText.utf8.count + 1 <= Int(neededCapacity),
          availableText.utf8.count + 1 <= Int(availableCapacity) else {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT
    }
    neededText.withCString { _ = strcpy(outNeeded, $0) }
    availableText.withCString { _ = strcpy(outAvailable, $0) }
    return SONY2FUJI_STATUS_OK
}

@main enum HDRSourceProbeHarness {
    static func main() throws { try HDRSourceProbeTests.run() }
}
