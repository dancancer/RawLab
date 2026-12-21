rawlab_add_test(
    NAME analog_engine_builtin
    SOURCES tests/analog_engine_builtin_tests.cpp
    INCLUDES src src/analog tests third_party
    LIBRARIES sony2fuji_core
    COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
    LABELS core analog ci_macos_arm64 ci_macos_x86_64 ci_windows
)
rawlab_add_test(
    NAME analog_engine_export_gate
    SOURCES tests/analog_engine_export_gate_tests.cpp
    INCLUDES src src/analog tests third_party
    LIBRARIES sony2fuji_core
    COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
    LABELS core analog ci_macos_arm64 ci_macos_x86_64 ci_windows
)
rawlab_add_test(
    NAME analog_engine_grain
    SOURCES tests/analog_engine_grain_tests.cpp
    INCLUDES src tests
    LIBRARIES sony2fuji_core
    COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
    LABELS core analog ci_macos_arm64 ci_macos_x86_64 ci_windows
)
rawlab_add_test(
    NAME analog_engine_halo
    SOURCES tests/analog_engine_halo_tests.cpp
    INCLUDES src src/analog tests
    LIBRARIES sony2fuji_core
    COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
    LABELS core analog ci_macos_arm64 ci_macos_x86_64 ci_windows
)
if(RAWLAB_GLSLANG AND RAWLAB_SHADER_PYTHON)
    rawlab_add_test(
        NAME analog_engine_shader_syntax
        COMMAND "${RAWLAB_SHADER_PYTHON}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/analog_engine_validate_shaders.py"
            --lutools-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --glslang "${RAWLAB_GLSLANG}"
        LABELS gpu gles_shader analog ci_macos_arm64 ci_macos_x86_64
        TIMEOUT ${RAWLAB_SHADER_COMPILE_TEST_TIMEOUT}
    )
elseif(RAWLAB_SHADER_PYTHON)
    rawlab_add_test(
        NAME analog_engine_shader_syntax
        COMMAND "${RAWLAB_SHADER_PYTHON}" -c
            "import sys; print('SKIP analog_engine_shader_syntax: glslangValidator unavailable'); sys.exit(77)"
        SKIP_RETURN_CODE 77
        LABELS gpu gles_shader analog ci_macos_arm64 ci_macos_x86_64
    )
endif()
if(APPLE AND SONY2FUJI_ENABLE_GPU)
    rawlab_add_test(
        NAME analog_engine_metal_parity
        SOURCES tests/analog_engine_metal_parity_tests.mm
        INCLUDES src src/analog tests
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS gpu analog hw_gpu
    )
    rawlab_add_test(
        NAME analog_engine_metal_roi_parity
        SOURCES tests/analog_engine_metal_roi_parity_tests.mm
        INCLUDES src src/analog tests
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS gpu analog hw_gpu
    )
elseif(WIN32 AND SONY2FUJI_ENABLE_GPU)
    rawlab_add_test(
        NAME analog_engine_d3d11_parity
        SOURCES tests/analog_engine_d3d11_parity_tests.cpp
        INCLUDES src src/analog tests
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS gpu analog hw_gpu
    )
elseif(SONY2FUJI_ENABLE_GPU AND SONY2FUJI_ENABLE_GLES AND NOT ANDROID)
    rawlab_add_test(
        NAME analog_engine_gles_parity
        SOURCES tests/analog_engine_gles_parity_tests.cpp
        INCLUDES src src/analog tests "${RAWLAB_EGL_INCLUDE_DIR}" "${RAWLAB_GLES31_INCLUDE_DIR}"
        LIBRARIES sony2fuji_core "${RAWLAB_EGL_LIBRARY}" "${RAWLAB_GLES_LIBRARY}"
        DEFINES RAWLAB_ANALOG_ENABLE_GLES=1
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS gpu analog hw_gpu
    )
endif()
