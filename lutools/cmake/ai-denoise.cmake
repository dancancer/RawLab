option(SONY2FUJI_ENABLE_AI_DENOISE "Build experimental native DualDn support" OFF)
option(SONY2FUJI_ENABLE_DIRECTML "Use DirectML for Windows DualDn networks" OFF)
option(SONY2FUJI_ENABLE_SUBJECT_MASK "Build subject selection on Android; desktop AI builds always include it" OFF)
set(ONNXRUNTIME_ROOT "" CACHE PATH "Unpacked ONNX Runtime C/C++ distribution")
# 核心库链接推理运行时；ARGN 是随之打开的编译宏。
function(rawlab_link_ai_runtime runtime)
    foreach(core_target sony2fuji_core_objects sony2fuji_core sony2fuji)
        if(TARGET ${core_target})
            target_compile_definitions(${core_target} PRIVATE ${ARGN})
            if(core_target STREQUAL "sony2fuji_core_objects")
                target_link_libraries(${core_target} PRIVATE ${runtime})
            else()
                target_link_libraries(${core_target} ${runtime})
            endif()
        endif()
    endforeach()
endfunction()
if(BUILD_TESTING OR SONY2FUJI_ENABLE_AI_DENOISE)
    add_library(rawlab_dualdn_core STATIC src/backends/ai/dualdn_geometry.cpp src/backends/ai/noise_profile.cpp src/backends/ai/raw_noise_estimate.cpp
        src/backends/ai/model_package.cpp src/backends/ai/model_sha256.cpp src/backends/ai/dualdn_bridge.cpp src/backends/ai/dualdn_cache.cpp src/backends/ai/scene_rgb_adapter.cpp
        src/backends/ai/directml_device_policy.cpp src/backends/ai/linux/linux_ai_device_policy.cpp src/backends/ai/ai_diagnostics.cpp src/backends/ai/ansel_math.cpp
        src/backends/ai/subject/subject_mask_errors.cpp)
    target_include_directories(rawlab_dualdn_core PUBLIC src include PRIVATE third_party)
    target_link_libraries(rawlab_dualdn_core PUBLIC rawlab_cpu_executor)
    if(WIN32)
        target_link_libraries(rawlab_dualdn_core PUBLIC bcrypt)
    endif()
    if(SONY2FUJI_DENOISE_LIBRARIES)
        target_link_libraries(rawlab_dualdn_core PUBLIC ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    if(BUILD_TESTING AND NOT IOS AND NOT ANDROID)
        rawlab_add_test(
            NAME ai_device_policy
            SOURCES tests/ai_device_policy_tests.cpp
            LIBRARIES rawlab_dualdn_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME linux_ai_device_policy
            SOURCES tests/ai/linux_ai_device_policy_tests.cpp
            INCLUDES third_party
            LIBRARIES rawlab_dualdn_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME ai_diagnostics
            SOURCES tests/ai_diagnostics_tests.cpp
            INCLUDES third_party
            LIBRARIES rawlab_dualdn_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME ai_device_abi
            SOURCES tests/ai_device_abi_tests.cpp
            INCLUDES third_party
            LIBRARIES sony2fuji_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME subject_mask
            SOURCES tests/ai/subject_mask_tests.cpp
            INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} third_party
            DEFINES RAWLAB_SUBJECT_LENS_MARKS="${CMAKE_CURRENT_SOURCE_DIR}/../Shared/fixtures/subject-lens-marks-v1.json"
            LIBRARIES sony2fuji_core rawlab_dualdn_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME object_mask
            SOURCES tests/ai/object_mask_tests.cpp
            INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} third_party
            LIBRARIES sony2fuji_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        # 需要真实显卡和下载的模型，手工运行；只用公开的 C 接口。
        add_executable(object_mask_probe EXCLUDE_FROM_ALL tests/ai/object_mask_probe.cpp)
        if(TARGET sony2fuji)
            target_link_libraries(object_mask_probe PRIVATE sony2fuji)
        else()
            target_link_libraries(object_mask_probe PRIVATE sony2fuji_core)
        endif()
        rawlab_add_test(
            NAME dualdn_gpu_policy
            SOURCES tests/dualdn_gpu_policy_tests.cpp src/backends/ai/network_graph.cpp
            INCLUDES src include
            LABELS ai gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME dualdn_geometry
            SOURCES tests/dualdn_geometry_tests.cpp
            LIBRARIES rawlab_dualdn_core
            LABELS ai geometry ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME raw_noise_estimate
            SOURCES tests/raw_noise_estimate_tests.cpp
            LIBRARIES rawlab_dualdn_core
            LABELS ai raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME dualdn_package
            SOURCES tests/dualdn_package_tests.cpp
            INCLUDES third_party
            DEFINES RESTORMER_TEST_LICENSE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/restormer-v1-LICENSE.txt"
            LIBRARIES rawlab_dualdn_core
            ARGS "${CMAKE_CURRENT_BINARY_DIR}/dualdn-package-fixture"
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        foreach(path_case IN ITEMS chinese supplementary)
            rawlab_add_test(
                NAME dualdn_package_${path_case}
                COMMAND dualdn_package_tests "${CMAKE_CURRENT_BINARY_DIR}/dualdn-package-${path_case}-fixture" ${path_case}
                LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
            )
        endforeach()
        rawlab_add_test(
            NAME dualdn_raw_bridge
            SOURCES tests/dualdn_raw_bridge_tests.cpp
            LIBRARIES sony2fuji_core
            ARGS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/bayer-demosaic.dng"
            LABELS ai raw ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME dualdn_color
            SOURCES tests/dualdn_color_tests.cpp
            LIBRARIES rawlab_dualdn_core sony2fuji_core
            LABELS ai core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME scene_rgb_adapter
            SOURCES tests/scene_rgb_adapter_tests.cpp
            LIBRARIES rawlab_dualdn_core sony2fuji_core
            LABELS ai core ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME dualdn_cache
            SOURCES tests/dualdn_cache_tests.cpp
            LIBRARIES rawlab_dualdn_core
            ARGS "${CMAKE_CURRENT_BINARY_DIR}/dualdn-cache-fixture"
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME ansel_runtime
            SOURCES tests/ansel_runtime_tests.cpp
            LIBRARIES rawlab_dualdn_core
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        rawlab_add_test(
            NAME dualdn_cache_memory
            SOURCES tests/dualdn_cache_memory_tests.cpp
            INCLUDES third_party
            LIBRARIES rawlab_dualdn_core
            ARGS "${CMAKE_CURRENT_BINARY_DIR}/dualdn-cache-memory-fixture"
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        if(WIN32)
            target_link_libraries(dualdn_cache_memory_tests PRIVATE psapi)
        endif()
        rawlab_add_test(
            NAME dualdn_identity
            SOURCES tests/dualdn_identity_tests.cpp
            LIBRARIES rawlab_dualdn_core
            ARGS "${CMAKE_CURRENT_BINARY_DIR}/dualdn-identity-fixture"
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        add_executable(dualdn_api_tests tests/dualdn_api_tests.cpp)
        target_include_directories(dualdn_api_tests PRIVATE third_party)
        target_link_libraries(dualdn_api_tests PRIVATE sony2fuji_core rawlab_dualdn_core)
        if(NOT SONY2FUJI_ENABLE_AI_DENOISE)
            rawlab_add_test(
                NAME dualdn_api_disabled
                COMMAND dualdn_api_tests
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/bayer-demosaic.dng" "unused-model" "${CMAKE_CURRENT_BINARY_DIR}/dualdn-api-cache"
                LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
            )
        endif()
    endif()
endif()
if(SONY2FUJI_ENABLE_AI_DENOISE)
    if(IOS OR ANDROID)
        message(FATAL_ERROR "DualDn is currently validated only for desktop builds")
    endif()
    find_path(RAWLAB_ORT_INCLUDE onnxruntime_cxx_api.h HINTS "${ONNXRUNTIME_ROOT}/include" NO_DEFAULT_PATH)
    find_library(RAWLAB_ORT_LIBRARY NAMES onnxruntime HINTS "${ONNXRUNTIME_ROOT}/lib" NO_DEFAULT_PATH)
    if(NOT RAWLAB_ORT_INCLUDE OR NOT RAWLAB_ORT_LIBRARY)
        message(FATAL_ERROR "Set ONNXRUNTIME_ROOT to the matching ONNX Runtime C/C++ distribution")
    endif()
    set(RAWLAB_ORT_LINK_LIBRARY "${RAWLAB_ORT_LIBRARY}")
    if(UNIX AND NOT APPLE AND NOT WIN32 AND NOT ANDROID)
        # 官方 Linux 包只有 libonnxruntime.so，但它的 SONAME 是 libonnxruntime.so.1。在构建目录补上这个名字再链接，
        # CMake 就会给每个链接它的目标写入可用的构建期 RPATH。
        set(RAWLAB_ORT_LINK_LIBRARY "${CMAKE_CURRENT_BINARY_DIR}/onnxruntime/libonnxruntime.so.1")
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/onnxruntime")
        file(CREATE_LINK "${RAWLAB_ORT_LIBRARY}" "${RAWLAB_ORT_LINK_LIBRARY}" SYMBOLIC)
    endif()
    add_library(rawlab_dualdn_runtime STATIC src/backends/ai/onnx_graph.cpp src/backends/ai/network_graph.cpp src/backends/ai/directml_device.cpp src/backends/ai/linux/linux_ai_device.cpp src/backends/ai/linux/linux_ai_probe.cpp src/backends/ai/linux/vulkan_probe.cpp src/backends/ai/subject/subject_mask_network.cpp src/backends/ai/dualdn_runtime.cpp src/backends/ai/ansel_runtime.cpp src/backends/ai/ai_session.cpp)
    if(SONY2FUJI_ENABLE_DIRECTML)
        if(NOT WIN32 OR NOT EXISTS "${RAWLAB_ORT_INCLUDE}/dml_provider_factory.h")
            message(FATAL_ERROR "DirectML requires Windows and the matching ONNX Runtime DirectML package")
        endif()
        target_compile_definitions(rawlab_dualdn_runtime PRIVATE SONY2FUJI_ENABLE_DIRECTML)
        target_link_libraries(rawlab_dualdn_runtime PUBLIC d3d12 dxgi version gdi32 advapi32)
    endif()
    if(APPLE)
        enable_language(OBJCXX)
        set_property(TARGET rawlab_dualdn_runtime PROPERTY OBJCXX_STANDARD 17)
        target_sources(rawlab_dualdn_runtime PRIVATE src/backends/ai/coreml_graph.mm)
        set_source_files_properties(src/backends/ai/coreml_graph.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(rawlab_dualdn_runtime PUBLIC "-framework CoreML" "-framework Foundation")
    else()
        target_sources(rawlab_dualdn_runtime PRIVATE src/backends/ai/coreml_graph_stub.cpp src/backends/ai/object/object_networks_onnx.cpp)
        if(UNIX AND NOT WIN32 AND NOT ANDROID)
            target_link_libraries(rawlab_dualdn_runtime PUBLIC ${CMAKE_DL_LIBS})
        endif()
    endif()
    target_include_directories(rawlab_dualdn_runtime PUBLIC src PRIVATE third_party)
    target_include_directories(rawlab_dualdn_runtime SYSTEM PRIVATE "${RAWLAB_ORT_INCLUDE}")
    target_link_libraries(rawlab_dualdn_runtime PUBLIC rawlab_dualdn_core rawlab_cpu_executor "${RAWLAB_ORT_LINK_LIBRARY}")
    rawlab_link_ai_runtime(rawlab_dualdn_runtime SONY2FUJI_ENABLE_AI_DENOISE SONY2FUJI_ENABLE_SUBJECT_MASK)
    if(BUILD_TESTING)
        if(TARGET core_tests)
            target_include_directories(core_tests PRIVATE third_party)
            target_compile_definitions(core_tests PRIVATE SONY2FUJI_ENABLE_AI_DENOISE)
        endif()
        add_executable(dualdn_session_tests tests/dualdn_session_tests.cpp)
        target_include_directories(dualdn_session_tests PRIVATE third_party)
        target_link_libraries(dualdn_session_tests PRIVATE rawlab_dualdn_runtime sony2fuji_core)
        add_executable(dualdn_onnx_tests tests/dualdn_onnx_tests.cpp)
        target_include_directories(dualdn_onnx_tests PRIVATE third_party)
        target_link_libraries(dualdn_onnx_tests PRIVATE rawlab_dualdn_runtime)
        add_executable(dualdn_probe tests/dualdn_probe.cpp)
        target_include_directories(dualdn_probe PRIVATE third_party)
        target_link_libraries(dualdn_probe PRIVATE rawlab_dualdn_runtime sony2fuji_core)
        add_executable(dualdn_native_tests tests/dualdn_native_tests.cpp)
        target_link_libraries(dualdn_native_tests PRIVATE rawlab_dualdn_runtime)
        add_executable(dualdn_directml_tests tests/dualdn_directml_tests.cpp)
        target_link_libraries(dualdn_directml_tests PRIVATE rawlab_dualdn_runtime)
        # Core ML 真实硬件 GPU 调度与推理门禁在 GitHub 托管 macOS VM 上不适用（无物理 GPU），
        # 改由真实 Apple Silicon Mac 通过 RawLabMac/tests/dualdn-api-package.sh 执行；
        # Windows 保持 ci_windows 选择不变。
        if(APPLE OR (UNIX AND NOT WIN32 AND NOT ANDROID))
            set(_rawlab_ai_coreml_hw_labels ai hw_gpu)
        else()
            set(_rawlab_ai_coreml_hw_labels ai ci_macos_arm64 ci_macos_x86_64 ci_windows)
        endif()
        rawlab_add_test(
            NAME ai_session_memory
            SOURCES tests/ai_session_memory_tests.cpp
            INCLUDES third_party
            DEFINES RESTORMER_TEST_LICENSE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/restormer-v1-LICENSE.txt"
            LIBRARIES rawlab_dualdn_runtime sony2fuji_core
            ARGS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/bayer-demosaic.dng" "${CMAKE_CURRENT_BINARY_DIR}/ai-session-memory-fixture"
            LABELS ${_rawlab_ai_coreml_hw_labels}
        )
        rawlab_add_test(
            NAME linux_ai_probe
            SOURCES tests/ai/linux_ai_probe_tests.cpp
            LIBRARIES rawlab_dualdn_runtime
            LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
        )
        target_include_directories(linux_ai_probe_tests SYSTEM PRIVATE "${RAWLAB_ORT_INCLUDE}")
        if(NOT WIN32)
            # 测试自己定义 linux_ai_device.cpp 的全部函数，链接时用它的，不用库里的。苹果的库里没有跑在 ONNX Runtime 上的“选择物体”。
            rawlab_add_test(
                NAME webgpu_turn
                SOURCES tests/ai/webgpu_turn_tests.cpp $<$<BOOL:${APPLE}>:src/backends/ai/object/object_networks_onnx.cpp>
                INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
                LIBRARIES rawlab_dualdn_runtime rawlab_dualdn_core sony2fuji_core
                TIMEOUT 120
                LABELS ai ci_macos_arm64 ci_macos_x86_64
            )
            target_include_directories(webgpu_turn_tests SYSTEM PRIVATE "${RAWLAB_ORT_INCLUDE}")
        endif()
        if(APPLE)
            rawlab_add_test(
                NAME coreml_gpu_placement
                SOURCES tests/coreml_gpu_placement_tests.cpp
                LIBRARIES rawlab_dualdn_runtime
                ARGS "${CMAKE_CURRENT_BINARY_DIR}/coreml-gpu-placement-fixture"
                SKIP_RETURN_CODE 77
                LABELS ai gpu ci_macos_arm64 ci_macos_x86_64
            )
        endif()
        set(RAWLAB_DUALDN_TEST_MODEL "" CACHE PATH "Optional exported DualDn package with replay fixtures")
        set(RAWLAB_DUALDN_TEST_PACKAGE "" CACHE PATH "Optional production-geometry DualDn package")
        if(NOT RAWLAB_DUALDN_TEST_MODEL OR NOT RAWLAB_DUALDN_TEST_PACKAGE)
            find_package(Python3 REQUIRED COMPONENTS Interpreter)
        endif()
        if(RAWLAB_DUALDN_TEST_MODEL)
            rawlab_add_test(
                NAME dualdn_onnx
                COMMAND dualdn_onnx_tests "${RAWLAB_DUALDN_TEST_MODEL}"
                LABELS ai onnx ai_model
            )
        else()
            rawlab_add_test(
                NAME dualdn_onnx_skip
                COMMAND "${Python3_EXECUTABLE}" -c
                    "import sys; print('SKIP dualdn_onnx: supply RAWLAB_DUALDN_TEST_MODEL'); sys.exit(77)"
                SKIP_RETURN_CODE 77
                LABELS ai onnx ai_model ci_macos_arm64 ci_macos_x86_64
            )
        endif()
        if(RAWLAB_DUALDN_TEST_PACKAGE)
            target_compile_definitions(dualdn_api_tests PRIVATE RAWLAB_TEST_AI)
            rawlab_add_test(
                NAME dualdn_session
                COMMAND dualdn_session_tests "${RAWLAB_DUALDN_TEST_PACKAGE}" "${CMAKE_CURRENT_BINARY_DIR}/dualdn-session-cache"
                LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
            )
            rawlab_add_test(
                NAME dualdn_api
                COMMAND dualdn_api_tests
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/bayer-demosaic.dng" "${RAWLAB_DUALDN_TEST_PACKAGE}" "${CMAKE_CURRENT_BINARY_DIR}/dualdn-api-cache"
                LABELS ${_rawlab_ai_coreml_hw_labels}
            )
            rawlab_add_test(
                NAME dualdn_native
                COMMAND dualdn_native_tests "${RAWLAB_DUALDN_TEST_PACKAGE}"
                SKIP_RETURN_CODE 77
                LABELS ${_rawlab_ai_coreml_hw_labels}
            )
            if(NOT APPLE)
                rawlab_add_test(
                    NAME ai_gpu_parity
                    SOURCES tests/ai/ai_gpu_parity_tests.cpp
                    LIBRARIES rawlab_dualdn_runtime
                    ARGS "${RAWLAB_DUALDN_TEST_PACKAGE}"
                    SKIP_RETURN_CODE 77
                    LABELS ai hw_gpu
                )
                target_include_directories(ai_gpu_parity_tests SYSTEM PRIVATE "${RAWLAB_ORT_INCLUDE}")
            endif()
            rawlab_add_test(
                NAME dualdn_directml
                COMMAND dualdn_directml_tests "${RAWLAB_DUALDN_TEST_PACKAGE}"
                LABELS ai directml ci_windows
            )
        else()
            rawlab_add_test(
                NAME dualdn_skip
                COMMAND "${Python3_EXECUTABLE}" -c
                    "import sys; print('SKIP dualdn: supply RAWLAB_DUALDN_TEST_PACKAGE'); sys.exit(77)"
                SKIP_RETURN_CODE 77
                LABELS ai ci_macos_arm64 ci_macos_x86_64 ci_windows
            )
        endif()
        if(TARGET large_photo_gate_tests)
            rawlab_add_test(
                NAME large_photo_ai
                COMMAND large_photo_gate_tests ai "${SONY2FUJI_TEST_LARGE_RAW}" "${SONY2FUJI_TEST_RAW}" "${RAWLAB_DUALDN_TEST_PACKAGE}"
                SKIP_RETURN_CODE 77
                LABELS ai raw external_raw hw_gpu slow large_photo
            )
        endif()
    endif()
    if(WIN32)
        set(RAWLAB_AI_RUNTIME_DLLS "${ONNXRUNTIME_ROOT}/lib/onnxruntime.dll")
        if(SONY2FUJI_ENABLE_DIRECTML)
            list(APPEND RAWLAB_AI_RUNTIME_DLLS "${ONNXRUNTIME_ROOT}/lib/onnxruntime_providers_shared.dll"
                "${ONNXRUNTIME_ROOT}/lib/DirectML.dll")
        endif()
        # Windows 的系统目录先于 PATH，必须在程序旁放置匹配头文件的运行库。
        foreach(ai_binary sony2fuji sony2fuji_cli core_tests ai_device_abi_tests dualdn_probe dualdn_api_tests dualdn_onnx_tests
                dualdn_native_tests dualdn_directml_tests dualdn_session_tests ai_session_memory_tests linux_ai_probe_tests
                ai_gpu_parity_tests)
            if(TARGET ${ai_binary})
                add_custom_command(TARGET ${ai_binary} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RAWLAB_AI_RUNTIME_DLLS} "$<TARGET_FILE_DIR:${ai_binary}>"
                    VERBATIM)
            endif()
        endforeach()
    elseif(UNIX AND NOT APPLE AND NOT WIN32 AND NOT ANDROID)
        get_filename_component(RAWLAB_ORT_LIB_DIR "${RAWLAB_ORT_LIBRARY}" DIRECTORY)
        set(RAWLAB_AI_LINUX_LIBS "${RAWLAB_ORT_LIBRARY}")
        if(EXISTS "${RAWLAB_ORT_LIB_DIR}/libonnxruntime_providers_shared.so")
            list(APPEND RAWLAB_AI_LINUX_LIBS "${RAWLAB_ORT_LIB_DIR}/libonnxruntime_providers_shared.so")
        endif()
        # 随包分发的两个产物从自身目录加载运行库。
        foreach(ai_binary sony2fuji sony2fuji_cli)
            if(TARGET ${ai_binary})
                set_property(TARGET ${ai_binary} APPEND PROPERTY BUILD_RPATH "$ORIGIN")
                set_property(TARGET ${ai_binary} APPEND PROPERTY INSTALL_RPATH "$ORIGIN")
                add_custom_command(TARGET ${ai_binary} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RAWLAB_AI_LINUX_LIBS} "$<TARGET_FILE_DIR:${ai_binary}>"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RAWLAB_ORT_LIBRARY}" "$<TARGET_FILE_DIR:${ai_binary}>/libonnxruntime.so.1"
                    VERBATIM)
            endif()
        endforeach()
    endif()
endif()
if(ANDROID AND SONY2FUJI_ENABLE_SUBJECT_MASK)
    find_path(RAWLAB_ORT_INCLUDE onnxruntime_cxx_api.h HINTS "${ONNXRUNTIME_ROOT}/include" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(NOT RAWLAB_ORT_INCLUDE)
        message(FATAL_ERROR "Set ONNXRUNTIME_ROOT to the ONNX Runtime built by RawLabAndroid/scripts/build-onnxruntime.sh")
    endif()
    # 不链接 libonnxruntime.so：由 android_ort_loader.cpp 在第一次使用时加载。
    add_library(rawlab_subject_mask_runtime STATIC src/backends/ai/subject/subject_mask_network.cpp src/backends/ai/subject/subject_mask_errors.cpp
        src/backends/ai/object/object_networks_onnx.cpp
        src/backends/ai/android_ort_loader.cpp src/backends/ai/onnx_graph.cpp src/backends/ai/ai_diagnostics.cpp
        src/backends/ai/model_sha256.cpp src/backends/ai/directml_device.cpp src/backends/ai/directml_device_policy.cpp
        src/backends/ai/linux/linux_ai_device.cpp src/backends/ai/linux/linux_ai_device_policy.cpp src/backends/ai/linux/vulkan_probe.cpp)
    target_include_directories(rawlab_subject_mask_runtime PUBLIC src include PRIVATE third_party)
    target_include_directories(rawlab_subject_mask_runtime SYSTEM PRIVATE "${RAWLAB_ORT_INCLUDE}")
    target_link_libraries(rawlab_subject_mask_runtime PUBLIC rawlab_cpu_executor ${CMAKE_DL_LIBS})
    rawlab_link_ai_runtime(rawlab_subject_mask_runtime SONY2FUJI_ENABLE_SUBJECT_MASK)
endif()
