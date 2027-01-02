if(NOT IOS)
    foreach(contract_test lut_contract lut_contract_render lut_compatibility lut_guided_import)
        rawlab_add_test(
            NAME ${contract_test}
            SOURCES tests/${contract_test}_tests.cpp
            INCLUDES third_party
            LIBRARIES sony2fuji_core
            LABELS core lut contracts ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endforeach()
    rawlab_add_test(
        NAME lut_parser
        SOURCES tests/lut_parser_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS core lut ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(hsl_boundary_libs)
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND hsl_boundary_libs ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    rawlab_add_test(
        NAME hsl_boundary
        SOURCES tests/hsl_boundary_tests.cpp src/domain/color/photo_color.cpp src/domain/color/color_converter.cpp
        LIBRARIES ${hsl_boundary_libs}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    foreach(contract default off fast)
        set(look_test look_exactness)
        set(look_labels core lut ci_macos_arm64 ci_macos_x86_64)
        if(NOT contract STREQUAL default)
            if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
                continue()
            endif()
            set(look_test "look_exactness_${contract}")
        else()
            list(APPEND look_labels ci_windows)
        endif()
        set(look_libs)
        if(MINGW)
            list(APPEND look_libs bcrypt)
        endif()
        if(SONY2FUJI_DENOISE_LIBRARIES)
            list(APPEND look_libs ${SONY2FUJI_DENOISE_LIBRARIES})
        endif()
        set(look_opts)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            list(APPEND look_opts -O3)
            if(NOT contract STREQUAL default)
                list(APPEND look_opts "-ffp-contract=${contract}")
            endif()
        endif()
        rawlab_add_test(
            NAME ${look_test}
            SOURCES tests/look_exactness_tests.cpp
                tests/look_lut_oracle.cpp tests/look_gamma_oracle.cpp
                src/domain/color/lut_applicator.cpp src/domain/color/lut_parser.cpp src/domain/color/color_converter.cpp
            LIBRARIES ${look_libs}
            COMPILE_OPTIONS ${look_opts}
            LABELS ${look_labels}
        )
    endforeach()
endif()

if(NOT IOS AND NOT ANDROID)
    rawlab_add_test(
        NAME native_dcp_look
        TARGET dcp_look_tests
        SOURCES tests/dcp_look_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS dcp core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME dcp_compiler
        SOURCES tests/dcp_compiler_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS dcp core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME camera_input_profile
        SOURCES tests/camera_input_profile_tests.cpp
        INCLUDES src
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core ${LIBRAW_LIBRARY} ${DNGSDK_LIBRARY}
        LABELS dcp raw core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_DNGSDK)
        target_compile_definitions(camera_input_profile_tests PRIVATE SONY2FUJI_ENABLE_DNGSDK)
    endif()
    rawlab_add_test(
        NAME camera_input_profile_protocol
        SOURCES tests/camera_input_profile_protocol_tests.cpp
        INCLUDES src third_party
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS dcp raw core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_GPU AND APPLE)
        rawlab_add_test(
            NAME native_dcp_metal
            COMMAND dcp_look_tests --metal
            LABELS dcp metal hw_gpu
        )
    endif()
    rawlab_add_test(
        NAME tone_curve
        SOURCES tests/tone_curve_tests.cpp src/domain/tone/photo_tone_curve.cpp
        INCLUDES third_party
        DEFINES SONY2FUJI_CURVE_REFERENCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/tone-curve-v1-reference.json"
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_curve_hue_preserving
        SOURCES tests/color/tone_curve_hue_preserving_tests.cpp src/domain/tone/photo_tone_curve.cpp
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_curve_new_default_compile_flag
        SOURCES tests/color/tone_curve_hue_preserving_tests.cpp src/domain/tone/photo_tone_curve.cpp
        DEFINES SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING=1 SONY2FUJI_EXPECT_COMPILED_HUE_PRESERVING_DEFAULT=1
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_curve_api
        SOURCES tests/tone_curve_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_curve_pipeline
        SOURCES tests/color/tone_curve_pipeline_tests.cpp
        INCLUDES src tests third_party
        DEFINES SONY2FUJI_DEFAULT_RAW_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_curve_raw
        COMMAND tone_curve_api_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME tone_curve_recipe
        SOURCES tests/tone_curve_recipe_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    set(tone_libs rawlab_hwy)
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND tone_libs ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    rawlab_add_test(
        NAME basic_controls_v3
        SOURCES tests/basic_controls_v3_tests.cpp
            src/domain/tone/photo_basic_controls_v3.cpp src/domain/effects/photo_atmosphere.cpp src/domain/effects/photo_dehaze_v5.cpp src/domain/effects/photo_clarity_v5.cpp src/domain/effects/photo_texture_v5.cpp src/backends/cpu_hwy/simd_hwy.cpp
        LIBRARIES ${tone_libs}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME auto_adjust
        SOURCES tests/color/auto_adjust_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME auto_adjust_abi
        SOURCES tests/color/auto_adjust_abi_tests.cpp
        DEFINES SONY2FUJI_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME auto_adjust_abi_ai
        COMMAND auto_adjust_abi_tests --ai-no-model
        SKIP_RETURN_CODE 77
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME display_v5_exposure_wb
        SOURCES tests/color/display_v5_exposure_wb_tests.cpp
        INCLUDES src third_party
        DEFINES SONY2FUJI_DISPLAY_V5_WB_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/fixtures/display-v5-wb-scale-v1.json"
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME display_v5_10b
        SOURCES tests/color/display_v5_10b_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME processing_migration
        SOURCES tests/processing_migration_tests.cpp src/domain/recipe/processing_migration.cpp
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME processing_migration_api
        SOURCES tests/processing_migration_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME atmosphere
        SOURCES tests/atmosphere_tests.cpp src/domain/effects/photo_atmosphere.cpp src/domain/effects/photo_dehaze_v5.cpp src/domain/effects/photo_clarity_v5.cpp src/domain/effects/photo_texture_v5.cpp src/backends/cpu_hwy/simd_hwy.cpp
        INCLUDES third_party
        DEFINES SONY2FUJI_ATMOSPHERE_REFERENCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/atmosphere-v1-reference.json"
        LIBRARIES ${tone_libs}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME atmosphere_api
        SOURCES tests/atmosphere_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    add_executable(atmosphere_quality_probe tests/atmosphere_quality_probe.cpp)
    target_link_libraries(atmosphere_quality_probe sony2fuji_core)
    rawlab_add_test(
        NAME atmosphere_raw
        COMMAND atmosphere_api_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME tone_controls
        SOURCES tests/tone_controls_tests.cpp src/domain/tone/photo_tone_controls.cpp
        INCLUDES third_party
        DEFINES SONY2FUJI_TONE_REFERENCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/tone-controls-v1-reference.json"
        LIBRARIES ${tone_libs}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_controls_api
        SOURCES tests/tone_controls_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_controls_raw
        COMMAND tone_controls_api_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME tone_recipe
        SOURCES tests/tone_recipe_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME color_grading
        SOURCES tests/color_grading_tests.cpp src/domain/color/photo_color_grading.cpp
        INCLUDES third_party
        DEFINES SONY2FUJI_GRADING_REFERENCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/color-grading-v1-reference.json"
        LIBRARIES ${tone_libs}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME color_grading_api
        SOURCES tests/color_grading_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME color_grading_raw
        COMMAND color_grading_api_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME color_grading_recipe
        SOURCES tests/color_grading_recipe_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hsl_probe
        SOURCES tests/hsl_probe_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME hsl_probe_raw
        COMMAND hsl_probe_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME photo_color_science
        SOURCES tests/photo_color_science_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE AND SONY2FUJI_ENABLE_GPU)
        rawlab_add_test(
            NAME metal_color_science
            COMMAND photo_color_science_tests --metal
            ENVIRONMENT
                "MTL_SHADER_VALIDATION=1"
                "MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1"
                "MTL_SHADER_VALIDATION_ABORT_ON_FAULT=1"
            LABELS gpu metal metal_arm64 ci_macos_arm64
        )
    endif()
    rawlab_add_test(
        NAME photo_color
        SOURCES tests/photo_color_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_color_raw
        COMMAND photo_color_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME photo_effects
        SOURCES tests/photo_effects_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_film_optics_tests
        TARGET photo_film_optics_tests
        SOURCES tests/photo_film_optics_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME srgb_look
        SOURCES tests/srgb_look_tests.cpp
        DEFINES BUNDLED_LOOKS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/BundledLooks"
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core lut hw_gpu ci_macos_arm64 ci_macos_x86_64
    )
    if(SONY2FUJI_ENABLE_WAVELET_DENOISE)
        rawlab_add_test(
            NAME wp3_gamut_compression
            SOURCES tests/wp3_gamut_compression_tests.cpp
            LIBRARIES sony2fuji_core
            LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME wp3_appendix_clamps
            SOURCES tests/wp3_appendix_clamps_tests.cpp
            LIBRARIES sony2fuji_core
            LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    add_executable(white_balance_tests tests/white_balance_tests.cpp)
    target_link_libraries(white_balance_tests sony2fuji_core)
    rawlab_add_test(
        NAME camera_white_balance
        COMMAND white_balance_tests
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_white_balance
        COMMAND white_balance_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS core external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME dng_white_balance
        COMMAND white_balance_tests --default-raw "${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG"
        SKIP_RETURN_CODE 77
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME export_color_delivery
        SOURCES tests/export_color_delivery_tests.cpp
        INCLUDES src
        LIBRARIES sony2fuji_core rawlab_jpeg
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME icc_profiles
        SOURCES tests/icc_profiles_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core rawlab_spng ${SONY2FUJI_TIFF_TARGET}
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME wide_gamut_export
        SOURCES tests/wide_gamut_export_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        INCLUDES src third_party
        LIBRARIES sony2fuji_core rawlab_jpeg rawlab_spng ${SONY2FUJI_TIFF_TARGET} ZLIB::ZLIB
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe d6 ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
endif()
