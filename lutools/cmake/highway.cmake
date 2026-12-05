include_guard(GLOBAL)

# Google Highway SIMD library, reused from the already-pinned DNG SDK archive
# (libjxl/libjxl/third_party/highway) so no additional dependency archive pin is introduced.
# Built static with runtime dynamic dispatch (foreach_target.h + HWY_DYNAMIC_DISPATCH),
# without enabling global -mavx2 or /arch:AVX2 compiler flags.
if(NOT TARGET hwy)
    set(RAWLAB_DNG_SOURCE_ONLY ON)
    include("${CMAKE_CURRENT_LIST_DIR}/dng-sdk.cmake")
    set(RAWLAB_DNG_SOURCE_ONLY OFF)

    set(_rawlab_hwy_source "${RAWLAB_DNG_SOURCE_DIR}/libjxl/libjxl/third_party/highway")
    if(NOT EXISTS "${_rawlab_hwy_source}/CMakeLists.txt")
        message(FATAL_ERROR "Expected bundled Highway source at ${_rawlab_hwy_source}")
    endif()

    set(HWY_SYSTEM_GTEST ON CACHE BOOL "" FORCE)
    set(HWY_FORCE_STATIC_LIBS ON CACHE BOOL "" FORCE)
    set(HWY_ENABLE_CONTRIB OFF CACHE BOOL "" FORCE)
    set(HWY_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(HWY_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(HWY_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(HWY_WARNINGS_ARE_ERRORS OFF CACHE BOOL "" FORCE)

    set(_rawlab_saved_shared_libs "${BUILD_SHARED_LIBS}")
    set(_rawlab_saved_module_path "${CMAKE_MODULE_PATH}")
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    list(APPEND CMAKE_MODULE_PATH "${RAWLAB_DNG_SOURCE_DIR}/libjxl/libjxl/cmake")
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    add_subdirectory("${_rawlab_hwy_source}" "${CMAKE_CURRENT_BINARY_DIR}/highway" EXCLUDE_FROM_ALL)
    set(CMAKE_MODULE_PATH "${_rawlab_saved_module_path}")
    set(BUILD_SHARED_LIBS "${_rawlab_saved_shared_libs}")

    if(NOT MSVC)
        target_compile_options(hwy PRIVATE -w)
    endif()
    configure_file("${_rawlab_hwy_source}/LICENSE" "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.highway" COPYONLY)
endif()

if(NOT TARGET rawlab_hwy)
    add_library(rawlab_hwy ALIAS hwy)
endif()
