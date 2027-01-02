include(FetchContent)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_STATIC_CRT OFF CACHE BOOL "" FORCE)
set(BUILD_LIST core,imgproc CACHE STRING "" FORCE)
foreach(option BUILD_TESTS BUILD_PERF_TESTS BUILD_EXAMPLES BUILD_opencv_apps BUILD_JAVA
        BUILD_opencv_python2 BUILD_opencv_python3 WITH_IPP WITH_OPENCL WITH_LAPACK
        WITH_EIGEN WITH_FFMPEG WITH_GSTREAMER WITH_AVFOUNDATION WITH_JPEG WITH_PNG
        WITH_TIFF WITH_WEBP WITH_OPENEXR WITH_JASPER WITH_OPENJPEG WITH_AVIF WITH_GDAL
        WITH_PROTOBUF WITH_ITT WITH_VTK WITH_TBB OPENCV_ENABLE_NONFREE WITH_KLEIDICV
        BUILD_ANDROID_PROJECTS BUILD_ANDROID_EXAMPLES BUILD_ANDROID_SERVICE INSTALL_ANDROID_EXAMPLES
        BUILD_ZLIB WITH_ADE BUILD_opencv_gapi BUILD_opencv_dnn)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(opencv_url https://github.com/opencv/opencv/archive/refs/tags/4.12.0.tar.gz)
set(opencv_sha256 44c106d5bb47efec04e531fd93008b3fcd1d27138985c5baf4eafac0e1ec9e9d)
FetchContent_GetProperties(rawlab_opencv)
if(NOT rawlab_opencv_POPULATED AND NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_OPENCV
        AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
    include("${CMAKE_CURRENT_LIST_DIR}/download-archive.cmake")
    rawlab_archive_path(rawlab_opencv opencv-4.12.0.tar.gz opencv_archive)
    rawlab_download_archive("${opencv_url}" "${opencv_sha256}" "${opencv_archive}")
    set(opencv_url "${opencv_archive}")
endif()
FetchContent_Declare(rawlab_opencv
    URL "${opencv_url}"
    URL_HASH "SHA256=${opencv_sha256}")
if(SONY2FUJI_ENABLE_CHROMA_DENOISE)
    set(opencv_contrib_url https://github.com/opencv/opencv_contrib/archive/refs/tags/4.12.0.tar.gz)
    set(opencv_contrib_sha256 4197722b4c5ed42b476d42e29beb29a52b6b25c34ec7b4d589c3ae5145fee98e)
    FetchContent_GetProperties(rawlab_opencv_contrib)
    if(NOT rawlab_opencv_contrib_POPULATED AND NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_OPENCV_CONTRIB
            AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
        include("${CMAKE_CURRENT_LIST_DIR}/download-archive.cmake")
        rawlab_archive_path(rawlab_opencv_contrib opencv_contrib-4.12.0.tar.gz opencv_contrib_archive)
        rawlab_download_archive("${opencv_contrib_url}" "${opencv_contrib_sha256}" "${opencv_contrib_archive}")
        set(opencv_contrib_url "${opencv_contrib_archive}")
    endif()
    FetchContent_Declare(rawlab_opencv_contrib
        URL "${opencv_contrib_url}"
        URL_HASH "SHA256=${opencv_contrib_sha256}"
        SOURCE_SUBDIR rawlab-no-upstream-build)
    FetchContent_MakeAvailable(rawlab_opencv_contrib)
    set(OPENCV_EXTRA_MODULES_PATH "${rawlab_opencv_contrib_SOURCE_DIR}/modules" CACHE PATH "" FORCE)
    set(BUILD_LIST core,imgproc,ximgproc CACHE STRING "" FORCE)
endif()
FetchContent_MakeAvailable(rawlab_opencv)
# 清理 OpenCV 配置期生成的 version_string.inc 中的编译机路径（Location / Python / Install to）。
set(_rawlab_opencv_version_inc "${rawlab_opencv_BINARY_DIR}/modules/core/version_string.inc")
if(EXISTS "${_rawlab_opencv_version_inc}")
    set(_rawlab_opencv_clean_ver "\"\\nGeneral configuration for OpenCV 4.12.0 (RawLab)\\n\"\n")
    file(READ "${_rawlab_opencv_version_inc}" _rawlab_opencv_cur_ver)
    if(NOT _rawlab_opencv_cur_ver STREQUAL _rawlab_opencv_clean_ver)
        file(WRITE "${_rawlab_opencv_version_inc}" "${_rawlab_opencv_clean_ver}")
    endif()
endif()
include_directories(SYSTEM "${rawlab_opencv_SOURCE_DIR}/modules/core/include"
    "${rawlab_opencv_SOURCE_DIR}/modules/imgproc/include" "${OPENCV_CONFIG_FILE_INCLUDE_DIR}")
if(SONY2FUJI_ENABLE_CHROMA_DENOISE)
    include_directories(SYSTEM "${rawlab_opencv_contrib_SOURCE_DIR}/modules/ximgproc/include")
endif()

set(wavelib_source_uri https://github.com/rafat/wavelib/archive/7f61bf592f3c470b2a7d8199431fde821d7253ac.tar.gz)
set(wavelib_digest 62247c314bc98d395b0558882b37254b653753f0e1635cd5bd9807b27c79f96e)
FetchContent_GetProperties(rawlab_wavelib)
if(NOT rawlab_wavelib_POPULATED AND NOT FETCHCONTENT_SOURCE_DIR_RAWLAB_WAVELIB
        AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
    include("${CMAKE_CURRENT_LIST_DIR}/download-archive.cmake")
    rawlab_archive_path(rawlab_wavelib wavelib-7f61bf592f3c470b2a7d8199431fde821d7253ac.tar.gz wavelib_archive)
    rawlab_download_archive("${wavelib_source_uri}" "${wavelib_digest}" "${wavelib_archive}")
    set(wavelib_source_uri "${wavelib_archive}")
endif()
FetchContent_Declare(rawlab_wavelib
    URL "${wavelib_source_uri}"
    URL_HASH "SHA256=${wavelib_digest}"
    SOURCE_SUBDIR rawlab-no-upstream-build)
FetchContent_MakeAvailable(rawlab_wavelib)
set(WAVELIB_SOURCE_DIR "${rawlab_wavelib_SOURCE_DIR}")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/wavelib" "${CMAKE_CURRENT_BINARY_DIR}/wavelib")
set(SONY2FUJI_DENOISE_LIBRARIES opencv_core opencv_imgproc wavelib)
if(SONY2FUJI_ENABLE_CHROMA_DENOISE)
    list(APPEND SONY2FUJI_DENOISE_LIBRARIES opencv_ximgproc)
endif()
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/licenses")
configure_file("${rawlab_opencv_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/OpenCV-LICENSE" COPYONLY)
configure_file("${rawlab_wavelib_SOURCE_DIR}/COPYRIGHT" "${CMAKE_BINARY_DIR}/licenses/wavelib-COPYRIGHT" COPYONLY)

function(rawlab_copy_license_header source destination)
    file(READ "${source}" content)
    string(FIND "${content}" "*/" header_end)
    if(header_end LESS 0)
        message(FATAL_ERROR "No license header comment in ${source}")
    endif()
    math(EXPR header_end "${header_end} + 2")
    string(SUBSTRING "${content}" 0 ${header_end} header)
    file(WRITE "${destination}" "${header}\n")
endfunction()
set(opencv_notices "${CMAKE_BINARY_DIR}/licenses/OpenCV")
file(MAKE_DIRECTORY "${opencv_notices}")
configure_file("${rawlab_opencv_SOURCE_DIR}/modules/core/3rdparty/SoftFloat/COPYING.txt"
    "${opencv_notices}/SoftFloat-COPYING.txt" COPYONLY)
if(TARGET opencv_features2d)
    configure_file("${rawlab_opencv_SOURCE_DIR}/modules/features2d/3rdparty/mscr/chi_table_LICENSE.txt"
        "${opencv_notices}/mscr-chi_table_LICENSE.txt" COPYONLY)
endif()
if(TARGET libcpufeatures)
    configure_file("${rawlab_opencv_SOURCE_DIR}/3rdparty/cpufeatures/LICENSE"
        "${opencv_notices}/cpufeatures-LICENSE" COPYONLY)
    configure_file("${rawlab_opencv_SOURCE_DIR}/3rdparty/cpufeatures/README.md"
        "${opencv_notices}/cpufeatures-README.md" COPYONLY)
endif()
if(TARGET tegra_hal)
    # Carotene（NVIDIA，3-clause BSD）在 ARM 上作为 HAL 编进 core/imgproc；上游只在源码头部给出许可。
    rawlab_copy_license_header("${rawlab_opencv_SOURCE_DIR}/hal/carotene/src/add.cpp"
        "${opencv_notices}/carotene-LICENSE")
endif()
if(SONY2FUJI_ENABLE_CHROMA_DENOISE)
    configure_file("${rawlab_opencv_contrib_SOURCE_DIR}/LICENSE" "${opencv_notices}/contrib-LICENSE" COPYONLY)
    rawlab_copy_license_header("${rawlab_opencv_contrib_SOURCE_DIR}/modules/ximgproc/src/guided_filter.cpp"
        "${opencv_notices}/guided-filter-LICENSE")
endif()
