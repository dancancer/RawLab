cmake_minimum_required(VERSION 3.15)
project(Sony2FujiLUT VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-ffp-contract=off)
endif()

# 去除编译机绝对路径残留（不作用于 Debug 调试版与测试目标，避免影响断点定位和依赖 __FILE__ 定位夹具的单元测试）
get_filename_component(_rawlab_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(_rawlab_prefix_guard "$<AND:$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>,$<NOT:$<CONFIG:Debug>>,$<NOT:$<BOOL:$<TARGET_PROPERTY:RAWLAB_IS_TEST_TARGET>>>>")
    add_compile_options(
        "$<${_rawlab_prefix_guard}:-ffile-prefix-map=${_rawlab_repo_root}=/rawlab>"
        "$<${_rawlab_prefix_guard}:-ffile-prefix-map=${CMAKE_BINARY_DIR}=/rawlab-build>"
    )
    if(NOT CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_BINARY_DIR)
        add_compile_options(
            "$<${_rawlab_prefix_guard}:-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=/rawlab-build>"
        )
    endif()
elseif(MSVC)
    # 去掉末尾反斜杠，避免路径含空格被引号包裹时把 \" 解析成转义引号。
    file(TO_NATIVE_PATH "${_rawlab_repo_root}" _rawlab_repo_root_native)
    string(REGEX REPLACE "\\\\+$" "" _rawlab_repo_root_native "${_rawlab_repo_root_native}")
    file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" _rawlab_binary_dir_native)
    string(REGEX REPLACE "\\\\+$" "" _rawlab_binary_dir_native "${_rawlab_binary_dir_native}")
    set(_rawlab_prefix_guard "$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>,$<NOT:$<BOOL:$<TARGET_PROPERTY:RAWLAB_IS_TEST_TARGET>>>>")
    add_compile_options(
        "$<${_rawlab_prefix_guard}:/d1trimfile:${_rawlab_repo_root_native}>"
        "$<${_rawlab_prefix_guard}:/d1trimfile:${_rawlab_binary_dir_native}>"
    )
    if(NOT CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_BINARY_DIR)
        file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}" _rawlab_cur_binary_dir_native)
        string(REGEX REPLACE "\\\\+$" "" _rawlab_cur_binary_dir_native "${_rawlab_cur_binary_dir_native}")
        add_compile_options(
            "$<${_rawlab_prefix_guard}:/d1trimfile:${_rawlab_cur_binary_dir_native}>"
        )
    endif()
endif()

option(BUILD_CLI "Build command line tool" ON)
option(BUILD_SHARED_LIB "Build shared library for mobile integration" ON)
option(BUILD_EXAMPLES "Build examples" OFF)
option(SONY2FUJI_ENABLE_GPU "Enable GPU acceleration" ON)
option(SONY2FUJI_REQUIRE_GLES "Fail configure when Linux EGL or GLES 3.1 development files are missing" OFF)
option(SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING "Default new tone curves to hue_preserving" OFF)
if(SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING)
    add_compile_definitions(SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING=1)
endif()
if(BUILD_SHARED_LIB AND UNIX AND NOT APPLE)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
include(CTest)
include(cmake/ThirdPartyDeps.cmake)
include(cmake/rawlab_add_test.cmake)
if(NOT COMMAND _rawlab_add_test)
    function(rawlab_add_test)
        set(_rawlab_fwd "")
        if(ARGC GREATER 0)
            math(EXPR _rawlab_last_arg "${ARGC} - 1")
            foreach(_rawlab_idx RANGE 0 ${_rawlab_last_arg})
                string(APPEND _rawlab_fwd " \"\${ARGV${_rawlab_idx}}\"")
            endforeach()
        endif()
        cmake_language(EVAL CODE "_rawlab_add_test(${_rawlab_fwd})")

        set(_rawlab_options RUN_SERIAL)
        set(_rawlab_one_value NAME TARGET SKIP_RETURN_CODE TIMEOUT)
        set(_rawlab_multi_value
            SOURCES COMMAND ARGS INCLUDES INCLUDES_BEFORE
            LIBRARIES DEFINES COMPILE_OPTIONS LINK_OPTIONS
            LABELS ENVIRONMENT
        )
        cmake_parse_arguments(PARSE_ARGV 0 _RAWLAB_ARG "${_rawlab_options}" "${_rawlab_one_value}" "${_rawlab_multi_value}")

        set(_rawlab_targets)
        if(_RAWLAB_ARG_SOURCES)
            if(_RAWLAB_ARG_TARGET)
                list(APPEND _rawlab_targets "${_RAWLAB_ARG_TARGET}")
            elseif(_RAWLAB_ARG_NAME)
                list(APPEND _rawlab_targets "${_RAWLAB_ARG_NAME}_tests")
            endif()
        endif()
        if(_RAWLAB_ARG_COMMAND)
            list(GET _RAWLAB_ARG_COMMAND 0 _rawlab_cmd_head)
            if(TARGET "${_rawlab_cmd_head}")
                list(APPEND _rawlab_targets "${_rawlab_cmd_head}")
            endif()
            foreach(_rawlab_tok IN LISTS _RAWLAB_ARG_COMMAND _RAWLAB_ARG_ARGS)
                if(_rawlab_tok MATCHES "\\$<TARGET_FILE:([^>]+)>")
                    if(TARGET "${CMAKE_MATCH_1}")
                        list(APPEND _rawlab_targets "${CMAKE_MATCH_1}")
                    endif()
                endif()
            endforeach()
        endif()
        foreach(_rawlab_tgt IN LISTS _rawlab_targets)
            if(TARGET "${_rawlab_tgt}")
                get_target_property(_rawlab_tgt_type "${_rawlab_tgt}" TYPE)
                if(_rawlab_tgt_type STREQUAL "EXECUTABLE")
                    set_property(GLOBAL APPEND PROPERTY RAWLAB_REGISTERED_TEST_TARGETS "${_rawlab_tgt}")
                    if(_RAWLAB_ARG_SOURCES AND TARGET rawlab_cpu_executor
                            AND NOT "sony2fuji_core" IN_LIST _RAWLAB_ARG_LIBRARIES
                            AND NOT "rawlab_cpu_executor" IN_LIST _RAWLAB_ARG_LIBRARIES
                            AND _RAWLAB_ARG_SOURCES MATCHES "src/(base|platform|codecs|domain|backends|pipeline)/")
                        target_link_libraries("${_rawlab_tgt}" PRIVATE rawlab_cpu_executor)
                    endif()
                endif()
            endif()
        endforeach()
    endfunction()
endif()

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${LIBRAW_INCLUDE_DIRS}
)

add_library(rawlab_cpu_executor STATIC src/base/cpu_executor.cpp)
target_compile_features(rawlab_cpu_executor PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(rawlab_cpu_executor PRIVATE /W4 /O2 /utf-8)
    target_compile_definitions(rawlab_cpu_executor PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(rawlab_cpu_executor PRIVATE -Wall -Wextra -O3)
endif()

set(CORE_SOURCES
    src/domain/color/lut_parser.cpp
    src/domain/color/lut_compatibility.cpp
    src/domain/color/lut_preview_comparison.cpp
    src/domain/color/lut_applicator.cpp
    src/backends/cpu_hwy/lut_hwy.cpp
    src/domain/color/dcp_look.cpp
    src/domain/color/dcp_compiler.cpp
    src/domain/color/camera_input_profile.cpp
    src/domain/color/color_converter.cpp
    src/backends/cpu_hwy/photo_color_hwy.cpp
    src/codecs/raw/raw_processor.cpp
    src/codecs/raw/raw_processor_decode.cpp
    src/codecs/raw/raw_processor_capture_cache.cpp
    src/codecs/raw/raw_processor_capture_mask.cpp
    src/codecs/raw/raw_processor_roi.cpp
    src/codecs/raw/raw_processor_metadata.cpp
    src/codecs/raw/file_path.cpp
    src/codecs/raster/file_detect.cpp
    src/codecs/raster/image_encoder.cpp
    src/codecs/raster/jpeg_size_estimate.cpp
    src/domain/geometry/raw_focus_point.cpp
    src/codecs/raw/x3f_processor.cpp
    src/domain/geometry/lens_correction.cpp
    src/domain/geometry/display_lens_correction.cpp
    src/pipeline/sdr/chroma_denoise.cpp
    src/pipeline/sdr/noise_aware_sharpen.cpp
    src/pipeline/sdr/wavelet_denoise.cpp
    src/base/luma_noise_model.cpp
    src/domain/effects/noise_model.cpp
    src/codecs/raw/capture_sharpening.cpp
    src/codecs/raw/capture_sharpening_psf.cpp
    src/codecs/raw/dual_demosaic_weight.cpp
    src/codecs/raw/dng_gain_map.cpp
    src/codecs/raw/xtrans/xtrans_green_only.cpp
    src/codecs/raw/xtrans/xtrans_ca_fit.cpp
    src/codecs/raw/xtrans/xtrans_ca_estimate.cpp
    src/codecs/raw/xtrans/xtrans_lslc_hwy.cpp
    src/codecs/raw/xtrans/xtrans_demosaic_strip.cpp
    src/codecs/raw/xtrans/raw_processor_xtrans.cpp
    src/backends/cpu_hwy/eaw_hwy.cpp
    src/backends/cpu_hwy/simd_hwy.cpp
    src/domain/effects/photo_effects.cpp
    src/domain/geometry/photo_geometry.cpp
    src/domain/geometry/inspection_overlay.cpp
    src/domain/color/scopes.cpp
    src/pipeline/hdr/hdr_rendering.cpp
    src/base/hdr_sdr_bridge.cpp
    src/backends/cpu_hwy/hdr_hwy.cpp
    src/pipeline/hdr/hdr_pipeline.cpp
    src/pipeline/hdr/hdr_detail.cpp
    src/pipeline/hdr/hdr_display.cpp
    src/domain/hdr/hdr_look.cpp
    src/domain/color/photo_color.cpp
    src/domain/tone/photo_tone_controls.cpp
    src/domain/tone/photo_basic_controls_v3.cpp
    src/domain/tone/photo_display_v5_exposure.cpp
    src/domain/tone/photo_auto_adjust.cpp
    src/domain/recipe/processing_migration.cpp
    src/domain/effects/photo_atmosphere.cpp
    src/domain/effects/photo_dehaze_v5.cpp
    src/domain/effects/photo_clarity_v5.cpp
    src/domain/effects/photo_texture_v5.cpp
    src/domain/color/photo_color_grading.cpp
    src/domain/color/photo_calibration.cpp
    src/domain/color/photo_point_color.cpp
    src/domain/color/photo_selective_color.cpp
    src/domain/color/photo_bw_mixer.cpp
    src/domain/effects/photo_sharpen_v2.cpp
    src/domain/effects/photo_defringe.cpp
    src/domain/effects/photo_film_optics.cpp
    src/pipeline/sdr/analog_registry.cpp
    src/pipeline/sdr/analog_loader.cpp
    src/domain/effects/photo_local_masks.cpp
    src/domain/effects/photo_local_masks_models.cpp
    src/domain/effects/photo_local_masks_brush_cache.cpp
    src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.cpp
    src/domain/effects/raster_mask_codec.cpp
    src/domain/effects/raster_mask_feather.cpp
    src/domain/effects/subject_mask_plan.cpp
    src/domain/effects/object/object_prompt.cpp
    src/domain/effects/object/object_edges.cpp
    src/domain/effects/photo_spot_heal.cpp
    src/domain/tone/photo_tone_curve.cpp
    src/codecs/raw/white_balance.cpp
    src/codecs/raw/preview_exposure.cpp
    src/codecs/raw/rendered_dng.cpp
    src/codecs/raster/icc_profiles.cpp
    src/codecs/raster/tiff_metadata.cpp
    src/codecs/raster/tiff_encoder.cpp
    src/base/pinned_source_file.cpp
    src/base/atomic_output_transaction.cpp
    src/domain/recipe/render_params.cpp
    src/domain/recipe/capture_sharpening_recipe.cpp
    src/domain/recipe/local_masks_recipe.cpp
    src/domain/recipe/agent_mask_edit.cpp
    src/domain/recipe/agent_mask_edit_components.cpp
    src/domain/recipe/agent_mask_edit_shapes.cpp
    src/domain/recipe/edit_recipe_json.cpp
    src/domain/recipe/edit_recipe_params_convert.cpp
    src/domain/recipe/edit_recipe_validate.cpp
    src/domain/recipe/master_recipe_overlay.cpp
    src/domain/recipe/params_binary_tlv.cpp
    src/domain/store/edit_store_android_props.cpp
    src/domain/store/edit_store_sqlite_raii.cpp
    src/domain/store/edit_store_legacy_canon.cpp
    src/domain/store/edit_store_strict_json.cpp
    src/domain/store/edit_store_sqlite.cpp
    src/domain/store/edit_store_backup.cpp
    src/domain/store/edit_store_sqlite_migrate.cpp
    src/domain/store/edit_store_sqlite_snapshots.cpp
    src/domain/store/edit_store_sqlite_presets.cpp
    src/domain/store/edit_store_sqlite_edits.cpp
    src/domain/store/edit_store_sqlite_identity.cpp
    src/domain/store/edit_store_sqlite_identity_index.cpp
    src/domain/store/edit_store_gui_bridge.cpp
    src/domain/store/gui_store.cpp
    src/domain/store/gui_store_capture_sharpening.cpp
    src/domain/store/gui_store_validation.cpp
    src/domain/store/gui_store_macos.cpp
    src/domain/store/gui_store_windows.cpp
    src/platform/file_lock.cpp
    src/platform/host_memory_budget.cpp
    src/codecs/raster/image_header_probe.cpp
    src/pipeline/sdr/photo_pipeline_look.cpp
    src/pipeline/sdr/photo_pipeline_post_look.cpp
    src/pipeline/sdr/photo_pipeline_stages.cpp
    src/domain/color/hsl_probe.cpp
    src/domain/recipe/agent_scopes.cpp
    src/domain/recipe/bsh_diagnostics.cpp
    src/pipeline/sdr/gpu_admission.cpp
    src/pipeline/sdr/gpu_capabilities.cpp
    src/pipeline/hdr/hdr_gpu_facade.cpp
    src/domain/gpu_plan/gpu_execution_plan.cpp
    src/domain/gpu_plan/photo_gpu_stages.cpp
    src/pipeline/sdr/pipeline.cpp
    src/pipeline/sdr/pipeline_helpers.cpp
    src/pipeline/sdr/pipeline_state.cpp
    src/pipeline/sdr/pipeline_query.cpp
    src/pipeline/sdr/recipe/pipeline_recipe_wb.cpp
    src/pipeline/sdr/pipeline_raw.cpp
    src/pipeline/sdr/pipeline_capture_sharpening_mask.cpp
    src/pipeline/sdr/pipeline_roi.cpp
    src/pipeline/sdr/pipeline_render.cpp
    src/pipeline/sdr/pipeline_gpu_dispatch.cpp
    src/pipeline/sdr/pipeline_probes.cpp
    src/backends/ai/object/object_model.cpp
    src/pipeline/sdr/masks/mask_gpu_queue.cpp
    src/pipeline/sdr/masks/object_mask_session.cpp
    src/pipeline/sdr/masks/pipeline_mask_overlay.cpp
    src/pipeline/sdr/pipeline_auto_adjust.cpp
    src/pipeline/sdr/pipeline_lens.cpp
    src/pipeline/sdr/pipeline_ai.cpp
    src/pipeline/sdr/pipeline_x3f.cpp
    src/pipeline/sdr/pipeline_geometry.cpp
    src/pipeline/sdr/pipeline_io.cpp
    src/pipeline/sdr/subject_mask_detector.cpp
    src/domain/geometry/viewport_pyramid.cpp
    src/pipeline/tether/sony_ptpip.cpp
    src/pipeline/tether/sony_ptpip_session.cpp
    src/domain/recipe/adjustment_transfer.cpp
    src/domain/recipe/adjustment_transfer_payload.cpp
    src/domain/recipe/adjustment_transfer_apply.cpp
    src/codecs/raster/xmp_import.cpp
    src/domain/store/ai_model_package.cpp
    src/domain/store/batch_journal.cpp
    src/domain/store/diagnostics.cpp
    src/ffi/session_registry.cpp
    src/ffi/capabilities_ffi.cpp
    src/ffi/file_detect_c.cpp
    src/ffi/session_render_ffi.cpp
    src/ffi/auto_adjust_session.cpp
    src/ffi/viewport_pyramid_c.cpp
    src/ffi/sony_ptpip_c.cpp
    src/ffi/sony_ptpip_session_c.cpp
    src/ffi/domain_c.cpp
    src/ffi/edit_recipe.cpp
    src/ffi/sony2fuji_lens_c.cpp
    src/ffi/sony2fuji_buffer_c.cpp
    src/ffi/inspection_c.cpp
    src/ffi/scopes_ffi.cpp
    src/ffi/export_estimate_ffi.cpp
    src/ffi/capture_metadata_c.cpp
    src/ffi/raw_focus_point_c.cpp
    src/ffi/sony2fuji_hdr.cpp
    src/ffi/sony2fuji_hdr_render.cpp
    src/ffi/sony2fuji_hdr_export.cpp
    src/ffi/store_c.cpp
    src/ffi/dcp_compiler_c.cpp
    src/ffi/camera_input_profile_c.cpp
    src/ffi/lut_compatibility_c.cpp
    src/ffi/xmp_c.cpp
    src/ffi/raster_mask_ffi.cpp
    src/ffi/agent_mask_edit_ffi.cpp
    src/ffi/object_mask_ffi.cpp
    src/ffi/subject_mask_ffi.cpp
    src/backends/gpu/common/lut_gpu.cpp
    src/base/image_stats.cpp
    src/backends/gpu/common/denoise.cpp
    src/backends/gpu/common/compute_denoise.cpp
    src/backends/gpu/common/capture_sharpening_gpu.cpp
    src/backends/gpu/common/eaw_gpu.cpp
    src/backends/gpu/common/eaw_gpu_dispatch.cpp
    src/backends/gpu/common/hdr_gpu.cpp
    src/backends/gpu/common/hdr_gpu_plan.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set_source_files_properties(src/pipeline/sdr/noise_aware_sharpen.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
    set_source_files_properties(src/pipeline/hdr/hdr_display.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
elseif(MSVC)
    set_source_files_properties(src/pipeline/sdr/noise_aware_sharpen.cpp PROPERTIES COMPILE_OPTIONS "/fp:strict")
endif()
if(WIN32)
    list(APPEND CORE_SOURCES src/codecs/raster/display_image_windows.cpp)
elseif(APPLE)
    list(APPEND CORE_SOURCES src/codecs/raster/display_image.cpp)
else()
    list(APPEND CORE_SOURCES
        src/codecs/raster/display_image_portable.cpp
        src/codecs/raster/display_image_portable_codecs.cpp)
endif()
if(APPLE)
    list(APPEND CORE_SOURCES src/codecs/hdr/hdr_image_apple.mm src/backends/ai/object/object_networks_apple.mm)
    set_source_files_properties(src/codecs/hdr/hdr_image_apple.mm src/backends/ai/object/object_networks_apple.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc -Werror=unguarded-availability")
else()
    list(APPEND CORE_SOURCES src/codecs/hdr/hdr_image_portable.cpp src/codecs/hdr/hdr_heif.cpp src/codecs/hdr/hdr_heif_sdr.cpp src/codecs/hdr/hdr_heif_color.cpp src/codecs/hdr/hdr_metadata.cpp)
endif()
list(APPEND CORE_SOURCES src/codecs/hdr/jpeg_mpf.cpp src/codecs/hdr/hdr_jpeg.cpp
    src/codecs/raw/proraw_source.cpp src/codecs/hdr/hdr_storage.cpp src/pipeline/hdr/hdr_stream.cpp)

if(SONY2FUJI_ENABLE_GPU)
    if(WIN32)
        list(APPEND CORE_SOURCES
            src/backends/gpu/d3d11/d3d11_photo.cpp
            src/backends/gpu/d3d11/d3d11_photo_context.cpp
            src/backends/gpu/d3d11/d3d11_photo_passes.cpp
            src/backends/gpu/d3d11/d3d11_photo_spatial.cpp
            src/backends/gpu/d3d11/d3d11_photo_surface.cpp
            src/backends/gpu/d3d11/d3d11_photo_resident.cpp
            src/backends/gpu/d3d11/d3d11_photo_banded.cpp
            src/backends/gpu/d3d11/d3d11_photo_dispatch.cpp
            src/backends/gpu/d3d11/d3d11_denoise.cpp
            src/backends/gpu/d3d11/d3d11_hdr.cpp
            src/backends/gpu/d3d11/d3d11_hdr_context.cpp
            src/backends/gpu/d3d11/d3d11_hdr_passes.cpp
            src/backends/gpu/d3d11/d3d11_hdr_surface.cpp
            src/backends/gpu/common/dxgi_adapter_policy.cpp)
        add_compile_definitions(SONY2FUJI_ENABLE_D3D11)
    endif()
    if(APPLE)
        set(SONY2FUJI_METAL_SDK "macosx")
        if(IOS)
            string(TOLOWER "${CMAKE_OSX_SYSROOT}" _sony2fuji_osx_sysroot_lower)
            if(_sony2fuji_osx_sysroot_lower MATCHES "iphonesimulator")
                set(SONY2FUJI_METAL_SDK "iphonesimulator")
            else()
                set(SONY2FUJI_METAL_SDK "iphoneos")
            endif()
        endif()
        set(SONY2FUJI_METAL_EMBEDDED_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/metal_embedded_libraries.cpp")
        option(SONY2FUJI_REQUIRE_EMBEDDED_METAL "Fail the build when precompiled Metal libraries cannot be embedded" OFF)
        set(SONY2FUJI_METAL_GENERATOR_FLAGS)
        if(SONY2FUJI_REQUIRE_EMBEDDED_METAL)
            set(SONY2FUJI_METAL_GENERATOR_FLAGS --require)
        endif()
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_custom_command(
            OUTPUT "${SONY2FUJI_METAL_EMBEDDED_CPP}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_metal_libraries.py"
                    --source-dir "${CMAKE_CURRENT_SOURCE_DIR}"
                    --output-cpp "${SONY2FUJI_METAL_EMBEDDED_CPP}"
                    --sdk "${SONY2FUJI_METAL_SDK}"
                    --deployment-target "${CMAKE_OSX_DEPLOYMENT_TARGET}"
                    ${SONY2FUJI_METAL_GENERATOR_FLAGS}
            DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_metal_libraries.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/dump_metal_shaders.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/photo_metal_shaders.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_tone_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_tone_curve_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_color_grading_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_log_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/local_masks/gpu_brush_prefix_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_spatial_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/local_masks/photo_dehaze_v5_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/local_masks/photo_clarity_v5_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/local_masks/photo_texture_v5_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/local_masks/photo_resize_v5_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_spot_heal_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_local_masks_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_film_optics_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_color_science_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/photo_gamut_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/dcp_look_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/tone/photo_tone_math.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/tone/photo_tone_curve_math.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/tone/photo_basic_controls_v3.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/tone/photo_tone_controls.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/effects/photo_local_masks.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/effects/photo_dehaze_v5.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/effects/photo_clarity_v5.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/effects/photo_texture_v5.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/color/photo_log_math.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/color/photo_gamut.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_denoise_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_eaw_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_dcp_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_effects_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_sharpen_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_lut_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_stats_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/metal/metal_hdr_shader.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/backends/gpu/common/hdr_gpu_shader_common.h"
            COMMENT "Generating Metal shader library blob (or runtime fallback stub)"
            VERBATIM
        )
        set(SONY2FUJI_METAL_ARC_SOURCES
            src/backends/gpu/metal/metal_lut.mm
            src/backends/gpu/metal/metal_photo.mm
            src/backends/gpu/metal/metal_photo_context.mm
            src/backends/gpu/metal/metal_photo_dispatch.mm
            src/backends/gpu/metal/metal_photo_masks.mm
            src/backends/gpu/metal/metal_photo_passes.mm
            src/backends/gpu/metal/metal_photo_resident.mm
            src/backends/gpu/metal/metal_photo_spatial.mm
            src/backends/gpu/metal/metal_photo_surface.mm
            src/backends/gpu/metal/metal_stats.mm
            src/backends/gpu/metal/metal_denoise.mm
            src/backends/gpu/metal/metal_capture_sharpening.mm
            src/backends/gpu/metal/metal_eaw.mm
            src/backends/gpu/metal/metal_sharpen.mm
            src/backends/gpu/metal/metal_hdr.mm
            src/backends/gpu/metal/metal_hdr_context.mm
            src/backends/gpu/metal/metal_hdr_passes.mm
            src/backends/gpu/metal/metal_hdr_surface.mm
        )
        list(APPEND CORE_SOURCES
            ${SONY2FUJI_METAL_ARC_SOURCES}
            "${SONY2FUJI_METAL_EMBEDDED_CPP}"
        )
        add_compile_definitions(SONY2FUJI_ENABLE_METAL)
        set_source_files_properties(${SONY2FUJI_METAL_ARC_SOURCES} PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    endif()
    set(SONY2FUJI_GLES_SOURCES
        src/backends/gpu/gles/gles_lut.cpp
        src/backends/gpu/gles/gles_photo.cpp
        src/backends/gpu/gles/gles_photo_context.cpp
        src/backends/gpu/gles/gles_photo_passes.cpp
        src/backends/gpu/gles/gles_photo_spatial.cpp
        src/backends/gpu/gles/gles_photo_prelook.cpp
        src/backends/gpu/gles/gles_photo_surface.cpp
        src/backends/gpu/gles/gles_photo_resident.cpp
        src/backends/gpu/gles/gles_photo_dispatch.cpp
        src/backends/gpu/gles/gles_denoise.cpp
        src/backends/gpu/gles/gles_hdr.cpp
        src/backends/gpu/gles/gles_hdr_context.cpp
        src/backends/gpu/gles/gles_hdr_passes.cpp
        src/backends/gpu/gles/gles_hdr_surface.cpp)
    if(ANDROID)
        list(APPEND CORE_SOURCES ${SONY2FUJI_GLES_SOURCES})
        set(SONY2FUJI_ENABLE_GLES ON)
        add_compile_definitions(SONY2FUJI_ENABLE_GLES)
    elseif(UNIX AND NOT APPLE)
        find_path(RAWLAB_EGL_INCLUDE_DIR EGL/egl.h)
        find_path(RAWLAB_GLES31_INCLUDE_DIR GLES3/gl31.h)
        find_library(RAWLAB_EGL_LIBRARY NAMES EGL)
        find_library(RAWLAB_GLES_LIBRARY NAMES GLESv2 GLESv3)
        if(RAWLAB_EGL_INCLUDE_DIR AND RAWLAB_GLES31_INCLUDE_DIR AND RAWLAB_EGL_LIBRARY AND RAWLAB_GLES_LIBRARY)
            list(APPEND CORE_SOURCES ${SONY2FUJI_GLES_SOURCES})
            set(SONY2FUJI_ENABLE_GLES ON)
            add_compile_definitions(SONY2FUJI_ENABLE_GLES)
        elseif(SONY2FUJI_REQUIRE_GLES)
            message(FATAL_ERROR "EGL and OpenGL ES 3.1 development files are required when SONY2FUJI_REQUIRE_GLES=ON")
        endif()
    endif()
endif()

add_library(sony2fuji_core_objects OBJECT ${CORE_SOURCES})
set_target_properties(sony2fuji_core_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(SONY2FUJI_CORE_LINK_LIBRARIES
    uhdr rawlab_jpeg rawlab_spng rawlab_sqlite3 rawlab_pugixml rawlab_cpu_executor rawlab_hwy
    ${LIBRAW_LIBRARY}
    ${SONY2FUJI_TIFF_TARGET}
)
if(SONY2FUJI_ENABLE_X3F)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES rawlab_x3f)
endif()
if(NOT APPLE)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES heif rawlab_lcms)
    target_include_directories(sony2fuji_core_objects BEFORE PRIVATE "${RAWLAB_HDR_LCMS_INCLUDE}")
endif()
if(APPLE)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES
        "-framework Foundation" "-framework CoreImage"
        "-framework CoreGraphics" "-framework ImageIO" "-framework CoreFoundation"
        "-framework CoreML" "-framework CoreVideo" "-framework Vision")
endif()
target_include_directories(sony2fuji_core_objects PRIVATE
    third_party
    "${RAWLAB_HDR_UHDR_INCLUDE}"
    "${RAWLAB_HDR_XML_INCLUDE}"
)
if(WIN32)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES windowscodecs ole32 psapi bcrypt normaliz)
endif()
if(SONY2FUJI_ENABLE_GPU AND WIN32)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES d3d11 dxgi d3dcompiler)
endif()
if(SONY2FUJI_ENABLE_LENSFUN)
    if(TARGET ${LENSFUN_LIBRARY})
        target_include_directories(sony2fuji_core_objects PRIVATE $<TARGET_PROPERTY:${LENSFUN_LIBRARY},INTERFACE_INCLUDE_DIRECTORIES>)
    elseif(LENSFUN_INCLUDE_DIRS)
        target_include_directories(sony2fuji_core_objects PRIVATE ${LENSFUN_INCLUDE_DIRS})
    endif()
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES ${LENSFUN_LIBRARY})
endif()
if(SONY2FUJI_ENABLE_DNGSDK)
    target_compile_definitions(sony2fuji_core_objects PRIVATE SONY2FUJI_ENABLE_DNGSDK)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES ${DNGSDK_LIBRARY})
endif()
if(SONY2FUJI_DENOISE_LIBRARIES)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES ${SONY2FUJI_DENOISE_LIBRARIES})
endif()
if(MSVC)
    target_compile_options(sony2fuji_core_objects PRIVATE /W4 /O2 /utf-8)
    target_compile_definitions(sony2fuji_core_objects PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(sony2fuji_core_objects PRIVATE -Wall -Wextra -O3)
endif()
if(SONY2FUJI_ENABLE_OPENMP AND OpenMP_CXX_FOUND)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES OpenMP::OpenMP_CXX)
endif()
if(TARGET ZLIB::ZLIB)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES ZLIB::ZLIB)
endif()
if(APPLE)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES "-framework Foundation")
endif()
if(SONY2FUJI_ENABLE_GPU AND APPLE)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES "-framework Metal" "-framework IOSurface")
endif()
if(SONY2FUJI_ENABLE_GPU AND ANDROID)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES EGL GLESv3 log)
elseif(SONY2FUJI_ENABLE_GPU AND SONY2FUJI_ENABLE_GLES AND UNIX AND NOT APPLE)
    target_include_directories(sony2fuji_core_objects PRIVATE "${RAWLAB_EGL_INCLUDE_DIR}" "${RAWLAB_GLES31_INCLUDE_DIR}")
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES "${RAWLAB_EGL_LIBRARY}" "${RAWLAB_GLES_LIBRARY}")
endif()

find_package(Threads REQUIRED)
add_library(rawlab_gpu_common INTERFACE)
target_include_directories(rawlab_gpu_common INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

set(RAWLAB_GPU_COMMON_OBJECT_SOURCES src/base/gpu_memory_budget.cpp)
if(SONY2FUJI_ENABLE_GPU AND WIN32)
    list(APPEND RAWLAB_GPU_COMMON_OBJECT_SOURCES src/backends/gpu/common/d3d11_allocator.cpp)
endif()
add_library(rawlab_gpu_common_objects OBJECT ${RAWLAB_GPU_COMMON_OBJECT_SOURCES})
set_target_properties(rawlab_gpu_common_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(rawlab_gpu_common_objects PRIVATE rawlab_gpu_common)
if(SONY2FUJI_ENABLE_GPU AND WIN32)
    target_compile_definitions(rawlab_gpu_common_objects PRIVATE SONY2FUJI_ENABLE_D3D11)
endif()
if(MSVC)
    target_compile_options(rawlab_gpu_common_objects PRIVATE /W4 /O2 /utf-8)
    target_compile_definitions(rawlab_gpu_common_objects PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(rawlab_gpu_common_objects PRIVATE -Wall -Wextra -O3)
endif()

add_subdirectory(src/analog)
target_compile_definitions(sony2fuji_core_objects PRIVATE RAWLAB_ANALOG_LINKED=1)
list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES Threads::Threads)
if(ANDROID)
    list(APPEND SONY2FUJI_CORE_LINK_LIBRARIES log)
endif()

target_link_libraries(sony2fuji_core_objects PRIVATE ${SONY2FUJI_CORE_LINK_LIBRARIES})

add_library(sony2fuji_core STATIC $<TARGET_OBJECTS:sony2fuji_core_objects> $<TARGET_OBJECTS:rawlab_gpu_common_objects> $<TARGET_OBJECTS:rawlab_analog_objects>)
if(CMAKE_GENERATOR STREQUAL "Xcode")
    # Xcode skips static archives that contain only TARGET_OBJECTS without a compiled source.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sony2fuji-core-anchor.cpp" "// Xcode archive anchor.\n")
    target_sources(sony2fuji_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sony2fuji-core-anchor.cpp")
endif()
target_link_libraries(sony2fuji_core ${SONY2FUJI_CORE_LINK_LIBRARIES})

if(BUILD_SHARED_LIB)
    add_library(sony2fuji SHARED $<TARGET_OBJECTS:sony2fuji_core_objects> $<TARGET_OBJECTS:rawlab_gpu_common_objects> $<TARGET_OBJECTS:rawlab_analog_objects>)
    if(CMAKE_GENERATOR STREQUAL "Xcode")
        # Xcode skips linking targets that contain only TARGET_OBJECTS without a compiled source.
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sony2fuji-shared-anchor.cpp" "// Xcode framework anchor.\n")
        target_sources(sony2fuji PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sony2fuji-shared-anchor.cpp")
    endif()
    target_link_libraries(sony2fuji ${SONY2FUJI_CORE_LINK_LIBRARIES})
    if(MSVC)
        target_compile_options(sony2fuji PRIVATE /W4 /O2 /utf-8)
        target_compile_definitions(sony2fuji PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
        set_target_properties(sony2fuji PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    else()
        target_compile_options(sony2fuji PRIVATE -Wall -Wextra -O3)
    endif()

    if(IOS)
        set_target_properties(sony2fuji PROPERTIES
            FRAMEWORK TRUE
            FRAMEWORK_VERSION A
            MACOSX_FRAMEWORK_IDENTIFIER com.sony2fuji.lib
            XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER com.sony2fuji.lib
        )
    endif()
endif()

if(BUILD_CLI)
    add_executable(rawlab_lut_probe tools/lut_contract_probe.cpp)
    target_include_directories(rawlab_lut_probe PRIVATE third_party)
    target_link_libraries(rawlab_lut_probe sony2fuji_core)
    add_executable(sony2fuji_cli src/cli/main.cpp src/cli/agent_commands.cpp src/cli/agent_commands_ai.cpp src/cli/agent_commands_auto.cpp src/cli/agent_commands_hdr.cpp src/cli/agent_commands_inspect.cpp src/cli/agent_commands_ops.cpp src/cli/bsh_cli_report.cpp src/cli/raw_info.cpp)
    if(SONY2FUJI_ENABLE_DNGSDK)
        target_compile_definitions(sony2fuji_cli PRIVATE SONY2FUJI_ENABLE_DNGSDK)
    endif()
    target_include_directories(sony2fuji_cli PRIVATE third_party)
    target_link_libraries(sony2fuji_cli sony2fuji_core)
    set_target_properties(sony2fuji_cli PROPERTIES OUTPUT_NAME sony2fuji)
endif()

if(BUILD_EXAMPLES)
    add_executable(sony2fuji_example examples/simple_example.cpp)
    target_link_libraries(sony2fuji_example sony2fuji_core)
endif()

if(ANDROID AND SONY2FUJI_ENABLE_WAVELET_DENOISE)
    add_executable(wavelet_denoise_tests EXCLUDE_FROM_ALL tests/wavelet_denoise_tests.cpp)
    set_target_properties(wavelet_denoise_tests PROPERTIES RAWLAB_IS_TEST_TARGET TRUE)
    target_link_libraries(wavelet_denoise_tests sony2fuji_core ${SONY2FUJI_DENOISE_LIBRARIES})
    target_compile_options(wavelet_denoise_tests PRIVATE -UNDEBUG)
endif()

if(ANDROID AND SONY2FUJI_ENABLE_GPU)
    add_executable(gles_lut_binding_tests EXCLUDE_FROM_ALL tests/gles_lut_binding_tests.cpp)
    set_target_properties(gles_lut_binding_tests PROPERTIES RAWLAB_IS_TEST_TARGET TRUE)
    target_link_libraries(gles_lut_binding_tests sony2fuji_core)
    target_compile_options(gles_lut_binding_tests PRIVATE -UNDEBUG)
endif()

if(ANDROID AND SONY2FUJI_ENABLE_GPU AND SONY2FUJI_ENABLE_CHROMA_DENOISE AND SONY2FUJI_ENABLE_WAVELET_DENOISE)
    add_executable(gpu_filter_tests EXCLUDE_FROM_ALL tests/metal_denoise_tests.cpp)
    set_target_properties(gpu_filter_tests PROPERTIES RAWLAB_IS_TEST_TARGET TRUE)
    target_link_libraries(gpu_filter_tests sony2fuji_core ${SONY2FUJI_DENOISE_LIBRARIES})
    target_compile_options(gpu_filter_tests PRIVATE -UNDEBUG)
endif()

if(BUILD_TESTING)
    include(tests/CMakeLists.txt)
endif()

include(cmake/ai-denoise.cmake)

if(TARGET rawlab_dualdn_core)
    target_sources(rawlab_dualdn_core PRIVATE src/base/atomic_output_transaction.cpp)
endif()

if(BUILD_TESTING)
    include(tests/analog/CMakeLists.txt)
    include(tests/finalize.cmake)
endif()

install(TARGETS sony2fuji_core
    ARCHIVE DESTINATION lib
)
install(FILES third_party/nlohmann/LICENSE.MIT DESTINATION share/licenses/sony2fuji)
install(FILES third_party/pugixml/LICENSE.md DESTINATION share/licenses/sony2fuji RENAME pugixml-LICENSE.md)

if(BUILD_SHARED_LIB)
    install(TARGETS sony2fuji
        LIBRARY DESTINATION lib
        FRAMEWORK DESTINATION Library/Frameworks
    )
endif()

if(BUILD_CLI)
    install(TARGETS sony2fuji_cli
        RUNTIME DESTINATION bin
    )
endif()

install(DIRECTORY include/sony2fuji
    DESTINATION include
)
