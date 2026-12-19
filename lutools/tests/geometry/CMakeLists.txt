if(NOT IOS AND NOT ANDROID)
    set(geometry_libs)
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND geometry_libs ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    rawlab_add_test(
        NAME photo_geometry
        SOURCES tests/photo_geometry_tests.cpp src/domain/geometry/photo_geometry.cpp
        LIBRARIES ${geometry_libs}
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_geometry_exactness
        SOURCES tests/photo_geometry_exactness_tests.cpp
            tests/photo_geometry_oracle.cpp src/domain/geometry/photo_geometry.cpp
        LIBRARIES ${geometry_libs}
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    add_executable(geometry_benchmark
        tests/geometry_benchmark.cpp src/domain/geometry/photo_geometry.cpp)
    target_link_libraries(geometry_benchmark ${geometry_libs} rawlab_cpu_executor)
    rawlab_add_test(
        NAME perspective
        SOURCES tests/perspective_tests.cpp src/domain/geometry/photo_geometry.cpp
        LIBRARIES ${geometry_libs}
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME inspection_geometry_parity
        SOURCES tests/inspection_geometry_parity_tests.cpp src/domain/geometry/photo_geometry.cpp src/domain/geometry/inspection_overlay.cpp src/ffi/inspection_c.cpp
        LIBRARIES ${geometry_libs}
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME inspection_overlay
        SOURCES tests/inspection_overlay_tests.cpp src/domain/geometry/photo_geometry.cpp src/domain/geometry/inspection_overlay.cpp src/ffi/inspection_c.cpp
        LIBRARIES ${geometry_libs}
        LABELS inspection ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raw_focus_point
        SOURCES tests/raw_focus_point_tests.cpp
        INCLUDES src third_party ${LIBRAW_INCLUDE_DIRS}
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core raw ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME perspective_api
        SOURCES tests/perspective_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME perspective_raw
        COMMAND perspective_api_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS geometry external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME geometry_api
        SOURCES tests/geometry_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME geometry_viewport
        SOURCES tests/geometry_viewport_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME geometry_size
        SOURCES tests/geometry_size_tests.cpp src/domain/geometry/photo_geometry.cpp
        LIBRARIES ${geometry_libs}
        LABELS geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    add_executable(geometry_viewport_probe EXCLUDE_FROM_ALL tests/geometry_viewport_probe.cpp)
    target_link_libraries(geometry_viewport_probe sony2fuji_core)
    rawlab_add_test(
        NAME geometry_raw
        COMMAND geometry_api_tests "${SONY2FUJI_TEST_RAW}"
        SKIP_RETURN_CODE 77
        LABELS geometry external_raw ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME viewport_pyramid
        SOURCES tests/viewport_pyramid_tests.cpp
        INCLUDES third_party
        DEFINES TEST_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples" TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME lens_api
        SOURCES tests/lens_api_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            TEST_CONFIGURED_RAW_PATH="${SONY2FUJI_TEST_RAW}"
            TEST_DEFAULT_RAW_PATH="${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG"
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        SKIP_RETURN_CODE 77
        LABELS lens ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_LENSFUN)
        rawlab_add_test(
            NAME display_lens
            SOURCES tests/display_lens_tests.cpp
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS lens ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME lens_correction
            SOURCES tests/lens_correction_tests.cpp
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            LABELS lens ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME lens_database_cache
            SOURCES tests/lens_database_cache_tests.cpp
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LIBRARIES sony2fuji_core
            LABELS lens ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
    rawlab_add_test(
        NAME viewport_roi
        SOURCES tests/viewport_roi_tests.cpp
        DEFINES TEST_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples" TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
endif()
