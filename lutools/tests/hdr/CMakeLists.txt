if(NOT IOS AND NOT ANDROID)
    rawlab_add_test(
        NAME display_render
        SOURCES tests/display_render_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(hdr_render_libs sony2fuji_core)
    set(hdr_render_defs)
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND hdr_render_libs ${SONY2FUJI_DENOISE_LIBRARIES})
        if(SONY2FUJI_ENABLE_CHROMA_DENOISE)
            list(APPEND hdr_render_defs SONY2FUJI_ENABLE_CHROMA_DENOISE)
        endif()
        if(SONY2FUJI_ENABLE_WAVELET_DENOISE)
            list(APPEND hdr_render_defs SONY2FUJI_ENABLE_WAVELET_DENOISE)
        endif()
    endif()
    add_executable(hdr_render_tests tests/hdr_render_tests.cpp)
    target_link_libraries(hdr_render_tests ${hdr_render_libs})
    if(hdr_render_defs)
        target_compile_definitions(hdr_render_tests PRIVATE ${hdr_render_defs})
    endif()
    if(SONY2FUJI_DENOISE_LIBRARIES)
        rawlab_add_test(
            NAME hdr_render_parallel
            COMMAND hdr_render_tests parallel
            LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    foreach(case IN ITEMS identity headroom_fusion tone color rendition effects detail white_balance geometry validation move_reuse look_cache_alternating look_cache_overwrite look_cache_content_addressed)
        rawlab_add_test(
            NAME hdr_render_${case}
            COMMAND hdr_render_tests ${case}
            LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endforeach()
    rawlab_add_test(
        NAME hdr_render_look
        COMMAND hdr_render_tests look "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube"
        LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hdr_render_bundled_silver
        COMMAND hdr_render_tests silver "${CMAKE_CURRENT_SOURCE_DIR}/../Shared/BundledLooks/HDR/HDR Silver.cube"
        LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hdr_stream_geometry
        SOURCES tests/hdr_stream_geometry_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS hdr geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hdr_resample
        SOURCES tests/hdr_resample_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hdr_display_mapping
        SOURCES tests/hdr_display_mapping_tests.cpp
        INCLUDES third_party
        DEFINES SONY2FUJI_HDR_DISPLAY_GOLDENS="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/fixtures/hdr-display-goldens-v1.json"
        LIBRARIES sony2fuji_core
        LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE)
        set(hdr_gpu_labels gpu hdr metal ci_macos_arm64 ci_macos_x86_64)
    elseif(WIN32)
        set(hdr_gpu_labels gpu hdr d3d11 ci_windows)
    else()
        set(hdr_gpu_labels gpu hdr)
    endif()
    rawlab_add_test(
        NAME hdr_gpu
        SOURCES tests/hdr_gpu_tests.cpp
        INCLUDES src
        DEFINES SONY2FUJI_HDR_LOOK_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube"
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        SKIP_RETURN_CODE 77
        LABELS ${hdr_gpu_labels}
    )
    rawlab_add_test(
        NAME hdr_band_planner
        SOURCES tests/hdr_band_planner_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS hdr gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE OR WIN32 OR ANDROID)
        rawlab_add_test(
            NAME hdr_stream
            SOURCES tests/hdr_stream_tests.cpp
            LIBRARIES sony2fuji_core
            ARGS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube"
            LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME hdr_stream_api
            SOURCES tests/hdr_stream_api_tests.cpp
            LIBRARIES sony2fuji_core
            ARGS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube"
            LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    enable_language(C)
    add_library(hdr_c_header_check OBJECT tests/hdr_c_header.c)
    set_target_properties(hdr_c_header_check PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
    rawlab_add_test(
        NAME hdr_api_validation
        TARGET hdr_api_tests
        SOURCES tests/hdr_api_tests.cpp
        LIBRARIES sony2fuji_core
        ARGS
            "${CMAKE_CURRENT_SOURCE_DIR}/../Shared/BundledLooks/HDR/HDR Silver.cube"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube"
        LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME camera_raw_hdr
        SOURCES tests/camera_raw_hdr_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS hdr raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    # 超过旧 128 MP 上限的整幅大图门禁（#933）：没有大图时以 77 跳过。通用 RAW 超过 128 MP 时
    # 也会被采用，这样 Windows 远程验证用 --raw 上传的样张就能直接跑。AI 部分在 ai-denoise.cmake。
    rawlab_add_test(
        NAME large_photo_hdr
        TARGET large_photo_gate_tests
        SOURCES tests/large_photo_gate_tests.cpp
        LIBRARIES sony2fuji_core
        ARGS hdr "${SONY2FUJI_TEST_LARGE_RAW}" "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS hdr raw external_raw slow large_photo ci_macos_arm64 ci_macos_x86_64
    )
    set(proraw_hdr_defs TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    if(SONY2FUJI_ENABLE_DNGSDK)
        list(APPEND proraw_hdr_defs SONY2FUJI_TEST_DNGSDK)
    endif()
    rawlab_add_test(
        NAME proraw_hdr
        SOURCES tests/proraw_hdr_tests.cpp
        DEFINES ${proraw_hdr_defs}
        LIBRARIES sony2fuji_core
        SKIP_RETURN_CODE 77
        LABELS hdr raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_TEST_PORTABLE_HDR)
        set(hdr_portable_srcs tests/hdr_portable_tests.cpp
            src/codecs/hdr/hdr_image_portable.cpp src/codecs/hdr/hdr_heif.cpp src/codecs/hdr/hdr_heif_sdr.cpp src/codecs/hdr/hdr_heif_color.cpp src/codecs/hdr/hdr_metadata.cpp)
        set(hdr_portable_defs TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        if(APPLE)
            list(APPEND hdr_portable_srcs tests/hdr_heif_fixture.mm)
            set_source_files_properties(tests/hdr_heif_fixture.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
            list(APPEND hdr_portable_defs RAWLAB_HDR_TEST_APPLE_AUTHOR)
        endif()
        rawlab_add_test(
            NAME hdr_portable_files
            TARGET hdr_portable_tests
            SOURCES ${hdr_portable_srcs}
            INCLUDES_BEFORE src "${RAWLAB_HDR_LCMS_INCLUDE}" "${RAWLAB_HDR_UHDR_INCLUDE}" "${RAWLAB_HDR_XML_INCLUDE}"
            LIBRARIES sony2fuji_core heif rawlab_lcms
            DEFINES ${hdr_portable_defs}
            LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        if(APPLE)
            foreach(test_name IN ITEMS proraw_hdr hdr_stream_api)
                set(portable_defs TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
                    RAWLAB_HDR_PORTABLE_ADAPTER=1)
                if(SONY2FUJI_ENABLE_DNGSDK)
                    list(APPEND portable_defs SONY2FUJI_TEST_DNGSDK)
                endif()
                set(portable_args)
                set(portable_skip "")
                if(test_name STREQUAL "hdr_stream_api")
                    set(portable_args "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube")
                else()
                    set(portable_skip 77)
                endif()
                rawlab_add_test(
                    NAME ${test_name}_portable
                    TARGET ${test_name}_portable_tests
                    SOURCES tests/${test_name}_tests.cpp
                        src/codecs/hdr/hdr_image_portable.cpp src/codecs/hdr/hdr_heif.cpp src/codecs/hdr/hdr_heif_sdr.cpp src/codecs/hdr/hdr_heif_color.cpp src/codecs/hdr/hdr_metadata.cpp
                    INCLUDES_BEFORE src "${RAWLAB_HDR_LCMS_INCLUDE}" "${RAWLAB_HDR_UHDR_INCLUDE}" "${RAWLAB_HDR_XML_INCLUDE}"
                    LIBRARIES sony2fuji_core heif rawlab_lcms
                    DEFINES ${portable_defs}
                    ARGS ${portable_args}
                    SKIP_RETURN_CODE ${portable_skip}
                    LABELS hdr ci_macos_arm64 ci_macos_x86_64
                )
            endforeach()
        endif()
    endif()
    rawlab_add_test(
        NAME hdr_half_float
        TARGET hdr_half_tests
        SOURCES tests/hdr_half_tests.cpp
        INCLUDES src
        LABELS hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE)
        rawlab_add_test(
            NAME display_image
            SOURCES tests/display_image_tests.cpp
            INCLUDES src
            LIBRARIES sony2fuji_core
            LABELS core hdr ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME display_image_decode_count
            SOURCES tests/display_image_decode_count_tests.cpp
            INCLUDES src
            LIBRARIES sony2fuji_core
            LABELS core hdr ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME hdr_image_decode
            TARGET hdr_image_tests
            SOURCES tests/hdr_image_tests.mm
            INCLUDES src
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            COMPILE_OPTIONS -fobjc-arc
            LIBRARIES sony2fuji_core "-framework Foundation" "-framework CoreImage"
            SKIP_RETURN_CODE 77
            LABELS hdr ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    rawlab_add_test(
        NAME hdr_recipe_roundtrip
        TARGET hdr_recipe_tests
        SOURCES tests/hdr_recipe_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS hdr recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hdr_recipe_native_parity
        TARGET hdr_recipe_native_tests
        SOURCES tests/hdr_recipe_native_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS hdr recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(BUILD_CLI AND Python3_Interpreter_FOUND)
        rawlab_add_test(
            NAME hdr_source_cache
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_hdr_sources.py"
            LABELS hdr cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
endif()
