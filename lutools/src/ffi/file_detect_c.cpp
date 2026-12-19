#include "sony2fuji/ffi/sony2fuji_c.h"

#include "codecs/raster/file_detect.h"

sony2fuji_status sony2fuji_detect_file_kind(
    const char* path,
    const char* hint_name,
    const char* hint_mime,
    sony2fuji_file_kind* out_kind,
    sony2fuji_file_container* out_container
) {
    if (out_kind) *out_kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    if (out_container) *out_container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    if (!path || !*path || !out_kind) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const auto detected = sony2fuji::detectFileKind(path, hint_name, hint_mime);
    if (detected.status == SONY2FUJI_STATUS_OK) {
        *out_kind = detected.kind;
        if (out_container) *out_container = detected.container;
    }
    return detected.status;
}

sony2fuji_status sony2fuji_detect_bytes_kind(
    const void* data,
    size_t size_bytes,
    const char* hint_name,
    const char* hint_mime,
    sony2fuji_file_kind* out_kind,
    sony2fuji_file_container* out_container
) {
    if (out_kind) *out_kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    if (out_container) *out_container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    if (!out_kind || (!data && size_bytes > 0)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const auto detected = sony2fuji::detectBytesKind(data, size_bytes, hint_name, hint_mime);
    if (detected.status == SONY2FUJI_STATUS_OK) {
        *out_kind = detected.kind;
        if (out_container) *out_container = detected.container;
    }
    return detected.status;
}
