cmake_minimum_required(VERSION 3.15)

find_package(Threads REQUIRED)

set(RAWLAB_ANALOG_SOURCES
    analog_provider.cpp
    export_gate.cpp
    roi_halo.cpp
    cpu/diffusion_cpu.cpp
    cpu/film_cpu.cpp
)

if(APPLE)
    list(APPEND RAWLAB_ANALOG_SOURCES platform/apple_bundle_assets.mm)
    set_source_files_properties(platform/apple_bundle_assets.mm PROPERTIES
        COMPILE_FLAGS "-fobjc-arc"
    )
    if(SONY2FUJI_ENABLE_GPU)
        list(APPEND RAWLAB_ANALOG_SOURCES gpu/metal_analog.mm)
        set_source_files_properties(gpu/metal_analog.mm PROPERTIES
            COMPILE_FLAGS "-fobjc-arc"
        )
    endif()
elseif(WIN32)
    list(APPEND RAWLAB_ANALOG_SOURCES platform/windows_assets.cpp)
    if(SONY2FUJI_ENABLE_GPU)
        list(APPEND RAWLAB_ANALOG_SOURCES gpu/d3d11_analog.cpp)
    endif()
elseif(ANDROID OR SONY2FUJI_ENABLE_GLES)
    if(SONY2FUJI_ENABLE_GPU)
        list(APPEND RAWLAB_ANALOG_SOURCES gpu/gles_analog.cpp)
    endif()
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND RAWLAB_ANALOG_SOURCES platform/linux_assets.cpp)
endif()

add_library(rawlab_analog_objects OBJECT ${RAWLAB_ANALOG_SOURCES})

set_target_properties(rawlab_analog_objects PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    OBJC_VISIBILITY_PRESET hidden
    OBJCXX_VISIBILITY_PRESET hidden
)

target_include_directories(rawlab_analog_objects PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party"
)

if(APPLE AND SONY2FUJI_ENABLE_GPU)
    target_compile_definitions(rawlab_analog_objects PRIVATE RAWLAB_ANALOG_ENABLE_METAL=1)
elseif(WIN32 AND SONY2FUJI_ENABLE_GPU)
    target_compile_definitions(rawlab_analog_objects PRIVATE RAWLAB_ANALOG_ENABLE_D3D11=1)
elseif((ANDROID OR SONY2FUJI_ENABLE_GLES) AND SONY2FUJI_ENABLE_GPU)
    target_compile_definitions(rawlab_analog_objects PRIVATE RAWLAB_ANALOG_ENABLE_GLES=1)
    if(NOT ANDROID AND RAWLAB_EGL_INCLUDE_DIR AND RAWLAB_GLES31_INCLUDE_DIR)
        target_include_directories(rawlab_analog_objects PRIVATE "${RAWLAB_EGL_INCLUDE_DIR}" "${RAWLAB_GLES31_INCLUDE_DIR}")
    endif()
endif()

if(TARGET rawlab_gpu_common)
    target_link_libraries(rawlab_analog_objects PRIVATE rawlab_gpu_common)
else()
    target_include_directories(rawlab_analog_objects PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
endif()

if(MSVC)
    target_compile_options(rawlab_analog_objects PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4 /O2 /utf-8>
    )
    target_compile_definitions(rawlab_analog_objects PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
    target_compile_options(rawlab_analog_objects PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -O3>
    )
endif()

target_link_libraries(rawlab_analog_objects PRIVATE Threads::Threads)

add_library(rawlab_analog STATIC $<TARGET_OBJECTS:rawlab_analog_objects>)
if(CMAKE_GENERATOR STREQUAL "Xcode")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/rawlab-analog-anchor.cpp" "// Xcode archive anchor.\n")
    target_sources(rawlab_analog PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/rawlab-analog-anchor.cpp")
endif()

target_link_libraries(rawlab_analog PRIVATE Threads::Threads)
if(TARGET rawlab_gpu_common)
    target_link_libraries(rawlab_analog PRIVATE rawlab_gpu_common)
else()
    target_include_directories(rawlab_analog PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
endif()
if(APPLE)
    target_link_libraries(rawlab_analog PRIVATE "-framework Foundation")
    if(SONY2FUJI_ENABLE_GPU)
        target_link_libraries(rawlab_analog PRIVATE "-framework Metal")
    endif()
elseif(WIN32 AND SONY2FUJI_ENABLE_GPU)
    if(TARGET rawlab_gpu_common_objects)
        target_sources(rawlab_analog PRIVATE $<TARGET_OBJECTS:rawlab_gpu_common_objects>)
    else()
        target_sources(rawlab_analog PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/../backends/gpu/common/d3d11_allocator.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../base/gpu_memory_budget.cpp"
        )
    endif()
    target_compile_definitions(rawlab_analog PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    target_link_libraries(rawlab_analog PRIVATE d3d11 d3dcompiler dxgi)
elseif(ANDROID)
    if(SONY2FUJI_ENABLE_GPU)
        target_link_libraries(rawlab_analog PRIVATE EGL GLESv3)
    endif()
    target_link_libraries(rawlab_analog PRIVATE log)
elseif(SONY2FUJI_ENABLE_GLES AND SONY2FUJI_ENABLE_GPU)
    target_link_libraries(rawlab_analog PRIVATE "${RAWLAB_EGL_LIBRARY}" "${RAWLAB_GLES_LIBRARY}")
endif()
