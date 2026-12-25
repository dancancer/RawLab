#pragma once
#include "codecs/hdr/hdr_image.h"
#include <libheif/heif.h>
#include <memory>

// hdr_heif.cpp 与 hdr_heif_sdr.cpp 共用的 libheif 封装。
namespace sony2fuji::hdr::heif {
inline void checked(heif_error error) {
    if (error.code!=heif_error_Ok)
        throw Error(error.code==heif_error_Memory_allocation_error ? RenderStatus::OutOfMemory : RenderStatus::ProcessingError,
            error.code==heif_error_Memory_allocation_error ? kHdrReasonOutOfMemory : kHdrReasonMalformedAux,
            kHdrFieldSource, error.message ? error.message : "HEIF decoding failed");
}
[[noreturn]] inline void invalid(const char* message) {
    throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux, kHdrFieldSource, message);
}
[[noreturn]] inline void unsupported(uint32_t reason,const char* message) {
    throw Error(RenderStatus::Unsupported, reason, kHdrFieldSource, message);
}
using Context=std::unique_ptr<heif_context,decltype(&heif_context_free)>;
using Handle=std::unique_ptr<heif_image_handle,decltype(&heif_image_handle_release)>;
using Image=std::unique_ptr<heif_image,decltype(&heif_image_release)>;
Context contextFromMemory(const void* data,size_t size);
// 容器里旋转和镜像合成的方向，取值同 EXIF。
uint32_t orientation(const heif_context* context,const heif_image_handle* handle);
Image decode(const heif_image_handle* handle,bool mono,uint32_t longEdge,
             heif_chroma rgbChroma=heif_chroma_interleaved_RRGGBB_LE,bool bilinearChroma=false);
}
