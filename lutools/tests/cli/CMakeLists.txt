if(NOT IOS AND NOT ANDROID)
    if(BUILD_CLI AND Python3_Interpreter_FOUND)
        if(APPLE)
            rawlab_add_test(
                NAME hdr_recipe_cli
                COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_hdr_agent.py"
                    --cli $<TARGET_FILE:sony2fuji_cli> --fixture $<TARGET_FILE:hdr_image_tests>
                LABELS hdr recipe cli ci_macos_arm64 ci_macos_x86_64
            )
        endif()
        set(CLI_DEFAULT_RAW "${CMAKE_CURRENT_SOURCE_DIR}/examples/DJI_20250602164503_0444_D.DNG")
        set(CLI_RAW_ARGS --default-raw "${CLI_DEFAULT_RAW}")
        if(NOT "${SONY2FUJI_TEST_RAW}" STREQUAL "")
            list(APPEND CLI_RAW_ARGS --raw "${SONY2FUJI_TEST_RAW}")
        endif()
        set(CLI_AI_MODEL_ARGS)
        if(NOT "${RAWLAB_DUALDN_TEST_PACKAGE}" STREQUAL "")
            list(APPEND CLI_AI_MODEL_ARGS --ai-model-dir "${RAWLAB_DUALDN_TEST_PACKAGE}")
        endif()
        rawlab_add_test(
            NAME geometry_cli
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_geometry_cli.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                ${CLI_RAW_ARGS}
                --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            SKIP_RETURN_CODE 77
            LABELS geometry cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME agent_preview
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_agent_preview.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                ${CLI_RAW_ARGS}
                --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            SKIP_RETURN_CODE 77
            LABELS cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME raw_info_cli
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_raw_info_cli.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                ${CLI_RAW_ARGS}
                --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            SKIP_RETURN_CODE 77
            LABELS raw cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME agent_commands
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_agent_commands.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                ${CLI_RAW_ARGS}
                ${CLI_AI_MODEL_ARGS}
            SKIP_RETURN_CODE 77
            LABELS cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME bsh_cli
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bsh_cli.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LABELS cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME auto_adjust_cli_parity
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/test_auto_adjust_cli_parity.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                --abi-tool $<TARGET_FILE:auto_adjust_abi_tests>
                --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LABELS cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME edit_recipe_cli
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edit_recipe_cli.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                ${CLI_RAW_ARGS}
            SKIP_RETURN_CODE 77
            LABELS recipe cli ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME edit_recipe_schema
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_edit_recipe_schema.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
            SKIP_RETURN_CODE 77
            LABELS recipe cli contracts ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME cli_clarity
            COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/cli_clarity.py"
                --cli $<TARGET_FILE:sony2fuji_cli>
                --repo-root "${CMAKE_CURRENT_SOURCE_DIR}/.."
                --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LABELS cli recipe ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        if(SONY2FUJI_LIBRAW_RAWLAB_PATCHES AND APPLE)
            rawlab_add_test(
                NAME raw_active_area_sony_cli
                COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_hdr_agent.py"
                    --cli $<TARGET_FILE:sony2fuji_cli> --fixture $<TARGET_FILE:hdr_image_tests>
                    --sony-raw "${SONY2FUJI_TEST_SONY_ASPECT_RAW}" HDRAgent.test_v14_sony_raw_retains_crop
                SKIP_RETURN_CODE 77
                LABELS raw cli ci_macos_arm64 ci_macos_x86_64
            )
        endif()
    endif()
endif()
