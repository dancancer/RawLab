if(NOT IOS AND NOT ANDROID)
    rawlab_add_test(
        NAME recipe_wb_abi
        SOURCES tests/recipe_wb_abi_tests.cpp
        LIBRARIES sony2fuji_core
        ARGS "${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG"
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME bsh_diagnostics
        SOURCES tests/bsh_diagnostics_tests.cpp
        INCLUDES third_party
        DEFINES
            SONY2FUJI_AGENT_SCOPES_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/fixtures/agent-scope-metrics-v1.json"
            SONY2FUJI_AGENT_POLICY_SPEC="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/specs/agent-policy-v1.json"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME scopes
        SOURCES tests/scopes_tests.cpp
        LIBRARIES sony2fuji_core Threads::Threads
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME rgba16_api
        SOURCES tests/rgba16_api_tests.cpp
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core hdr ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME sony_ptpip
        SOURCES tests/sony_ptpip_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME sony_ptpip_session
        SOURCES tests/sony_ptpip_session_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_recipe
        SOURCES tests/edit_recipe_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME processing_recipe
        SOURCES tests/processing_recipe_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_recipe_raster
        SOURCES tests/edit_recipe_raster_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        LABELS recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME apply_params_api
        SOURCES tests/apply_params_api_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_recipe_geometry
        SOURCES tests/edit_recipe_geometry_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS recipe geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_recipe_perspective
        SOURCES tests/edit_recipe_perspective_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS recipe geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_pixel_golden
        SOURCES tests/edit_pixel_golden_tests.cpp
        INCLUDES third_party
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE AND SONY2FUJI_ENABLE_GPU)
        rawlab_add_test(
            NAME metal_edit_pixel_golden
            COMMAND edit_pixel_golden_tests --metal
            ENVIRONMENT
                "MTL_SHADER_VALIDATION=1"
                "MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1"
                "MTL_SHADER_VALIDATION_ABORT_ON_FAULT=1"
            LABELS gpu metal metal_arm64 ci_macos_arm64
        )
    endif()
    if(UNIX)
        find_program(RAWLAB_ABI_CLANGXX NAMES clang++)
        find_program(RAWLAB_ABI_BASH NAMES bash)
        if(RAWLAB_ABI_CLANGXX AND RAWLAB_ABI_BASH AND RAWLAB_SHADER_PYTHON)
            rawlab_add_test(
                NAME abi_layout_fixture
                COMMAND "${RAWLAB_SHADER_PYTHON}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/ci/test_abi_layout.py"
                ENVIRONMENT
                    "CXX=${RAWLAB_ABI_CLANGXX}"
                    "RAWLAB_REQUIRE_ABI_CHECK=1"
                LABELS contracts abi ci_macos_arm64 ci_macos_x86_64
            )
        endif()
    endif()
    rawlab_add_test(
        NAME capture_metadata
        SOURCES tests/capture_metadata_tests.cpp
        DEFINES TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
        INCLUDES src third_party
        LIBRARIES sony2fuji_core ZLIB::ZLIB
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME gui_store
        SOURCES tests/gui_store_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_store_sqlite
        SOURCES tests/edit_store_sqlite_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME edit_store_backup
        SOURCES tests/store/edit_store_backup_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME canonical_edit_state
        SOURCES tests/canonical_edit_state_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core hdr recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME master_recipe_overlay
        SOURCES tests/store/master_recipe_overlay_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_fingerprint
        SOURCES tests/store/photo_fingerprint_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_identity_store
        SOURCES tests/store/photo_identity_store_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_identity_c_api_and_perf
        SOURCES tests/store/photo_identity_c_api_and_perf_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    # 201b 修补：每个情形单独一个进程，撤回哪条修改就是哪个情形变红。
    rawlab_add_test(
        NAME photo_identity_fix_seq_upgrade
        TARGET photo_identity_fixes_tests
        SOURCES tests/store/photo_identity_fixes_tests.cpp
        ARGS --case seq-upgrade
        INCLUDES src third_party
        LIBRARIES sony2fuji_core Threads::Threads
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    foreach(_photo_identity_fix IN ITEMS seq-foreign-write unfp-move-back folder-move-back missing-rules
            save-keeps-snapshots change-during-read threads reset-json)
        string(REPLACE "-" "_" _photo_identity_fix_test "${_photo_identity_fix}")
        rawlab_add_test(
            NAME photo_identity_fix_${_photo_identity_fix_test}
            COMMAND photo_identity_fixes_tests --case ${_photo_identity_fix}
            LABELS core cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endforeach()
    rawlab_add_test(
        NAME analog_hook
        SOURCES tests/analog_hook_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    # 扩展接口的 ROI 预留边、视图 ROI 字段与按设备释放：各自单独一个进程。
    foreach(_analog_hook_case IN ITEMS roi-halo fill-roi release-device)
        string(REPLACE "-" "_" _analog_hook_test "${_analog_hook_case}")
        rawlab_add_test(
            NAME analog_${_analog_hook_test}
            COMMAND analog_hook_tests --case ${_analog_hook_case}
            LABELS core analog ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endforeach()
    rawlab_add_test(
        NAME binary_params_api
        SOURCES tests/binary_params_api_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core hdr recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME tone_curve_storage_transfer
        SOURCES tests/store/tone_curve_storage_transfer_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core cli recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/xmp_import_tests.cpp")
        rawlab_add_test(
            NAME xmp_import
            SOURCES tests/xmp_import_tests.cpp
            INCLUDES src
            LIBRARIES sony2fuji_core
            LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
    endif()
endif()
