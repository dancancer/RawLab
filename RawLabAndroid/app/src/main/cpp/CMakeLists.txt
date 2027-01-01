cmake_minimum_required(VERSION 3.22.1)
project(rawlab_android LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
get_filename_component(REPO "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)
include("${REPO}/lutools/cmake/libraw/libraw.cmake")
rawlab_add_libraw_shared()
# Keep RAW development responsive in the device-debug build, like sony2fuji_core.
target_compile_options(raw PRIVATE $<$<CONFIG:Debug>:-O3>)
target_link_libraries(raw PRIVATE z)
target_link_options(raw PRIVATE "-Wl,-z,max-page-size=16384")
set(SONY2FUJI_ENABLE_DNGSDK ON CACHE BOOL "" FORCE)
set(BUILD_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(SONY2FUJI_ENABLE_GPU ON CACHE BOOL "" FORCE)
set(SONY2FUJI_ENABLE_X3F ON CACHE BOOL "" FORCE)
if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(RAWLAB_X3F_RUST_TARGET aarch64-linux-android CACHE STRING "" FORCE)
elseif(ANDROID_ABI STREQUAL "x86_64")
    set(RAWLAB_X3F_RUST_TARGET x86_64-linux-android CACHE STRING "" FORCE)
else()
    message(FATAL_ERROR "Unsupported X3F Android ABI: ${ANDROID_ABI}")
endif()
set(SONY2FUJI_ENABLE_LENSFUN ON CACHE BOOL "" FORCE)
set(SONY2FUJI_BUILD_LENS_DEPS ON CACHE BOOL "" FORCE)
set(SONY2FUJI_ENABLE_OPENMP OFF CACHE BOOL "" FORCE)
set(SONY2FUJI_ENABLE_WAVELET_DENOISE ON CACHE BOOL "" FORCE)
set(SONY2FUJI_ENABLE_CHROMA_DENOISE ON CACHE BOOL "" FORCE)
set(SONY2FUJI_BUILD_DENOISE_DEPS ON CACHE BOOL "" FORCE)
# 选择主体的推理运行库只有 arm64；没有它时照常构建，接口返回“不支持”。
if(RAWLAB_ANDROID_ONNXRUNTIME AND ANDROID_ABI STREQUAL "arm64-v8a")
    set(SONY2FUJI_ENABLE_SUBJECT_MASK ON CACHE BOOL "" FORCE)
    set(ONNXRUNTIME_ROOT "${RAWLAB_ANDROID_ONNXRUNTIME}" CACHE PATH "" FORCE)
else()
    set(SONY2FUJI_ENABLE_SUBJECT_MASK OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory("${REPO}/lutools" "${CMAKE_CURRENT_BINARY_DIR}/core")
# CPU denoise runs inside these dependencies, not only the optimized core wrapper.
# HEIF pixels are decoded and converted in heif, de265 and lcms2 the same way.
foreach(pixel_target wavelib opencv_core opencv_imgproc heif de265 lcms2)
    target_compile_options(${pixel_target} PRIVATE $<$<CONFIG:Debug>:-O3>)
endforeach()
add_library(rawlab-jni SHARED jni_sdr.cpp jni_auto_adjust.cpp jni_sdr_display.cpp jni_tiff.cpp jni_heif.cpp jni_file_detect.cpp jni_hdr.cpp jni_hdr_display.cpp jni_lens_lut.cpp jni_inspection.cpp jni_viewport.cpp jni_camera_protocol.cpp jni_camera_focus.cpp jni_store.cpp jni_domain.cpp jni_sony_session.cpp jni_params.cpp jni_masks.cpp jni_subject_mask.cpp jni_object_mask.cpp jni_analog.cpp jni_xmp.cpp jni_input_profile.cpp jni_export_estimate.cpp jni_capture_metadata.cpp jni_memory.cpp)
target_include_directories(rawlab-jni PRIVATE "${REPO}/lutools/include" "${REPO}/lutools/src")
target_link_libraries(rawlab-jni PRIVATE sony2fuji_core jnigraphics android)
target_link_options(rawlab-jni PRIVATE "-Wl,-z,max-page-size=16384")
set(x3f_packaged_notices "${CMAKE_CURRENT_LIST_DIR}/../../../build/generated/x3fNotices/${CMAKE_BUILD_TYPE}/licenses/x3f/${ANDROID_ABI}")
add_custom_target(rawlab_android_x3f_notices
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${x3f_packaged_notices}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/core/x3f-licenses.txt" "${x3f_packaged_notices}/Dependencies.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_BINARY_DIR}/core/x3f-rust-licenses" "${x3f_packaged_notices}/rust"
    DEPENDS rawlab_x3f_build
    VERBATIM)
add_dependencies(rawlab-jni rawlab_android_x3f_notices)
# OpenCV 编进 JNI 库的第三方代码许可（lutools/cmake/denoise-dependencies.cmake 生成），按 ABI 分开：
# Carotene 只在 arm64 编入。复用上面这个随 ABI 构建打包的资产目录。
set(opencv_packaged_notices "${CMAKE_CURRENT_LIST_DIR}/../../../build/generated/x3fNotices/${CMAKE_BUILD_TYPE}/licenses/OpenCV/${ANDROID_ABI}")
add_custom_target(rawlab_android_opencv_notices
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${opencv_packaged_notices}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_BINARY_DIR}/licenses/OpenCV" "${opencv_packaged_notices}"
    VERBATIM)
add_dependencies(rawlab-jni rawlab_android_opencv_notices)

add_executable(rawlab_gpu_tests EXCLUDE_FROM_ALL "${REPO}/RawLabAndroid/tests/gpu_smoke.cpp")
target_include_directories(rawlab_gpu_tests PRIVATE "${REPO}/lutools/include" "${REPO}/lutools/src" "${REPO}/lutools/tests")
target_link_libraries(rawlab_gpu_tests PRIVATE sony2fuji_core)

add_executable(rawlab_large_image_tests EXCLUDE_FROM_ALL "${REPO}/RawLabAndroid/tests/large_image_smoke.cpp")
target_include_directories(rawlab_large_image_tests PRIVATE "${REPO}/lutools/include" "${REPO}/lutools/src")
target_link_libraries(rawlab_large_image_tests PRIVATE sony2fuji_core)
target_link_options(rawlab_large_image_tests PRIVATE "-Wl,--wrap=glDispatchCompute")

add_executable(rawlab_dng_tests EXCLUDE_FROM_ALL "${REPO}/lutools/tests/dng_jxl_tests.cpp")
target_include_directories(rawlab_dng_tests PRIVATE "${REPO}/lutools/include")
target_compile_definitions(rawlab_dng_tests PRIVATE SONY2FUJI_ENABLE_DNGSDK SONY2FUJI_ENABLE_LENSFUN
    TEST_FIXTURE_DIR="${REPO}/lutools/tests/fixtures")
target_link_libraries(rawlab_dng_tests PRIVATE sony2fuji_core)

add_executable(rawlab_analog_gles_parity_tests EXCLUDE_FROM_ALL "${REPO}/lutools/tests/analog_engine_gles_parity_tests.cpp")
target_include_directories(rawlab_analog_gles_parity_tests PRIVATE
    "${REPO}/lutools/include" "${REPO}/lutools/src" "${REPO}/lutools/src/analog" "${REPO}/lutools/tests")
target_link_libraries(rawlab_analog_gles_parity_tests PRIVATE sony2fuji_core EGL GLESv3)

add_executable(rawlab_mobile_budget_tests EXCLUDE_FROM_ALL "${REPO}/lutools/tests/mobile_memory_budget_tests.cpp")
target_include_directories(rawlab_mobile_budget_tests PRIVATE
    "${REPO}/lutools/include" "${REPO}/lutools/src" "${REPO}/lutools/tests")
target_compile_definitions(rawlab_mobile_budget_tests PRIVATE SONY2FUJI_ENABLE_GLES)
target_link_libraries(rawlab_mobile_budget_tests PRIVATE sony2fuji_core EGL GLESv3)

add_executable(rawlab_subject_mask_probe EXCLUDE_FROM_ALL "${REPO}/RawLabAndroid/tests/subject_mask_probe.cpp")
target_include_directories(rawlab_subject_mask_probe PRIVATE "${REPO}/lutools/include")
target_link_libraries(rawlab_subject_mask_probe PRIVATE sony2fuji_core)

add_executable(rawlab_object_mask_probe EXCLUDE_FROM_ALL "${REPO}/lutools/tests/ai/object_mask_probe.cpp")
target_include_directories(rawlab_object_mask_probe PRIVATE "${REPO}/lutools/include")
target_link_libraries(rawlab_object_mask_probe PRIVATE sony2fuji_core)
