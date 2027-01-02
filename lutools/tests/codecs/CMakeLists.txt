if(NOT IOS AND NOT ANDROID)
    rawlab_add_test(
        NAME tiff_ifd
        SOURCES tests/tiff_ifd_tests.cpp
        INCLUDES src
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME file_detect
        SOURCES tests/file_detect_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME dng_gain_map
        SOURCES tests/codecs/dng_gain_map_tests.cpp
        INCLUDES tests src
        LIBRARIES sony2fuji_core
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(dng_gain_map_render_defs TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    if(SONY2FUJI_ENABLE_DNGSDK)
        list(APPEND dng_gain_map_render_defs SONY2FUJI_ENABLE_DNGSDK)
    endif()
    rawlab_add_test(
        NAME dng_gain_map_render
        SOURCES tests/codecs/dng_gain_map_render_tests.cpp
        INCLUDES tests src third_party
        DEFINES ${dng_gain_map_render_defs}
        LIBRARIES sony2fuji_core
        LABELS raw hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME dng_gain_map_sample
        COMMAND dng_gain_map_render_tests --sample "${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG"
        SKIP_RETURN_CODE 77
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(tiff_raster_decoder_libs sony2fuji_core ${SONY2FUJI_TIFF_TARGET} ZLIB::ZLIB)
    set(tiff_raster_decoder_before)
    set(tiff_raster_decoder_defs)
    if(NOT APPLE OR SONY2FUJI_TEST_PORTABLE_HDR)
        list(APPEND tiff_raster_decoder_before "${RAWLAB_HDR_LCMS_INCLUDE}")
        list(APPEND tiff_raster_decoder_libs rawlab_lcms)
        list(APPEND tiff_raster_decoder_defs RAWLAB_TEST_TIFF_LCMS=1)
    endif()
    rawlab_add_test(
        NAME tiff_raster_decoder
        SOURCES tests/tiff_raster_decoder_tests.cpp
        INCLUDES src third_party
        INCLUDES_BEFORE ${tiff_raster_decoder_before}
        LIBRARIES ${tiff_raster_decoder_libs}
        DEFINES ${tiff_raster_decoder_defs}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME jpeg_mpf
        SOURCES tests/jpeg_mpf_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME display_image_portable
        SOURCES tests/codecs/display_image_portable_tests.cpp
        INCLUDES tests src third_party
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core rawlab_jpeg rawlab_spng ${SONY2FUJI_TIFF_TARGET} ZLIB::ZLIB
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME x3f_render
        SOURCES tests/x3f_render_tests.cpp
        LIBRARIES sony2fuji_core
        DEFINES TEST_SYNTHETIC_X3F="${CMAKE_CURRENT_BINARY_DIR}/synthetic-merrill.x3f"
        LABELS x3f raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_X3F)
        # 仓库不收 X3F 文件：由 Rust 测试的构造器现做一张，EditModelTests.swift 也从构建目录读它。
        find_program(RAWLAB_RUSTC rustc HINTS "$ENV{HOME}/.cargo/bin" REQUIRED)
        set(x3f_photo_source "${x3f_source}/src/native/wb_tests/synthetic_photo.rs")
        set(x3f_photo_builder "${CMAKE_CURRENT_BINARY_DIR}/synthetic-x3f-builder${CMAKE_EXECUTABLE_SUFFIX}")
        add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/synthetic-merrill.x3f"
            COMMAND "${RAWLAB_RUSTC}" --edition 2021 "${x3f_photo_source}" -o "${x3f_photo_builder}"
            COMMAND "${x3f_photo_builder}" "${CMAKE_CURRENT_BINARY_DIR}/synthetic-merrill.x3f"
            DEPENDS "${x3f_photo_source}"
            VERBATIM)
        target_sources(x3f_render_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/synthetic-merrill.x3f")
    endif()
    rawlab_add_test(
        NAME jpeg_size_estimate
        SOURCES tests/jpeg_size_estimate_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_X3F)
        rawlab_add_test(
            NAME x3f_bridge_contracts
            COMMAND "${CMAKE_COMMAND}" -E env ${x3f_environment}
                "${RAWLAB_CARGO}" test --release --locked --offline
                --manifest-path "${x3f_source}/Cargo.toml" --target "${RAWLAB_X3F_RUST_TARGET}"
            LABELS x3f contracts ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME x3f_parallel_contracts
            COMMAND "${CMAKE_COMMAND}" -E env ${x3f_environment}
                "${RAWLAB_CARGO}" test --release --locked --offline
                --manifest-path "${x3f_source}/Cargo.toml" --target "${RAWLAB_X3F_RUST_TARGET}"
                -p x3f-sys --lib parallel
            LABELS x3f contracts ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        # 上游的逐位原生参考来自 ARM64 macOS；MSVC 软件 FMA/libm 的末位不同。
        if(RAWLAB_X3F_RUST_TARGET STREQUAL "aarch64-apple-darwin")
            rawlab_add_test(
                NAME x3f_decoder_contracts
                COMMAND "${CMAKE_COMMAND}" -E env ${x3f_environment}
                    "${RAWLAB_CARGO}" test --release --locked --offline
                    --manifest-path "${x3f_source}/Cargo.toml" --target "${RAWLAB_X3F_RUST_TARGET}"
                    -p x3f-sys --lib
                LABELS x3f contracts arm64_only ci_macos_arm64
            )
        endif()
    endif()
    rawlab_add_test(
        NAME raw_formats
        TARGET raw_format_tests
        SOURCES tests/raw_format_tests.cpp
        INCLUDES ${LIBRAW_INCLUDE_DIRS} src
        LIBRARIES ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY}
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(SONY2FUJI_TEST_FORMAT_DIRECTORY "" CACHE PATH "External CC0 RAW format fixtures (never bundled)")
    rawlab_add_test(
        NAME raw_format_photos
        COMMAND raw_format_tests "${SONY2FUJI_TEST_FORMAT_DIRECTORY}"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    # 发布门禁样片（scripts/release/raw_gate.py）：每个样片一个测试，进程隔离，单个样片崩溃不掩盖其余结果。
    set(SONY2FUJI_TEST_RAW_GATE_DIRECTORY "" CACHE PATH "External raw.pixls.us release-gate samples (never bundled)")
    set(RAWLAB_RAW_GATE_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/raw-gate-samples.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RAWLAB_RAW_GATE_MANIFEST}")
    add_executable(raw_gate_tests tests/raw_gate_tests.cpp)
    target_include_directories(raw_gate_tests PRIVATE src third_party)
    target_link_libraries(raw_gate_tests sony2fuji_core)
    file(READ "${RAWLAB_RAW_GATE_MANIFEST}" rawlab_raw_gate_json)
    string(JSON rawlab_raw_gate_count LENGTH "${rawlab_raw_gate_json}" samples)
    math(EXPR rawlab_raw_gate_last "${rawlab_raw_gate_count} - 1")
    foreach(rawlab_raw_gate_index RANGE ${rawlab_raw_gate_last})
        string(JSON rawlab_raw_gate_id GET "${rawlab_raw_gate_json}" samples ${rawlab_raw_gate_index} id)
        string(JSON rawlab_raw_gate_file GET "${rawlab_raw_gate_json}" samples ${rawlab_raw_gate_index} file)
        rawlab_add_test(
            NAME raw_gate_${rawlab_raw_gate_id}
            COMMAND raw_gate_tests "${RAWLAB_RAW_GATE_MANIFEST}" "${SONY2FUJI_TEST_RAW_GATE_DIRECTORY}" "${rawlab_raw_gate_file}"
            SKIP_RETURN_CODE 77
            LABELS raw external_raw raw_gate ci_macos_arm64 ci_macos_x86_64
        )
    endforeach()
    if(SONY2FUJI_LIBRAW_RAWLAB_PATCHES)
        rawlab_add_test(
            NAME sony_arw6
            SOURCES tests/sony_arw6_tests.cpp
            INCLUDES ${LIBRAW_INCLUDE_DIRS}
            LIBRARIES ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY}
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME pana8_tiles
            SOURCES tests/pana8_tiles_tests.cpp
            INCLUDES ${LIBRAW_INCLUDE_DIRS}
            LIBRARIES ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY}
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        set(SONY2FUJI_TEST_LIBRAW_SOURCE "${LIBRAW_SOURCE_DIR}" CACHE PATH "Patched LibRaw source for decoder boundary tests")
        if(EXISTS "${SONY2FUJI_TEST_LIBRAW_SOURCE}/src/decoders/sony_arw6.cpp")
            # 编译仓库内的解码器源码；LibRaw 源码树只提供内部头文件，避免测到过期副本。
            set(arw6_bounds_opts)
            set(arw6_bounds_link_opts)
            if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
                list(APPEND arw6_bounds_opts -fsanitize=undefined -fno-sanitize-recover=undefined)
                list(APPEND arw6_bounds_link_opts -fsanitize=undefined)
            endif()
            rawlab_add_test(
                NAME sony_arw6_bounds
                SOURCES tests/sony_arw6_bounds_tests.cpp
                INCLUDES "${SONY2FUJI_TEST_LIBRAW_SOURCE}" "${SONY2FUJI_TEST_LIBRAW_SOURCE}/src/decoders"
                DEFINES LIBRAW_NODLL RAWLAB_ARW6_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/third_party/libraw/sony_arw6.cpp"
                LIBRARIES ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY}
                COMPILE_OPTIONS ${arw6_bounds_opts}
                LINK_OPTIONS ${arw6_bounds_link_opts}
                LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
            )
        endif()
        set(SONY2FUJI_TEST_SONY_ARW6 "$ENV{RAWLAB_TEST_SONY_ARW6}" CACHE FILEPATH "External DSC06333.ARW regression photo (never bundled)")
        rawlab_add_test(
            NAME sony_arw6_photo
            COMMAND sony_arw6_tests "${SONY2FUJI_TEST_SONY_ARW6}"
            SKIP_RETURN_CODE 77
            LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    rawlab_add_test(
        NAME nikon_he_codec
        TARGET nikon_he_codec_tests
        SOURCES tests/nikon_he_tests.cpp
            third_party/nikon_he/parser.cpp third_party/nikon_he/entropy.cpp
            third_party/nikon_he/dwt.cpp third_party/nikon_he/output.cpp
        INCLUDES third_party/nikon_he
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    add_executable(nikon_he_reference_tests tests/nikon_he_reference_tests.cpp)
    target_link_libraries(nikon_he_reference_tests sony2fuji_core)
    if(Python3_EXECUTABLE)
        rawlab_add_test(
            NAME libraw_patch_stamp
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_libraw_patch_stamp.py"
                --cmake "${CMAKE_COMMAND}"
            LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    set(rendered_dng_defs)
    if(SONY2FUJI_ENABLE_DNGSDK AND SONY2FUJI_ENABLE_LENSFUN)
        list(APPEND rendered_dng_defs TEST_LENS_SDK_DNG TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    if(SONY2FUJI_ENABLE_LENSFUN AND SONY2FUJI_ENABLE_WAVELET_DENOISE)
        list(APPEND rendered_dng_defs TEST_LENS_WAVELET_DNG TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    rawlab_add_test(
        NAME rendered_dng
        SOURCES tests/rendered_dng_tests.cpp
        DEFINES ${rendered_dng_defs}
        LIBRARIES sony2fuji_core
        LABELS raw hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE AND NOT IOS)
        rawlab_add_test(
            NAME rendered_dng_imageio
            SOURCES tests/rendered_dng_imageio_tests.mm
            COMPILE_OPTIONS -fobjc-arc
            LIBRARIES sony2fuji_core "-framework Foundation" "-framework ImageIO" "-framework CoreGraphics"
            LABELS raw hdr ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    if(SONY2FUJI_ENABLE_LENSFUN AND SONY2FUJI_ENABLE_WAVELET_DENOISE)
        rawlab_add_test(
            NAME rendered_dng_lens_wavelet
            COMMAND rendered_dng_tests "${SONY2FUJI_TEST_LENS_WAVELET_RAW}"
            SKIP_RETURN_CODE 77
            LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    add_executable(raw_reuse_tests tests/raw_reuse_tests.cpp)
    target_link_libraries(raw_reuse_tests sony2fuji_core)
    rawlab_add_test(
        NAME raw_reuse
        COMMAND raw_reuse_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    add_executable(raw_cache_preview_tests tests/raw_cache_preview_tests.cpp)
    target_link_libraries(raw_cache_preview_tests sony2fuji_core)
    target_compile_definitions(raw_cache_preview_tests PRIVATE TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    rawlab_add_test(
        NAME raw_cache_preview
        COMMAND raw_cache_preview_tests
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_cache_preview_raw
        COMMAND raw_cache_preview_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    add_executable(raw_active_area_tests tests/raw_active_area_tests.cpp)
    target_link_libraries(raw_active_area_tests sony2fuji_core)
    if(SONY2FUJI_LIBRAW_RAWLAB_PATCHES)
        rawlab_add_test(
            NAME raw_active_area_metadata
            COMMAND raw_active_area_tests
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME raw_active_area_sony
            COMMAND raw_active_area_tests "${SONY2FUJI_TEST_SONY_ASPECT_RAW}"
            SKIP_RETURN_CODE 77
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    rawlab_add_test(
        NAME raw_demosaic
        SOURCES tests/raw_demosaic_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_frontend_quality
        SOURCES tests/raw_frontend_quality_tests.cpp
        INCLUDES third_party
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    add_executable(raw_decode_benchmark tests/raw_decode_benchmark.cpp)
    target_include_directories(raw_decode_benchmark PRIVATE third_party)
    target_link_libraries(raw_decode_benchmark sony2fuji_core)
    add_executable(vng_parallel_tests tests/vng_parallel_tests.cpp)
    target_include_directories(vng_parallel_tests PRIVATE ${LIBRAW_INCLUDE_DIRS})
    target_link_libraries(vng_parallel_tests PRIVATE ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY})
    rawlab_add_test(
        NAME vng_parallel_single
        COMMAND vng_parallel_tests
        ENVIRONMENT "OMP_NUM_THREADS=1"
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME vng_parallel_multi
        COMMAND vng_parallel_tests
        ENVIRONMENT "OMP_NUM_THREADS=4"
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    # 条带 AAHD 的回调与取消语义来自 RawLab 补丁；未打补丁的系统 LibRaw 跳过。
    if(SONY2FUJI_LIBRAW_RAWLAB_PATCHES)
        add_executable(aahd_parallel_tests tests/aahd_parallel_tests.cpp)
        target_include_directories(aahd_parallel_tests PRIVATE ${LIBRAW_INCLUDE_DIRS})
        target_link_libraries(aahd_parallel_tests PRIVATE ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY})
        rawlab_add_test(
            NAME aahd_parallel_single
            COMMAND aahd_parallel_tests
            ENVIRONMENT "OMP_NUM_THREADS=1"
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME aahd_parallel_multi
            COMMAND aahd_parallel_tests
            ENVIRONMENT "OMP_NUM_THREADS=4"
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    rawlab_add_test(
        NAME raw_thread_safety
        SOURCES tests/raw_thread_safety_tests.cpp
        LIBRARIES sony2fuji_core Threads::Threads
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_demosaic_xtrans
        COMMAND raw_demosaic_tests "${SONY2FUJI_TEST_NON_BAYER_RAW}"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    add_executable(raw_smoke tests/raw_smoke.cpp)
    target_link_libraries(raw_smoke sony2fuji_core)
    if(SONY2FUJI_ENABLE_DNGSDK)
        target_compile_definitions(raw_smoke PRIVATE SONY2FUJI_ENABLE_DNGSDK)
    endif()
    add_executable(dng_jxl_tests tests/dng_jxl_tests.cpp)
    target_compile_definitions(dng_jxl_tests PRIVATE TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    target_link_libraries(dng_jxl_tests sony2fuji_core)
    if(SONY2FUJI_ENABLE_DNGSDK)
        target_compile_definitions(dng_jxl_tests PRIVATE SONY2FUJI_ENABLE_DNGSDK)
        rawlab_add_test(
            NAME dng_jxl
            COMMAND dng_jxl_tests
            LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    set(raw_open_dng_sdk_defines TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    if(SONY2FUJI_ENABLE_DNGSDK)
        list(APPEND raw_open_dng_sdk_defines SONY2FUJI_ENABLE_DNGSDK)
    endif()
    rawlab_add_test(
        NAME raw_open_dng_sdk
        SOURCES tests/raw_open_dng_sdk_tests.cpp
        INCLUDES src third_party
        DEFINES ${raw_open_dng_sdk_defines}
        LIBRARIES sony2fuji_core
        LABELS raw core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_unpack_fallback
        SOURCES tests/codecs/raw_unpack_fallback_tests.cpp
        INCLUDES tests src third_party
        LIBRARIES sony2fuji_core
        LABELS raw core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_unpack_fallback_dng_sdk
        COMMAND raw_unpack_fallback_tests --dng-sdk-retry
        SKIP_RETURN_CODE 77
        LABELS raw core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    add_executable(highlight_regression tests/highlight_regression.cpp)
    target_link_libraries(highlight_regression sony2fuji_core)
    rawlab_add_test(
        NAME sony_highlights
        COMMAND highlight_regression
            --default-raw "${CMAKE_CURRENT_SOURCE_DIR}/examples/DSC06251.ARW"
            "${CMAKE_CURRENT_SOURCE_DIR}/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME raw_input
        COMMAND raw_smoke "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME dji_raw
        COMMAND raw_smoke --default-raw "${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG"
        SKIP_RETURN_CODE 77
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tiff_encoder
        SOURCES tests/tiff_encoder_tests.cpp
        DEFINES TEST_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples"
        INCLUDES src third_party
        LIBRARIES sony2fuji_core ${SONY2FUJI_TIFF_TARGET} ZLIB::ZLIB
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_detail
        SOURCES tests/raw_detail_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME libraw_mobile_parallel
        SOURCES tests/libraw_mobile_parallel_tests.cpp
        INCLUDES src ${LIBRAW_INCLUDE_DIRS}
        LIBRARIES sony2fuji_core ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY}
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(xtrans_demosaic_defs TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    if(SONY2FUJI_ENABLE_LENSFUN)
        list(APPEND xtrans_demosaic_defs SONY2FUJI_ENABLE_LENSFUN)
    endif()
    rawlab_add_test(
        NAME xtrans_demosaic
        SOURCES tests/codecs/xtrans_demosaic_tests.cpp
        INCLUDES tests src third_party
        DEFINES ${xtrans_demosaic_defs}
        LIBRARIES sony2fuji_core
        LABELS raw core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
endif()
