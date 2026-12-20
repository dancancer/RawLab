if(NOT IOS AND NOT ANDROID)
    add_executable(denoise_quality_probe tests/denoise_quality_probe.cpp src/cli/raw_info.cpp)
    target_include_directories(denoise_quality_probe PRIVATE third_party)
    target_compile_definitions(denoise_quality_probe PRIVATE
        QUALITY_COMPILER="${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}"
        QUALITY_BUILD_TYPE="$<CONFIG>")
    target_link_libraries(denoise_quality_probe sony2fuji_core)
    add_executable(denoise_sharpen_probe tests/denoise_sharpen_probe.cpp)
    target_include_directories(denoise_sharpen_probe PRIVATE third_party)
    target_link_libraries(denoise_sharpen_probe sony2fuji_core)
    if(SONY2FUJI_ENABLE_GPU AND APPLE)
        add_executable(denoise_display_probe tests/denoise_display_probe.cpp)
        target_include_directories(denoise_display_probe PRIVATE third_party)
        target_link_libraries(denoise_display_probe sony2fuji_core)
    endif()
    rawlab_add_test(
        NAME denoise_quality_metrics
        SOURCES tests/denoise_quality_metrics_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME noise_aware_sharpen
        SOURCES tests/noise_aware_sharpen_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(sharpen_disabled_undefs -USONY2FUJI_ENABLE_CHROMA_DENOISE -USONY2FUJI_ENABLE_WAVELET_DENOISE -USONY2FUJI_ENABLE_METAL)
    set(metal_undef -USONY2FUJI_ENABLE_METAL)
    if(MSVC)
        set(sharpen_disabled_undefs /USONY2FUJI_ENABLE_CHROMA_DENOISE /USONY2FUJI_ENABLE_WAVELET_DENOISE /USONY2FUJI_ENABLE_METAL)
        set(metal_undef /USONY2FUJI_ENABLE_METAL)
    endif()
    rawlab_add_test(
        NAME noise_aware_sharpen_disabled
        SOURCES tests/noise_aware_sharpen_tests.cpp src/pipeline/sdr/noise_aware_sharpen.cpp
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${sharpen_disabled_undefs}
        LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_CHROMA_DENOISE OR SONY2FUJI_ENABLE_WAVELET_DENOISE)
        rawlab_add_test(
            NAME noise_aware_sharpen_cpu_only
            SOURCES tests/noise_aware_sharpen_tests.cpp src/pipeline/sdr/noise_aware_sharpen.cpp
            LIBRARIES ${SONY2FUJI_DENOISE_LIBRARIES}
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${metal_undef}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME noise_aware_sharpen_failure
            SOURCES tests/noise_aware_sharpen_failure_tests.cpp src/pipeline/sdr/noise_aware_sharpen.cpp
            LIBRARIES ${SONY2FUJI_DENOISE_LIBRARIES}
            # 此目标链接 GPU 替身，CPU 异常与调用方回退测试不依赖 Metal 设备。
            DEFINES SONY2FUJI_ENABLE_METAL
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        if(SONY2FUJI_ENABLE_GPU AND APPLE)
            rawlab_add_test(
                NAME noise_aware_sharpen_metal
                COMMAND noise_aware_sharpen_tests --metal
                LABELS denoise metal ci_macos_arm64 ci_macos_x86_64
            )
            rawlab_add_test(
                NAME noise_aware_sharpen_metal_failure
                SOURCES tests/noise_aware_sharpen_metal_failure_tests.mm
                    src/pipeline/sdr/noise_aware_sharpen.cpp src/backends/gpu/metal/metal_sharpen.mm
                    "${SONY2FUJI_METAL_EMBEDDED_CPP}"
                LIBRARIES ${SONY2FUJI_DENOISE_LIBRARIES} "-framework Metal" "-framework Foundation"
                COMPILE_OPTIONS -UNDEBUG
                DEFINES SONY2FUJI_TEST_P3_READBACK
                SKIP_RETURN_CODE 77
                LABELS denoise metal ci_macos_arm64 ci_macos_x86_64
            )
        endif()
    endif()
    set(WAVELET_DIAGNOSTIC_TEST_SOURCES tests/wavelet_diagnostics_tests.cpp
        src/pipeline/sdr/wavelet_denoise.cpp src/domain/effects/noise_model.cpp src/base/luma_noise_model.cpp src/domain/color/color_converter.cpp)
    set(wavelet_diag_libs)
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND wavelet_diag_libs ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    set(wavelet_undef -USONY2FUJI_ENABLE_WAVELET_DENOISE)
    if(MSVC)
        set(wavelet_undef /USONY2FUJI_ENABLE_WAVELET_DENOISE)
    endif()
    rawlab_add_test(
        NAME wavelet_diagnostics_disabled
        SOURCES ${WAVELET_DIAGNOSTIC_TEST_SOURCES}
        LIBRARIES ${wavelet_diag_libs}
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${wavelet_undef}
        LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    # 共享噪声模型与 v4 捕获锐化是纯 C++，不依赖可选的降噪构建（OpenCV 部分只在小波构建里另外测）。
    rawlab_add_test(
        NAME noise_model
        SOURCES tests/noise_model_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
        LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME capture_sharpening
        SOURCES tests/capture_sharpening_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME dual_demosaic
        SOURCES tests/dual_demosaic_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
        LABELS raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_WAVELET_DENOISE)
        rawlab_add_test(
            NAME eaw_denoise
            SOURCES tests/eaw_denoise_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME eaw_gpu
            SOURCES tests/eaw_gpu_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            SKIP_RETURN_CODE 77
            LABELS gpu denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME eaw_failure
            SOURCES tests/eaw_failure_tests.cpp
            LIBRARIES sony2fuji_core
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wavelet_noise_model
            SOURCES tests/wavelet_noise_model_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wavelet_luminance
            SOURCES tests/wavelet_luminance_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wavelet_chroma
            SOURCES tests/wavelet_chroma_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wavelet_restore
            SOURCES tests/wavelet_restore_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        if(UNIX AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|AARCH64|ARM64|arm64)")
            # 62.9 MP 实测单独运行，避免普通 CTest 并发叠加大图内存。
            add_executable(wavelet_legacy_memory_tests EXCLUDE_FROM_ALL tests/wavelet_legacy_memory_tests.cpp)
            target_link_libraries(wavelet_legacy_memory_tests sony2fuji_core)
        endif()
        rawlab_add_test(
            NAME wavelet_diagnostics
            SOURCES ${WAVELET_DIAGNOSTIC_TEST_SOURCES} src/backends/cpu_hwy/eaw_hwy.cpp
            LIBRARIES ${SONY2FUJI_DENOISE_LIBRARIES} rawlab_hwy
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} ${RAWLAB_OPT_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    if(Python3_Interpreter_FOUND)
        rawlab_add_test(
            NAME denoise_quality_runner
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_denoise_quality.py" --probe $<TARGET_FILE:denoise_quality_probe>
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    if(SONY2FUJI_ENABLE_GPU AND (APPLE OR WIN32) AND SONY2FUJI_ENABLE_CHROMA_DENOISE AND SONY2FUJI_ENABLE_WAVELET_DENOISE)
        rawlab_add_test(
            NAME metal_denoise
            SOURCES tests/metal_denoise_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            SKIP_RETURN_CODE 77
            LABELS gpu metal denoise hw_gpu
        )
    endif()
    add_executable(raw_noise_tests tests/raw_noise_tests.cpp)
    target_link_libraries(raw_noise_tests sony2fuji_core)
    rawlab_add_test(
        NAME raw_noise
        COMMAND raw_noise_tests "${SONY2FUJI_TEST_RAW}" "${SONY2FUJI_TEST_NON_BAYER_RAW}"
        SKIP_RETURN_CODE 77
        LABELS raw external_raw ci_macos_arm64 ci_macos_x86_64
    )
    if(SONY2FUJI_ENABLE_WAVELET_DENOISE)
        set(wavelet_denoise_defs)
        if(NOT SONY2FUJI_ENABLE_GPU)
            list(APPEND wavelet_denoise_defs TEST_WAVELET_GPU_DISABLED)
        endif()
        rawlab_add_test(
            NAME wavelet_denoise
            SOURCES tests/wavelet_denoise_tests.cpp
            DEFINES ${wavelet_denoise_defs}
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        if(SONY2FUJI_ENABLE_GPU AND (APPLE OR WIN32))
            rawlab_add_test(
                NAME wavelet_fallback
                SOURCES tests/wavelet_fallback_tests.cpp
                LIBRARIES sony2fuji_core
                COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
                ARGS "${SONY2FUJI_TEST_LENS_WAVELET_RAW}"
                SKIP_RETURN_CODE 77
                LABELS denoise external_raw ci_macos_arm64 ci_macos_x86_64
            )
            rawlab_add_test(
                NAME render_filter_release
                COMMAND wavelet_fallback_tests --release-wiring
                LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
            )
        endif()
        rawlab_add_test(
            NAME wavelet_render
            SOURCES tests/wavelet_render_tests.cpp
            DEFINES TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wavelet_cache
            SOURCES tests/wavelet_cache_tests.cpp
            DEFINES TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wavelet_exposure_cache
            COMMAND wavelet_cache_tests "${SONY2FUJI_TEST_RAW}"
            SKIP_RETURN_CODE 77
            LABELS denoise external_raw ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME hsl_wavelet_cache
            SOURCES tests/hsl_wavelet_cache_tests.cpp
            DEFINES TEST_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples"
            LIBRARIES sony2fuji_core
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        add_executable(denoise_cache_benchmark tests/denoise_cache_benchmark.cpp)
        target_link_libraries(denoise_cache_benchmark sony2fuji_core)
    endif()
    if(SONY2FUJI_ENABLE_CHROMA_DENOISE)
        rawlab_add_test(
            NAME chroma_denoise
            SOURCES tests/chroma_denoise_tests.cpp
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS denoise ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
endif()
