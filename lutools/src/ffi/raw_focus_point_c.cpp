#include "sony2fuji/ffi/sony2fuji_c.h"

#include "domain/geometry/photo_geometry.h"
#include "domain/geometry/raw_focus_point.h"
#include "ffi/session_internal.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <new>

namespace {

static_assert(sizeof(sony2fuji_focus_point_info) == 80, "Focus point info C ABI size");
static_assert(sizeof(sony2fuji_focus_point_projection) == 64, "Focus point projection C ABI size");

bool validOutInfoHeader(const sony2fuji_focus_point_info* info) noexcept {
    return info != nullptr &&
        info->version == SONY2FUJI_FOCUS_POINT_INFO_VERSION &&
        info->struct_size == sizeof(*info) &&
        info->reserved0 == 0;
}

bool validOutProjectionHeader(const sony2fuji_focus_point_projection* proj) noexcept {
    return proj != nullptr &&
        proj->version == SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION &&
        proj->struct_size == sizeof(*proj) &&
        proj->reserved0 == 0 &&
        proj->reserved1 == 0;
}

void resetOutInfo(sony2fuji_focus_point_info* info) noexcept {
    std::memset(info, 0, sizeof(*info));
    info->version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    info->struct_size = sizeof(*info);
}

void resetOutProjection(sony2fuji_focus_point_projection* proj) noexcept {
    std::memset(proj, 0, sizeof(*proj));
    proj->version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    proj->struct_size = sizeof(*proj);
}

bool toCoreGeometryOptions(
    const sony2fuji_geometry_config* geometry,
    const sony2fuji_perspective_config* perspective,
    sony2fuji::GeometryOptions& out
) noexcept {
    out = sony2fuji::GeometryOptions{};
    if (geometry) {
        if (geometry->version != SONY2FUJI_GEOMETRY_CONFIG_VERSION ||
            geometry->struct_size != sizeof(*geometry) ||
            (geometry->flip_horizontal != 0 && geometry->flip_horizontal != 1) ||
            (geometry->flip_vertical != 0 && geometry->flip_vertical != 1)) {
            return false;
        }
        out.crop_x = geometry->crop_x;
        out.crop_y = geometry->crop_y;
        out.crop_width = geometry->crop_width;
        out.crop_height = geometry->crop_height;
        out.quarter_turns = geometry->quarter_turns;
        out.flip_horizontal = geometry->flip_horizontal != 0;
        out.flip_vertical = geometry->flip_vertical != 0;
        out.straighten_degrees = geometry->straighten_degrees;
    }
    if (perspective) {
        if (perspective->version != SONY2FUJI_PERSPECTIVE_CONFIG_VERSION ||
            perspective->struct_size != sizeof(*perspective)) {
            return false;
        }
        out.perspective_horizontal = perspective->horizontal;
        out.perspective_vertical = perspective->vertical;
    }
    return out.valid();
}

bool toCoreFocusPointInfo(const sony2fuji_focus_point_info* info, sony2fuji::RawFocusPointInfo& out) noexcept {
    if (!validOutInfoHeader(info) ||
        info->raw_flip < 0 || info->raw_flip > 7 ||
        (info->available != 0 && info->available != 1) ||
        (info->has_box != 0 && info->has_box != 1)) {
        return false;
    }
    out = {};
    out.available = info->available != 0;
    out.status = static_cast<sony2fuji::FocusPointStatus>(info->status);
    out.source = static_cast<sony2fuji::FocusPointSource>(info->source);
    out.focusMode = static_cast<sony2fuji::FocusModeKind>(info->focus_mode);
    out.orientedSourceWidth = info->oriented_source_width;
    out.orientedSourceHeight = info->oriented_source_height;
    out.normX = info->norm_x;
    out.normY = info->norm_y;
    out.normWidth = info->norm_width;
    out.normHeight = info->norm_height;
    out.hasBox = info->has_box != 0;
    out.exifOrientation = info->exif_orientation;
    out.rawFlip = info->raw_flip;
    if (out.available) {
        if (out.orientedSourceWidth == 0 || out.orientedSourceHeight == 0 ||
            !std::isfinite(out.normX) || !std::isfinite(out.normY) ||
            out.normX < -1e-4 || out.normX > 1.0 + 1e-4 ||
            out.normY < -1e-4 || out.normY > 1.0 + 1e-4) {
            return false;
        }
        if (out.hasBox &&
            (!std::isfinite(out.normWidth) || !std::isfinite(out.normHeight) ||
             out.normWidth < 0.0 || out.normHeight < 0.0)) {
            return false;
        }
    }
    return true;
}

void writeOutProjection(
    const sony2fuji::RawFocusPointProjection& src,
    sony2fuji_focus_point_projection* dst
) noexcept {
    dst->visible = src.visible ? 1 : 0;
    dst->has_box = src.hasBox ? 1 : 0;
    dst->norm_x = src.normX;
    dst->norm_y = src.normY;
    dst->norm_width = src.normWidth;
    dst->norm_height = src.normHeight;
    dst->output_width = src.outputWidth;
    dst->output_height = src.outputHeight;
}

} // namespace

extern "C" {

sony2fuji_status sony2fuji_inspect_raw_focus_point(
    const char* input_path,
    sony2fuji_focus_point_info* out_info
) {
    if (!validOutInfoHeader(out_info)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    resetOutInfo(out_info);
    if (!input_path || !*input_path) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::RawFocusPointInfo coreInfo;
        const auto status = sony2fuji::inspectRawFocusPoint(input_path, coreInfo);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        out_info->available = coreInfo.available ? 1 : 0;
        out_info->status = static_cast<sony2fuji_focus_point_status>(coreInfo.status);
        out_info->source = static_cast<sony2fuji_focus_point_source>(coreInfo.source);
        out_info->focus_mode = static_cast<sony2fuji_focus_mode_kind>(coreInfo.focusMode);
        out_info->oriented_source_width = coreInfo.orientedSourceWidth;
        out_info->oriented_source_height = coreInfo.orientedSourceHeight;
        out_info->norm_x = coreInfo.normX;
        out_info->norm_y = coreInfo.normY;
        out_info->norm_width = coreInfo.normWidth;
        out_info->norm_height = coreInfo.normHeight;
        out_info->has_box = coreInfo.hasBox ? 1 : 0;
        out_info->exif_orientation = coreInfo.exifOrientation;
        out_info->raw_flip = coreInfo.rawFlip;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_project_focus_point(
    const sony2fuji_focus_point_info* info,
    const sony2fuji_geometry_config* geometry,
    const sony2fuji_perspective_config* perspective,
    sony2fuji_focus_point_projection* out_projection
) {
    if (!validOutProjectionHeader(out_projection)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    resetOutProjection(out_projection);

    sony2fuji::RawFocusPointInfo coreInfo;
    sony2fuji::GeometryOptions coreGeo;
    if (!toCoreFocusPointInfo(info, coreInfo) ||
        !toCoreGeometryOptions(geometry, perspective, coreGeo)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::RawFocusPointProjection coreProj;
        const auto status = sony2fuji::projectFocusPoint(coreInfo, coreGeo, nullptr, coreProj);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        writeOutProjection(coreProj, out_projection);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_project_focus_point(
    sony2fuji_session* session,
    const char* input_path,
    const sony2fuji_focus_point_info* info,
    const sony2fuji_geometry_config* geometry,
    const sony2fuji_perspective_config* perspective,
    sony2fuji_focus_point_projection* out_projection
) {
    if (!validOutProjectionHeader(out_projection)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    resetOutProjection(out_projection);

    sony2fuji::RawFocusPointInfo coreInfo;
    sony2fuji::GeometryOptions coreGeo;
    if (!toCoreFocusPointInfo(info, coreInfo) ||
        !toCoreGeometryOptions(geometry, perspective, coreGeo)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    try {
        std::shared_ptr<const sony2fuji::LensCorrectionTransform> lensTransform;
        if (session != nullptr) {
            SessionReadSnapshot snap;
            if (!SessionReadSnapshot::acquire(session, snap)) {
                return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            }
            if (coreInfo.available) {
                const uint32_t activeW = (coreInfo.rawFlip & 4)
                    ? coreInfo.orientedSourceHeight
                    : coreInfo.orientedSourceWidth;
                const uint32_t activeH = (coreInfo.rawFlip & 4)
                    ? coreInfo.orientedSourceWidth
                    : coreInfo.orientedSourceHeight;
                lensTransform = snap.raw()->pipeline.lensTransformForFocusPoint(input_path, activeW, activeH);
            }
        }
        sony2fuji::RawFocusPointProjection coreProj;
        const auto status = sony2fuji::projectFocusPoint(coreInfo, coreGeo, lensTransform.get(), coreProj);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        writeOutProjection(coreProj, out_projection);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

} // extern "C"
