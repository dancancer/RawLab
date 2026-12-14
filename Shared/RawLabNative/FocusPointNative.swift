@_exported import CSony2Fuji
@_exported import RawLabInspectionNative
import Foundation
import RawLabKit

public enum FocusPointNative {
    public static func inspect(url: URL) -> FocusPointInfo {
        var native = sony2fuji_focus_point_info()
        native.version = UInt32(SONY2FUJI_FOCUS_POINT_INFO_VERSION)
        native.struct_size = UInt32(MemoryLayout<sony2fuji_focus_point_info>.size)
        native.reserved0 = 0

        let status = url.path.withCString { pathPtr in
            sony2fuji_inspect_raw_focus_point(pathPtr, &native)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            return FocusPointInfo(
                available: false,
                status: .unavailable,
                source: .none,
                focusMode: .unknown
            )
        }
        return FocusPointInfo(native: native)
    }

    public static func project(
        info: FocusPointInfo,
        geometry: GeometrySettings
    ) -> FocusPointProjection? {
        var nativeInfo = info.nativeStruct
        var geom = geometry.nativeConfig
        var persp = geometry.nativePerspectiveConfig
        var proj = makeNativeProjectionStorage()
        let status = sony2fuji_project_focus_point(&nativeInfo, &geom, &persp, &proj)
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        return FocusPointProjection(native: proj)
    }

    public static func project(
        session: OpaquePointer?,
        inputURL: URL?,
        info: FocusPointInfo,
        geometry: GeometrySettings
    ) -> FocusPointProjection? {
        var nativeInfo = info.nativeStruct
        var geom = geometry.nativeConfig
        var persp = geometry.nativePerspectiveConfig
        var proj = makeNativeProjectionStorage()
        let status: sony2fuji_status
        if let inputURL {
            status = inputURL.path.withCString { pathPtr in
                sony2fuji_session_project_focus_point(session, pathPtr, &nativeInfo, &geom, &persp, &proj)
            }
        } else {
            status = sony2fuji_session_project_focus_point(session, nil, &nativeInfo, &geom, &persp, &proj)
        }
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        return FocusPointProjection(native: proj)
    }

    private static func makeNativeProjectionStorage() -> sony2fuji_focus_point_projection {
        var proj = sony2fuji_focus_point_projection()
        proj.version = UInt32(SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION)
        proj.struct_size = UInt32(MemoryLayout<sony2fuji_focus_point_projection>.size)
        proj.reserved0 = 0
        proj.reserved1 = 0
        return proj
    }
}

private extension FocusPointStatus {
    init(native: sony2fuji_focus_point_status) {
        switch native {
        case SONY2FUJI_FOCUS_POINT_AVAILABLE: self = .available
        case SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS: self = .manualFocus
        case SONY2FUJI_FOCUS_POINT_NO_AF_METADATA: self = .noAfMetadata
        case SONY2FUJI_FOCUS_POINT_UNSUPPORTED_FORMAT: self = .unsupportedFormat
        case SONY2FUJI_FOCUS_POINT_OUTSIDE_CROP: self = .outsideCrop
        case SONY2FUJI_FOCUS_POINT_NOT_RAW: self = .notRaw
        default: self = .unavailable
        }
    }

    var nativeValue: sony2fuji_focus_point_status {
        switch self {
        case .unavailable: return SONY2FUJI_FOCUS_POINT_UNAVAILABLE
        case .available: return SONY2FUJI_FOCUS_POINT_AVAILABLE
        case .manualFocus: return SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS
        case .noAfMetadata: return SONY2FUJI_FOCUS_POINT_NO_AF_METADATA
        case .unsupportedFormat: return SONY2FUJI_FOCUS_POINT_UNSUPPORTED_FORMAT
        case .outsideCrop: return SONY2FUJI_FOCUS_POINT_OUTSIDE_CROP
        case .notRaw: return SONY2FUJI_FOCUS_POINT_NOT_RAW
        }
    }
}

private extension FocusPointSource {
    init(native: sony2fuji_focus_point_source) {
        switch native {
        case SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION: self = .sonyFocusLocation
        case SONY2FUJI_FOCUS_SOURCE_SONY_FLEXIBLE_SPOT: self = .sonyFlexibleSpot
        case SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO: self = .canonAfInfo
        case SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO: self = .nikonAfInfo
        case SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL: self = .fujiFocusPixel
        case SONY2FUJI_FOCUS_SOURCE_OLYMPUS_AF: self = .olympusAf
        case SONY2FUJI_FOCUS_SOURCE_PENTAX_RICOH_AF: self = .pentaxRicohAf
        case SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF: self = .panasonicAf
        case SONY2FUJI_FOCUS_SOURCE_EXIF_SUBJECT_AREA: self = .exifSubjectArea
        default: self = .none
        }
    }

    var nativeValue: sony2fuji_focus_point_source {
        switch self {
        case .none: return SONY2FUJI_FOCUS_SOURCE_NONE
        case .sonyFocusLocation: return SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION
        case .sonyFlexibleSpot: return SONY2FUJI_FOCUS_SOURCE_SONY_FLEXIBLE_SPOT
        case .canonAfInfo: return SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO
        case .nikonAfInfo: return SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO
        case .fujiFocusPixel: return SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL
        case .olympusAf: return SONY2FUJI_FOCUS_SOURCE_OLYMPUS_AF
        case .pentaxRicohAf: return SONY2FUJI_FOCUS_SOURCE_PENTAX_RICOH_AF
        case .panasonicAf: return SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF
        case .exifSubjectArea: return SONY2FUJI_FOCUS_SOURCE_EXIF_SUBJECT_AREA
        }
    }
}

private extension FocusModeKind {
    init(native: sony2fuji_focus_mode_kind) {
        switch native {
        case SONY2FUJI_FOCUS_MODE_AUTO: self = .auto
        case SONY2FUJI_FOCUS_MODE_MANUAL: self = .manual
        default: self = .unknown
        }
    }

    var nativeValue: sony2fuji_focus_mode_kind {
        switch self {
        case .unknown: return SONY2FUJI_FOCUS_MODE_UNKNOWN
        case .auto: return SONY2FUJI_FOCUS_MODE_AUTO
        case .manual: return SONY2FUJI_FOCUS_MODE_MANUAL
        }
    }
}

private extension FocusPointInfo {
    init(native: sony2fuji_focus_point_info) {
        self.init(
            available: native.available != 0,
            status: FocusPointStatus(native: native.status),
            source: FocusPointSource(native: native.source),
            focusMode: FocusModeKind(native: native.focus_mode),
            orientedSourceWidth: Int(native.oriented_source_width),
            orientedSourceHeight: Int(native.oriented_source_height),
            normX: native.norm_x,
            normY: native.norm_y,
            normWidth: native.norm_width,
            normHeight: native.norm_height,
            hasBox: native.has_box != 0,
            exifOrientation: Int(native.exif_orientation),
            rawFlip: Int(native.raw_flip)
        )
    }

    var nativeStruct: sony2fuji_focus_point_info {
        var native = sony2fuji_focus_point_info()
        native.version = UInt32(SONY2FUJI_FOCUS_POINT_INFO_VERSION)
        native.struct_size = UInt32(MemoryLayout<sony2fuji_focus_point_info>.size)
        native.available = available ? 1 : 0
        native.status = status.nativeValue
        native.source = source.nativeValue
        native.focus_mode = focusMode.nativeValue
        native.oriented_source_width = UInt32(max(0, orientedSourceWidth))
        native.oriented_source_height = UInt32(max(0, orientedSourceHeight))
        native.norm_x = normX
        native.norm_y = normY
        native.norm_width = normWidth
        native.norm_height = normHeight
        native.has_box = hasBox ? 1 : 0
        native.exif_orientation = Int32(exifOrientation)
        native.raw_flip = Int32(clamping: rawFlip)
        native.reserved0 = 0
        return native
    }
}

private extension FocusPointProjection {
    init(native: sony2fuji_focus_point_projection) {
        self.init(
            visible: native.visible != 0,
            hasBox: native.has_box != 0,
            normX: native.norm_x,
            normY: native.norm_y,
            normWidth: native.norm_width,
            normHeight: native.norm_height,
            outputWidth: Int(native.output_width),
            outputHeight: Int(native.output_height)
        )
    }
}
