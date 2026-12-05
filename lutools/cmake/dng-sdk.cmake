include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

set(dng_url https://download.adobe.com/pub/adobe/dng/dng_sdk_1_7_1_2724_20260908.zip)
set(dng_sha256 740fbe95c69e09e9cd17654a5e4fef2d7021254b06fd2b8c5557b79a1496b50c)
set(_RAWLAB_DNG_SDK_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")

if(NOT COMMAND rawlab_ensure_dng_source)
function(rawlab_ensure_dng_source)
    if(DEFINED RAWLAB_DNG_SOURCE_DIR AND EXISTS "${RAWLAB_DNG_SOURCE_DIR}/dng_sdk/source/dng_host.h")
        return()
    endif()
    set(local_dng_url "https://download.adobe.com/pub/adobe/dng/dng_sdk_1_7_1_2724_20260908.zip")
    set(local_dng_sha256 "740fbe95c69e09e9cd17654a5e4fef2d7021254b06fd2b8c5557b79a1496b50c")
    FetchContent_GetProperties(rawlab_dng_source)
    if(NOT rawlab_dng_source_POPULATED AND NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_DNG_SOURCE
            AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
        include("${_RAWLAB_DNG_SDK_CMAKE_DIR}/download-archive.cmake")
        rawlab_archive_path(rawlab_dng_source dng_sdk_1_7_1_2724_20260908.zip dng_archive)
        if(NOT EXISTS "${dng_archive}" AND DEFINED ENV{RAWLAB_SOURCE_CACHE}
                AND EXISTS "$ENV{RAWLAB_SOURCE_CACHE}/dng_sdk_1_7_1_2724_20260908.zip")
            file(SHA256 "$ENV{RAWLAB_SOURCE_CACHE}/dng_sdk_1_7_1_2724_20260908.zip" cached_hash)
            if(cached_hash STREQUAL local_dng_sha256)
                set(dng_archive "$ENV{RAWLAB_SOURCE_CACHE}/dng_sdk_1_7_1_2724_20260908.zip")
            endif()
        endif()
        if(NOT EXISTS "${dng_archive}")
            rawlab_download_archive("${local_dng_url}" "${local_dng_sha256}" "${dng_archive}")
        endif()
        set(local_dng_url "${dng_archive}")
    endif()
    FetchContent_Declare(rawlab_dng_source
        URL "${local_dng_url}"
        URL_HASH "SHA256=${local_dng_sha256}"
        SOURCE_SUBDIR rawlab-no-upstream-build)
    FetchContent_MakeAvailable(rawlab_dng_source)
    set(RAWLAB_DNG_SOURCE_DIR "${rawlab_dng_source_SOURCE_DIR}" CACHE PATH "Pinned Adobe DNG SDK source directory" FORCE)
endfunction()
endif()

rawlab_ensure_dng_source()
if(NOT TARGET rawlab_dng_sdk AND NOT RAWLAB_DNG_SOURCE_ONLY)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/dng-sdk" "${CMAKE_CURRENT_BINARY_DIR}/dng-sdk")
endif()

set(dng_notices "${CMAKE_BINARY_DIR}/licenses/dng-sdk")
file(MAKE_DIRECTORY "${dng_notices}")
foreach(entry
        "LICENSE.txt|Adobe-DNG-SDK-LICENSE.txt"
        "libjxl/libjxl/LICENSE|JPEG-XL-LICENSE.txt"
        "libjxl/libjxl/third_party/brotli/LICENSE|Brotli-LICENSE.txt"
        "libjxl/libjxl/third_party/highway/LICENSE|Highway-LICENSE.txt"
        "libjxl/libjxl/third_party/highway/LICENSE-BSD3|Highway-LICENSE-BSD3.txt"
        "libjxl/libjxl/third_party/skcms/LICENSE|skcms-LICENSE.txt")
    string(REPLACE "|" ";" fields "${entry}")
    list(GET fields 0 source)
    list(GET fields 1 destination)
    configure_file("${RAWLAB_DNG_SOURCE_DIR}/${source}" "${dng_notices}/${destination}" COPYONLY)
endforeach()
install(DIRECTORY "${dng_notices}/" DESTINATION share/licenses/rawlab-dng-sdk)
