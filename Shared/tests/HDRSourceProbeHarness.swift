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

// 只有显式设置记录器的用例可以走相机 RAW 探测，其他调用仍视为意外。
nonisolated(unsafe) var cameraProbeRecorder: ((sony2fuji_processing_version) -> Void)?

@_cdecl("sony2fuji_hdr_probe_camera_raw_with_processing")
func unusedCameraProbe(_ path: UnsafePointer<CChar>?, _ processing: sony2fuji_processing_version,
                       _ info: UnsafeMutablePointer<sony2fuji_hdr_source_info_v1>?,
                       _ diagnostic: UnsafeMutablePointer<sony2fuji_hdr_diagnostic_v1>?) -> sony2fuji_status {
    guard let record = cameraProbeRecorder else { fatalError("unexpected camera RAW probe") }
    record(processing)
    return SONY2FUJI_STATUS_OK
}

@main enum HDRSourceProbeHarness {
    static func main() throws { try HDRSourceProbeTests.run() }
}
