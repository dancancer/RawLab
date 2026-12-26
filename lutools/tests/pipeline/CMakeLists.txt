if(NOT IOS AND NOT ANDROID)
    rawlab_add_test(
        NAME pinned_source_atomic_write
        SOURCES tests/pinned_source_atomic_write_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME cpu_workspace
        SOURCES tests/cpu_workspace_tests.cpp
        LIBRARIES sony2fuji_core
        ARGS "${CMAKE_CURRENT_SOURCE_DIR}/flog-2-new/FLog2_to_Velvia_65grid_V.1.00.cube"
        LABELS core lut ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME color_contracts
        TARGET core_tests
        SOURCES tests/core_tests.cpp
        DEFINES TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        LIBRARIES sony2fuji_core Threads::Threads
        LABELS core contracts ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME color_contracts_raw
        COMMAND core_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME processing_cancellation
        SOURCES tests/processing_cancellation_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME image_stats
        SOURCES tests/image_stats_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME image_data_bounds_release
        SOURCES tests/image_data_bounds_release_tests.cpp
        DEFINES NDEBUG
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(MSVC)
        set(pipeline_ai_rollback_opts /W4 /utf-8 /USONY2FUJI_ENABLE_METAL /USONY2FUJI_ENABLE_GLES /USONY2FUJI_ENABLE_D3D11)
        set(pipeline_ai_rollback_defs SONY2FUJI_ENABLE_AI_DENOISE NOMINMAX)
    else()
        set(pipeline_ai_rollback_opts -Wall -Wextra -USONY2FUJI_ENABLE_METAL -USONY2FUJI_ENABLE_GLES -USONY2FUJI_ENABLE_D3D11)
        set(pipeline_ai_rollback_defs SONY2FUJI_ENABLE_AI_DENOISE)
    endif()
    set(pipeline_ai_rollback_includes ${LIBRAW_INCLUDE_DIRS})
    if(SONY2FUJI_LIBRAW_TARGET AND TARGET ${SONY2FUJI_LIBRAW_TARGET})
        list(APPEND pipeline_ai_rollback_includes
            "$<TARGET_PROPERTY:${SONY2FUJI_LIBRAW_TARGET},INTERFACE_INCLUDE_DIRECTORIES>")
    endif()
    rawlab_add_test(
        NAME pipeline_ai_rollback
        SOURCES tests/pipeline_ai_rollback_tests.cpp src/pipeline/sdr/pipeline_ai.cpp
        INCLUDES_BEFORE tests/ai_stub
        INCLUDES ${pipeline_ai_rollback_includes}
        DEFINES ${pipeline_ai_rollback_defs}
        COMPILE_OPTIONS ${pipeline_ai_rollback_opts}
        LABELS ai core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_GPU AND (APPLE OR WIN32))
        add_executable(acceleration_tests tests/acceleration_tests.cpp)
        target_link_libraries(acceleration_tests sony2fuji_core)
        if(WIN32)
            rawlab_add_test(
                NAME acceleration_sony_windows
                COMMAND acceleration_tests
                    "${SONY2FUJI_TEST_RAW}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube"
                SKIP_RETURN_CODE 77
                LABELS gpu d3d11 hw_gpu
            )
            rawlab_add_test(
                NAME acceleration_sony_bundled_2383
                COMMAND acceleration_tests
                    "${SONY2FUJI_TEST_RAW}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/../Shared/BundledLooks/RawLab_look_2383_sRGB_v1.cube"
                SKIP_RETURN_CODE 77
                LABELS gpu d3d11 hw_gpu
            )
        endif()
        foreach(fixture "${CMAKE_CURRENT_SOURCE_DIR}/examples/DSC06251.ARW" "${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG")
            get_filename_component(fixture_name "${fixture}" NAME_WE)
            if(APPLE)
                set(accel_labels gpu metal ci_macos_arm64 ci_macos_x86_64)
            else()
                set(accel_labels gpu d3d11 hw_gpu)
            endif()
            rawlab_add_test(
                NAME acceleration_${fixture_name}
                COMMAND acceleration_tests --default-raw "${fixture}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube"
                SKIP_RETURN_CODE 77
                LABELS ${accel_labels}
            )
        endforeach()
    endif()
    rawlab_add_test(
        NAME cpu_parallel_determinism
        SOURCES tests/cpu_parallel_determinism_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME cpu_simd_strip
        SOURCES tests/cpu_simd_strip_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME cpu_parallel_determinism_raw
        COMMAND cpu_parallel_determinism_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    if(SONY2FUJI_ENABLE_WAVELET_DENOISE)
        rawlab_add_test(
            NAME processing_version
            SOURCES tests/processing_version_tests.cpp
            INCLUDES third_party
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LIBRARIES sony2fuji_core
            LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME processing_session
            SOURCES tests/processing_session_tests.cpp
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LIBRARIES sony2fuji_core
            LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        add_executable(processing_export_probe EXCLUDE_FROM_ALL tests/processing_export_probe.cpp)
        target_link_libraries(processing_export_probe sony2fuji_core)
    endif()
    add_executable(render_benchmark tests/render_benchmark.cpp)
    target_link_libraries(render_benchmark sony2fuji_core)
    rawlab_add_test(
        NAME preview_exposure_cache
        SOURCES tests/preview_exposure_cache_tests.cpp
        DEFINES TEST_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME basic_tone_field_cache
        SOURCES tests/basic_tone_field_cache_tests.cpp
        INCLUDES src
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME clarity_field_cache
        SOURCES tests/clarity_field_cache_tests.cpp
        INCLUDES src
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME wb_interactive_viewport
        SOURCES tests/wb_interactive_viewport_tests.cpp
        INCLUDES src
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME perf_invariants
        SOURCES tests/perf_invariants_tests.cpp
        INCLUDES src tests
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        RUN_SERIAL
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME session_boundary
        SOURCES tests/session_boundary_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME local_masks_contract
        SOURCES tests/local_masks_contract_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raster_mask
        SOURCES tests/pipeline/raster_mask_tests.cpp
        INCLUDES . src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME agent_mask_edit
        SOURCES tests/pipeline/agent_mask_edit_tests.cpp
        DEFINES SHARED_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/fixtures"
        INCLUDES . src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME object_mask_rules
        SOURCES tests/pipeline/object_mask_rules_tests.cpp
        INCLUDES . src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME spot_heal_engine
        SOURCES tests/spot_heal_engine_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME local_masks_engine
        SOURCES tests/local_masks_engine_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME local_masks_brush_cache
        SOURCES tests/pipeline/local_masks_brush_cache_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME f16_core_consolidation
        SOURCES tests/f16_core_consolidation_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME cpu_executor
        SOURCES tests/cpu_executor_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hwy_smoke
        SOURCES tests/hwy_smoke_tests.cpp
        INCLUDES src tests
        LIBRARIES sony2fuji_core rawlab_hwy
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
endif()
