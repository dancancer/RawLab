if(MSVC)
    set(RAWLAB_UNDEBUG_FLAG /UNDEBUG)
    set(RAWLAB_OPT_FLAG /O2)
else()
    set(RAWLAB_UNDEBUG_FLAG -UNDEBUG)
    set(RAWLAB_OPT_FLAG -O3)
endif()

# 着色器编译类测试必须带 TIMEOUT：ctest 默认 1500 s，0.17.0 的照片着色器在托管 windows-2022 上
# 冷编译 1339 s 仍判为通过（#900）。gles_shader 和 analog_engine_shader_syntax 分处两个
# BUILD_TESTING 块，所以默认值定义在各分片之外：托管 macOS 上实测 1.5–3.5 s，给后续新增的检查留足余量。
set(RAWLAB_SHADER_COMPILE_TEST_TIMEOUT 300)

if(NOT IOS AND NOT ANDROID)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_EXECUTABLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/assets/prepare.py")
        execute_process(
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/assets/prepare.py" --group all --check --quiet
            RESULT_VARIABLE _rawlab_assets_check
            OUTPUT_QUIET ERROR_QUIET
        )
        if(NOT _rawlab_assets_check EQUAL 0)
            execute_process(
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/assets/prepare.py" --group all
                RESULT_VARIABLE _rawlab_assets_prepare
            )
            if(NOT _rawlab_assets_prepare EQUAL 0)
                message(FATAL_ERROR "Externalized test assets are missing or corrupted; run `python3 scripts/assets/prepare.py --group all`.")
            endif()
        endif()
    endif()

    find_package(Threads REQUIRED)
    find_program(RAWLAB_GLSLANG NAMES glslangValidator glslang)
    # 优先复用已解析的 Python3_EXECUTABLE，避免 Windows 下 find_program 命中应用商店占位符或漏找导致静默跳过。
    if(Python3_EXECUTABLE)
        set(RAWLAB_SHADER_PYTHON "${Python3_EXECUTABLE}")
    else()
        find_program(RAWLAB_SHADER_PYTHON NAMES python3 python)
    endif()

    # ARW6 是 RawLab 对 LibRaw 的回移植：本树构建的 LibRaw，或带补丁指纹的依赖前缀才具备；
    # 未打补丁的系统 LibRaw 只跳过这些测试，其余验证照常进行。
    if((SONY2FUJI_LIBRAW_TARGET AND TARGET ${SONY2FUJI_LIBRAW_TARGET})
        OR EXISTS "${LIBRAW_PREFIX}/share/rawlab/libraw-patch.sha256")
        set(SONY2FUJI_LIBRAW_RAWLAB_PATCHES ON)
    else()
        set(SONY2FUJI_LIBRAW_RAWLAB_PATCHES OFF)
        message(STATUS "LibRaw at ${LIBRAW_LIBRARY} lacks RawLab patches; skipping Sony ARW6 decoder tests")
    endif()

    set(SONY2FUJI_TEST_RAW "" CACHE FILEPATH "External RAW fixture (never bundled)")
    file(TO_CMAKE_PATH "${SONY2FUJI_TEST_RAW}" SONY2FUJI_TEST_RAW)
    set(SONY2FUJI_TEST_LENS_WAVELET_RAW "" CACHE FILEPATH "External RAW with calibrated Lens and applied wavelet NR")
    file(TO_CMAKE_PATH "${SONY2FUJI_TEST_LENS_WAVELET_RAW}" SONY2FUJI_TEST_LENS_WAVELET_RAW)
    set(SONY2FUJI_TEST_LARGE_RAW "$ENV{RAWLAB_TEST_LARGE_RAW}" CACHE FILEPATH "External RAW above 128 MP for the large-photo gate (never bundled)")
    file(TO_CMAKE_PATH "${SONY2FUJI_TEST_LARGE_RAW}" SONY2FUJI_TEST_LARGE_RAW)
    set(SONY2FUJI_TEST_SONY_ASPECT_RAW "" CACHE FILEPATH "Optional Sony ILCE-7CM2 4:3 RAW regression photo (never bundled)")
    set(SONY2FUJI_TEST_NON_BAYER_RAW "" CACHE FILEPATH "Optional X-Trans RAW fixture for denoise capability checks")
endif()

include(tests/gpu/CMakeLists.txt)
include(tests/codecs/CMakeLists.txt)
include(tests/hdr/CMakeLists.txt)
include(tests/color/CMakeLists.txt)
include(tests/geometry/CMakeLists.txt)
include(tests/denoise/CMakeLists.txt)
include(tests/pipeline/CMakeLists.txt)
include(tests/store/CMakeLists.txt)
include(tests/cli/CMakeLists.txt)
