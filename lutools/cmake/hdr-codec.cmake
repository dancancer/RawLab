include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

function(rawlab_add_hdr_codec)
    # Xcode 的 iOS toolchain 可以留空 processor；codec 在检查 OSX 架构前就会因此失败。
    # 每个 Apple slice 单独构建，按真实目标补齐，不能继承宿主架构。
    if(APPLE AND CMAKE_OSX_ARCHITECTURES)
        list(LENGTH CMAKE_OSX_ARCHITECTURES hdr_arch_count)
        if(NOT hdr_arch_count EQUAL 1)
            message(FATAL_ERROR "Build each HDR Apple architecture separately before packaging")
        endif()
        set(CMAKE_SYSTEM_PROCESSOR "${CMAKE_OSX_ARCHITECTURES}")
    endif()
    if(NOT FETCHCONTENT_FULLY_DISCONNECTED)
        if(_RAWLAB_HDR_MANAGED_ULTRAHDR OR
                (FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR AND NOT EXISTS "${FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR}"))
            unset(FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR)
            unset(FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR CACHE)
        endif()
        if(_RAWLAB_HDR_MANAGED_JPEG OR
                (FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE AND NOT EXISTS "${FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE}"))
            unset(FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE)
            unset(FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE CACHE)
        endif()
    endif()
    if(NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR OR
            (NOT TARGET rawlab_jpeg AND NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE))
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        if(NOT DEFINED CACHE{RAWLAB_HDR_SOURCE_CACHE} AND NOT DEFINED RAWLAB_HDR_SOURCE_CACHE)
            set(RAWLAB_HDR_SOURCE_CACHE "$ENV{RAWLAB_HDR_SOURCE_CACHE}" CACHE PATH "Persistent hdr codec source cache root")
            set(_RAWLAB_HDR_SOURCE_CACHE_FROM_EMPTY_ENV FALSE CACHE INTERNAL "")
            if("${RAWLAB_HDR_SOURCE_CACHE}" STREQUAL "")
                set(_RAWLAB_HDR_SOURCE_CACHE_FROM_EMPTY_ENV TRUE CACHE INTERNAL "")
            endif()
        elseif("${RAWLAB_HDR_SOURCE_CACHE}" STREQUAL ""
                AND _RAWLAB_HDR_SOURCE_CACHE_FROM_EMPTY_ENV
                AND NOT "$ENV{RAWLAB_HDR_SOURCE_CACHE}" STREQUAL "")
            set(RAWLAB_HDR_SOURCE_CACHE "$ENV{RAWLAB_HDR_SOURCE_CACHE}" CACHE PATH "Persistent hdr codec source cache root" FORCE)
            set(_RAWLAB_HDR_SOURCE_CACHE_FROM_EMPTY_ENV FALSE CACHE INTERNAL "")
        endif()
        set(hdr_sources_args)
        if(RAWLAB_HDR_SOURCE_CACHE)
            list(APPEND hdr_sources_args --cache-root "${RAWLAB_HDR_SOURCE_CACHE}")
        endif()
        execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/hdr_sources.py" ${hdr_sources_args}
            RESULT_VARIABLE source_result OUTPUT_VARIABLE source_directories ERROR_VARIABLE source_error
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT source_result EQUAL 0)
            message(FATAL_ERROR "HDR source preparation failed: ${source_error}")
        endif()
        if(NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR)
            list(GET source_directories 0 FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR)
            set(_RAWLAB_HDR_MANAGED_ULTRAHDR TRUE CACHE INTERNAL "")
            set(FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR "${FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR}" CACHE PATH "" FORCE)
        endif()
        if(NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE)
            list(GET source_directories 1 FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE)
            set(_RAWLAB_HDR_MANAGED_JPEG TRUE CACHE INTERNAL "")
            set(FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE "${FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE}" CACHE PATH "" FORCE)
        endif()
    endif()
    if(NOT TARGET rawlab_jpeg)
        include("${CMAKE_CURRENT_LIST_DIR}/raw-jpeg.cmake")
    endif()
    set(BUILD_SHARED_LIBS OFF)
    foreach(option UHDR_BUILD_EXAMPLES UHDR_BUILD_TESTS UHDR_BUILD_BENCHMARK UHDR_BUILD_FUZZERS
            UHDR_BUILD_DEPS UHDR_BUILD_JAVA UHDR_BUILD_PACKAGING UHDR_ENABLE_INSTALL UHDR_ENABLE_GLES
            UHDR_ENABLE_HEIF UHDR_ENABLE_SMPTE2094_50)
        set(${option} OFF CACHE BOOL "HDR JPEG-only dependency closure" FORCE)
    endforeach()
    set(UHDR_WRITE_ISO ON CACHE BOOL "HDR ISO interoperability" FORCE)
    set(UHDR_WRITE_XMP ON CACHE BOOL "HDR XMP interoperability" FORCE)
    set(UHDR_MAX_DIMENSION 65500 CACHE STRING "Match JPEG dimension ceiling" FORCE)
    # 2.0.2 arm64 NEON 存在 Display P3/BT.2100 系数互换及非 16 对齐断言/越界缺陷；
    # 复制到构建目录打补丁后在 ARM64 启用 NEON，不改只读源码缓存（保持 hdr_sources SHA 校验）。
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm|aarch64|ARM64|arm64|ARM)$")
        set(UHDR_ENABLE_INTRINSICS ON CACHE BOOL "Patched ARM64 NEON intrinsics" FORCE)
    else()
        set(UHDR_ENABLE_INTRINSICS OFF CACHE BOOL "Pinned codec color correctness" FORCE)
    endif()
    # MSVC 静态 codec 仍使用应用的 DLL CRT；上游以此开关保留 /MD。
    if(MSVC)
        set(BUILD_FOR_WINUI ON)
    endif()
    FetchContent_Declare(rawlab_ultrahdr
        URL https://codeload.github.com/google/libultrahdr/tar.gz/refs/tags/v2.0.2
        URL_HASH SHA256=aa8d193bb887c348c419780511dd03b374f4e07af8812b6d3f80c8537cf1ef2c
        SOURCE_SUBDIR rawlab-no-upstream-build)
    FetchContent_MakeAvailable(rawlab_ultrahdr)

    set(patched_uhdr_dir "${CMAKE_BINARY_DIR}/hdr-codec/src")
    set(patched_uhdr_stamp "${patched_uhdr_dir}/.rawlab-neon-patch-v3")
    set(_expected_uhdr_stamp "v2\nsource=${rawlab_ultrahdr_SOURCE_DIR}\n")
    set(_actual_uhdr_stamp "")
    if(EXISTS "${patched_uhdr_stamp}")
        file(READ "${patched_uhdr_stamp}" _actual_uhdr_stamp)
    endif()
    if(NOT _actual_uhdr_stamp STREQUAL _expected_uhdr_stamp)
        file(REMOVE_RECURSE "${patched_uhdr_dir}" "${CMAKE_BINARY_DIR}/hdr-codec/upstream")
        file(COPY "${rawlab_ultrahdr_SOURCE_DIR}/" DESTINATION "${patched_uhdr_dir}")
        set(neon_file "${patched_uhdr_dir}/lib/src/dsp/arm/gainmapmath_neon.cpp")
        file(READ "${neon_file}" neon_src)

        # Fix 1: Display P3 YCbCr in libultrahdr uses ITU-R BT.601 luma coefficients (see gainmapmath.cpp p3RgbToYuv),
        # whereas 2.0.2 NEON used P3 luminance weights and swapped Display P3 with BT.2100.
        set(p3_matrix_before "const uint16_t kRgbDispP3ToYuv_coeffs_neon[8] = {3752, 11333, 1299, 2037, 6155, 8192, 7350, 842};")
        set(p3_matrix_after "const uint16_t kRgbDispP3ToYuv_coeffs_neon[8] = {4899, 9617, 1868, 2765, 5427, 8192, 6860, 1332};")
        string(FIND "${neon_src}" "${p3_matrix_before}" p3_matrix_pos)
        if(p3_matrix_pos EQUAL -1)
            message(FATAL_ERROR "libultrahdr NEON patch failed: kRgbDispP3ToYuv_coeffs_neon anchor not found")
        endif()
        string(REPLACE "${p3_matrix_before}" "${p3_matrix_after}" neon_src "${neon_src}")

        set(coeffs_before "    } else if (src->cg == UHDR_CG_BT_2100) {\n      coeffs_ptr = kRgbDispP3ToYuv_coeffs_neon;\n    } else if (src->cg == UHDR_CG_DISPLAY_P3) {\n      coeffs_ptr = kRgb2100ToYuv_coeffs_neon;")
        set(coeffs_after "    } else if (src->cg == UHDR_CG_BT_2100) {\n      coeffs_ptr = kRgb2100ToYuv_coeffs_neon;\n    } else if (src->cg == UHDR_CG_DISPLAY_P3) {\n      coeffs_ptr = kRgbDispP3ToYuv_coeffs_neon;")
        string(FIND "${neon_src}" "${coeffs_before}" coeffs_pos)
        if(coeffs_pos EQUAL -1)
            message(FATAL_ERROR "libultrahdr NEON patch failed: P3/BT.2100 coefficient anchor not found")
        endif()
        string(REPLACE "${coeffs_before}" "${coeffs_after}" neon_src "${neon_src}")

        set(raw_before "std::unique_ptr<uhdr_raw_image_ext_t> convert_raw_input_to_ycbcr_neon(uhdr_raw_image_t* src) {\n  if (src->fmt == UHDR_IMG_FMT_32bppRGBA8888) {")
        set(raw_after "std::unique_ptr<uhdr_raw_image_ext_t> convert_raw_input_to_ycbcr_neon(uhdr_raw_image_t* src) {\n  if (src->fmt == UHDR_IMG_FMT_32bppRGBA8888) {\n    if (src->w == 0 || src->h == 0 || (src->w % 16) != 0 ||\n        (src->stride[UHDR_PLANE_PACKED] % 16) != 0) {\n      return convert_raw_input_to_ycbcr(src);\n    }")
        string(FIND "${neon_src}" "${raw_before}" raw_pos)
        if(raw_pos EQUAL -1)
            message(FATAL_ERROR "libultrahdr NEON patch failed: convert_raw_input_to_ycbcr_neon anchor not found")
        endif()
        string(REPLACE "${raw_before}" "${raw_after}" neon_src "${neon_src}")
        file(WRITE "${neon_file}" "${neon_src}")

        set(jpegr_file "${patched_uhdr_dir}/lib/src/jpegr.cpp")
        file(READ "${jpegr_file}" jpegr_src)
        set(jpegr_before "  // convert to bt601 YUV encoding for JPEG encode\n#if (defined(UHDR_ENABLE_INTRINSICS) && (defined(__ARM_NEON__) || defined(__ARM_NEON)))\n  UHDR_ERR_CHECK(convertYuv_neon(sdr_intent_yuv, sdr_intent_yuv->cg, UHDR_CG_DISPLAY_P3));\n#else\n  UHDR_ERR_CHECK(convertYuv(sdr_intent_yuv, sdr_intent_yuv->cg, UHDR_CG_DISPLAY_P3));\n#endif")
        set(jpegr_after "  // convert to bt601 YUV encoding for JPEG encode\n#if (defined(UHDR_ENABLE_INTRINSICS) && (defined(__ARM_NEON__) || defined(__ARM_NEON)))\n  if ((sdr_intent_yuv->fmt == UHDR_IMG_FMT_12bppYCbCr420 &&\n       sdr_intent_yuv->w > 0 && sdr_intent_yuv->h > 0 &&\n       (sdr_intent_yuv->w % 16) == 0 && (sdr_intent_yuv->h % 2) == 0 &&\n       (sdr_intent_yuv->stride[UHDR_PLANE_Y] % 16) == 0 &&\n       (sdr_intent_yuv->stride[UHDR_PLANE_U] % 8) == 0 &&\n       (sdr_intent_yuv->stride[UHDR_PLANE_V] % 8) == 0) ||\n      (sdr_intent_yuv->fmt == UHDR_IMG_FMT_24bppYCbCr444 &&\n       sdr_intent_yuv->w > 0 && sdr_intent_yuv->h > 0 &&\n       (sdr_intent_yuv->w % 16) == 0 &&\n       (sdr_intent_yuv->stride[UHDR_PLANE_Y] % 16) == 0 &&\n       (sdr_intent_yuv->stride[UHDR_PLANE_U] % 16) == 0 &&\n       (sdr_intent_yuv->stride[UHDR_PLANE_V] % 16) == 0)) {\n    UHDR_ERR_CHECK(convertYuv_neon(sdr_intent_yuv, sdr_intent_yuv->cg, UHDR_CG_DISPLAY_P3));\n  } else {\n    UHDR_ERR_CHECK(convertYuv(sdr_intent_yuv, sdr_intent_yuv->cg, UHDR_CG_DISPLAY_P3));\n  }\n#else\n  UHDR_ERR_CHECK(convertYuv(sdr_intent_yuv, sdr_intent_yuv->cg, UHDR_CG_DISPLAY_P3));\n#endif")
        string(FIND "${jpegr_src}" "${jpegr_before}" jpegr_pos)
        if(jpegr_pos EQUAL -1)
            message(FATAL_ERROR "libultrahdr NEON patch failed: jpegr convertYuv anchor not found")
        endif()
        string(REPLACE "${jpegr_before}" "${jpegr_after}" jpegr_src "${jpegr_src}")
        file(WRITE "${jpegr_file}" "${jpegr_src}")

        file(WRITE "${patched_uhdr_stamp}" "${_expected_uhdr_stamp}")
    endif()

    set(RAWLAB_HDR_UHDR_INCLUDE "${patched_uhdr_dir}/lib/include" PARENT_SCOPE)
    set(RAWLAB_HDR_XML_INCLUDE "${patched_uhdr_dir}/third_party/image_io/includes" PARENT_SCOPE)
    add_subdirectory("${patched_uhdr_dir}" "${CMAKE_BINARY_DIR}/hdr-codec/upstream" EXCLUDE_FROM_ALL)
    set(hdr_target uhdr)
    if(TARGET uhdr-static AND NOT TARGET uhdr)
        set(hdr_target uhdr-static)
        add_library(uhdr ALIAS uhdr-static)
    endif()
    set_target_properties(${hdr_target} PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/hdr-codec/lib"
        ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/hdr-codec/lib")
    if(CMAKE_GENERATOR STREQUAL "Xcode")
        # Upstream's TARGET_OBJECTS-only archive is otherwise skipped by Xcode.
        file(WRITE "${CMAKE_BINARY_DIR}/hdr-codec/archive-anchor.cpp" "// Xcode archive anchor.\n")
        target_sources(${hdr_target} PRIVATE "${CMAKE_BINARY_DIR}/hdr-codec/archive-anchor.cpp")
    endif()
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/licenses/libultrahdr")
    foreach(name LICENSE LICENSE-APACHE LICENSE-MIT)
        configure_file("${patched_uhdr_dir}/${name}"
            "${CMAKE_BINARY_DIR}/licenses/libultrahdr/${name}" COPYONLY)
    endforeach()
    # uhdr 静态链接其 third_party/image_io（含 BSD 许可的 modp_b64）；Adobe 增益图声明是上游对整个库的署名要求。
    foreach(pair "third_party/image_io/LICENSE|image_io-LICENSE"
            "third_party/image_io/src/modp_b64/LICENSE|modp_b64-LICENSE"
            "adobe-hdr-gain-map-license/NOTICE|adobe-hdr-gain-map-NOTICE")
        string(REPLACE "|" ";" pair "${pair}")
        list(GET pair 0 source)
        list(GET pair 1 name)
        configure_file("${rawlab_ultrahdr_SOURCE_DIR}/${source}"
            "${CMAKE_BINARY_DIR}/licenses/libultrahdr/${name}" COPYONLY)
    endforeach()
endfunction()

rawlab_add_hdr_codec()
