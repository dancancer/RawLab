cmake_minimum_required(VERSION 3.20)
project(RawLabD3D11Regressions LANGUAGES CXX)
if(NOT WIN32)
    message(FATAL_ERROR "These tests require the Windows SDK and WARP runtime")
endif()
enable_testing()
get_filename_component(core "${CMAKE_CURRENT_LIST_DIR}/../../../../lutools" ABSOLUTE)
get_filename_component(repo_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
if(NOT DEFINED RAWLAB_DNG_SOURCE_DIR AND EXISTS "${repo_root}/build/windows-native/_deps/rawlab_dng_source-src/dng_sdk/source/dng_host.h")
    set(RAWLAB_DNG_SOURCE_DIR "${repo_root}/build/windows-native/_deps/rawlab_dng_source-src" CACHE PATH "Reuse already unpacked DNG SDK source" FORCE)
endif()
include("${core}/cmake/highway.cmake")
set(D3D11_TEST_MUTATION "none" CACHE STRING "Regression sensitivity check: none, no-reuse, no-trim")
set(filter_source "${core}/src/backends/gpu/d3d11/d3d11_denoise.cpp")
if(NOT D3D11_TEST_MUTATION STREQUAL "none")
    file(READ "${filter_source}" original)
    if(D3D11_TEST_MUTATION STREQUAL "no-reuse")
        string(REGEX REPLACE "return pool\\.acquire\\(count, input,[^;]+;[^;]+;[^;]+;" "return createBuffer(count, input);" mutated "${original}")
    elseif(D3D11_TEST_MUTATION STREQUAL "no-trim")
        string(REPLACE "pool->trimIdleToBudget();" "" mutated "${original}")
        string(REPLACE "pool.trimIdleToBudget();" "" mutated "${mutated}")
    else()
        message(FATAL_ERROR "Unknown D3D11 regression mutation")
    endif()
    if(mutated STREQUAL original)
        message(FATAL_ERROR "Mutation did not change the production backend")
    endif()
    set(filter_source "${CMAKE_CURRENT_BINARY_DIR}/d3d11_denoise_mutated.cpp")
    file(WRITE "${filter_source}" "${mutated}")
endif()
add_library(d3d11_test_backend STATIC
    "${core}/src/backends/gpu/d3d11/d3d11_photo.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_context.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_passes.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_spatial.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_surface.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_resident.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_banded.cpp"
    "${core}/src/backends/gpu/d3d11/d3d11_photo_dispatch.cpp"
    "${filter_source}"
    "${core}/src/backends/gpu/common/d3d11_allocator.cpp" "${core}/src/base/gpu_memory_budget.cpp"
    "${core}/src/backends/gpu/common/dxgi_adapter_policy.cpp"
    "${core}/src/domain/gpu_plan/gpu_execution_plan.cpp" "${core}/src/domain/gpu_plan/photo_gpu_stages.cpp"
    "${core}/src/backends/gpu/common/denoise.cpp" "${core}/src/backends/gpu/common/compute_denoise.cpp"
    "${core}/src/backends/gpu/common/capture_sharpening_gpu.cpp"
    "${core}/src/pipeline/sdr/chroma_denoise.cpp" "${core}/src/domain/color/color_converter.cpp"
    "${core}/src/domain/color/lut_parser.cpp" "${core}/src/domain/color/lut_compatibility.cpp" "${core}/src/domain/color/photo_color.cpp"
    "${core}/src/domain/effects/photo_effects.cpp" "${core}/src/domain/tone/photo_tone_controls.cpp"
    "${core}/src/domain/tone/photo_basic_controls_v3.cpp" "${core}/src/domain/tone/photo_display_v5_exposure.cpp" "${core}/src/domain/effects/photo_atmosphere.cpp" "${core}/src/domain/effects/photo_dehaze_v5.cpp" "${core}/src/domain/effects/photo_clarity_v5.cpp" "${core}/src/domain/effects/photo_texture_v5.cpp"
    "${core}/src/domain/color/photo_color_grading.cpp" "${core}/src/domain/tone/photo_tone_curve.cpp"
    "${core}/src/domain/color/photo_calibration.cpp" "${core}/src/domain/color/photo_point_color.cpp"
    "${core}/src/domain/color/photo_selective_color.cpp" "${core}/src/domain/color/photo_bw_mixer.cpp"
    "${core}/src/domain/effects/photo_sharpen_v2.cpp" "${core}/src/domain/effects/photo_defringe.cpp"
    "${core}/src/domain/effects/photo_film_optics.cpp" "${core}/src/pipeline/sdr/analog_registry.cpp"
    "${core}/src/pipeline/sdr/analog_loader.cpp"
    "${core}/src/domain/effects/photo_local_masks.cpp" "${core}/src/domain/effects/photo_local_masks_models.cpp" "${core}/src/domain/effects/photo_local_masks_brush_cache.cpp" "${core}/src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.cpp" "${core}/src/domain/effects/photo_spot_heal.cpp"
    "${core}/src/domain/geometry/photo_geometry.cpp" "${core}/src/base/cpu_executor.cpp"
    "${core}/src/backends/cpu_hwy/simd_hwy.cpp"
    "${core}/src/domain/color/dcp_look.cpp" "${core}/src/base/pinned_source_file.cpp"
    # d3d11_shader_cache.h 经 AtomicOutputTransaction 写入着色器缓存。
    "${core}/src/base/atomic_output_transaction.cpp")
target_compile_features(d3d11_test_backend PUBLIC cxx_std_17)
target_include_directories(d3d11_test_backend PUBLIC "${core}/src" "${core}/include" "${CMAKE_CURRENT_LIST_DIR}")
target_compile_definitions(d3d11_test_backend PUBLIC NOMINMAX SONY2FUJI_ENABLE_D3D11 RAWLAB_D3D11_TESTING)
target_compile_options(d3d11_test_backend PUBLIC /W4 /utf-8)
target_link_libraries(d3d11_test_backend PUBLIC rawlab_hwy d3d11 dxgi d3dcompiler bcrypt)
add_executable(d3d11_trio_tests trio_tests.cpp)
target_link_libraries(d3d11_trio_tests PRIVATE d3d11_test_backend)
add_executable(d3d11_tiling_tests tiling_tests.cpp)
target_link_libraries(d3d11_tiling_tests PRIVATE d3d11_test_backend)
add_executable(d3d11_shader_tests "${core}/tests/d3d11_shader_tests.cpp")
target_link_libraries(d3d11_shader_tests PRIVATE d3d11_test_backend)
add_executable(d3d11_reuse_tests reuse_tests.cpp)
target_link_libraries(d3d11_reuse_tests PRIVATE d3d11_test_backend)
add_executable(d3d11_brush_prefix_tests brush_prefix_tests.cpp)
target_link_libraries(d3d11_brush_prefix_tests PRIVATE d3d11_test_backend)
add_test(NAME d3d11_recovery_warp COMMAND d3d11_trio_tests recovery)
add_test(NAME d3d11_filter_recovery_warp COMMAND d3d11_trio_tests filter-recovery)
add_test(NAME d3d11_first_render_error_warp COMMAND d3d11_trio_tests first-render-error)
add_test(NAME d3d11_first_filter_error_warp COMMAND d3d11_trio_tests first-filter-error)
add_test(NAME d3d11_diagnostics_warp COMMAND d3d11_trio_tests diagnostics)
add_test(NAME d3d11_tiling_warp COMMAND d3d11_tiling_tests)
add_test(NAME d3d11_shader_layout COMMAND d3d11_shader_tests)
# 与 lutools 的 d3d11_shader 是同一个测试源码，沿用其 120 s 上限（见 lutools/CMakeLists.txt）。
set_tests_properties(d3d11_shader_layout PROPERTIES TIMEOUT 120)
add_test(NAME d3d11_reuse_warp COMMAND d3d11_reuse_tests)
add_test(NAME d3d11_brush_prefix_warp COMMAND d3d11_brush_prefix_tests)
