if(NOT IOS)
    rawlab_add_test(
        NAME gpu_admission
        SOURCES tests/gpu_admission_tests.cpp
        LIBRARIES sony2fuji_core
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME gpu_execution_plan
        SOURCES tests/gpu_execution_plan_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME simulated_vram
        SOURCES tests/simulated_vram_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME sdr_memory_admission
        SOURCES tests/sdr_memory_admission_tests.cpp
        INCLUDES src third_party
        DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        LIBRARIES sony2fuji_core
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME mobile_memory_budget
        SOURCES tests/mobile_memory_budget_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_GPU AND WIN32)
        # Hardware adapter required; each run is its own process because the HDR context
        # reads the switch once, when it creates its device.
        rawlab_add_test(
            NAME simulated_vram_d3d11_real
            COMMAND simulated_vram_tests --d3d11 0
            ENVIRONMENT "SONY2FUJI_SIMULATED_VRAM_BYTES="
            SKIP_RETURN_CODE 77
            LABELS gpu d3d11 hw_gpu
        )
        rawlab_add_test(
            NAME simulated_vram_d3d11_8g
            COMMAND simulated_vram_tests --d3d11 8589934592
            ENVIRONMENT "SONY2FUJI_SIMULATED_VRAM_BYTES=8589934592"
            SKIP_RETURN_CODE 77
            LABELS gpu d3d11 hw_gpu
        )
        # 计划器记账：设备账本的实际峰值不超过整幅常驻计划的 1.1 倍（#933）。
        rawlab_add_test(
            NAME gpu_execution_plan_d3d11_real
            COMMAND gpu_execution_plan_tests --d3d11 0
            ENVIRONMENT "SONY2FUJI_SIMULATED_VRAM_BYTES="
            SKIP_RETURN_CODE 77
            LABELS gpu d3d11 hw_gpu
        )
        rawlab_add_test(
            NAME gpu_execution_plan_d3d11_8g
            COMMAND gpu_execution_plan_tests --d3d11 8589934592
            ENVIRONMENT "SONY2FUJI_SIMULATED_VRAM_BYTES=8589934592"
            SKIP_RETURN_CODE 77
            LABELS gpu d3d11 hw_gpu
        )
    endif()
endif()

if(NOT IOS AND NOT ANDROID)
    if(APPLE AND SONY2FUJI_ENABLE_GPU)
        rawlab_add_test(
            NAME metal_workspace
            SOURCES tests/metal_workspace_tests.mm
            LIBRARIES sony2fuji_core "-framework Metal" "-framework Foundation"
            ENVIRONMENT
                "MTL_SHADER_VALIDATION=1"
                "MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1"
                "MTL_SHADER_VALIDATION_ABORT_ON_FAULT=1"
            LABELS gpu metal metal_arm64 ci_macos_arm64
        )
    endif()
    # d3d11_shader 取 120 s：整个测试在 RTX 4090 PC 上约 17 s、托管机上约 25–37 s，留 3 倍以上余量；
    # 逐入口的尺寸/耗时上限在测试源码的上限表里。
    if(WIN32)
        rawlab_add_test(
            NAME d3d11_shader
            SOURCES tests/d3d11_shader_tests.cpp
            INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/src"
            LIBRARIES d3dcompiler
            LABELS gpu d3d11 ci_windows
            TIMEOUT 120
        )
    endif()
    if(RAWLAB_GLSLANG AND RAWLAB_SHADER_PYTHON)
        rawlab_add_test(
            NAME gles_shader
            COMMAND "${RAWLAB_SHADER_PYTHON}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_gles_shader.py" --validator "${RAWLAB_GLSLANG}"
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
            TIMEOUT ${RAWLAB_SHADER_COMPILE_TEST_TIMEOUT}
        )
    elseif(RAWLAB_SHADER_PYTHON)
        rawlab_add_test(
            NAME gles_shader
            COMMAND "${RAWLAB_SHADER_PYTHON}" -c
                "import sys; print('SKIP gles_shader: glslangValidator unavailable'); sys.exit(77)"
            SKIP_RETURN_CODE 77
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    if(RAWLAB_SHADER_PYTHON)
        # 编译真实 Binding 代码块，避免为顺序测试桩化整套 photo/denoise 渲染 API。
        set(gles_bindings_header "${CMAKE_CURRENT_BINARY_DIR}/gles_binding_order_bindings.h")
        add_custom_command(OUTPUT "${gles_bindings_header}"
            COMMAND "${RAWLAB_SHADER_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/extract_gles_bindings.py"
                "${gles_bindings_header}"
            DEPENDS tests/extract_gles_bindings.py src/backends/gpu/gles/gles_lut.cpp src/backends/gpu/gles/gles_photo_context.cpp src/backends/gpu/gles/gles_denoise.cpp
            VERBATIM)
        set(gles_order_opts -Wall -Wextra)
        if(MSVC)
            set(gles_order_opts /W4 /utf-8)
        endif()
        add_executable(gles_binding_order_tests tests/gles_binding_order_tests.cpp "${gles_bindings_header}")
        target_include_directories(gles_binding_order_tests PRIVATE tests/gles_stub "${CMAKE_CURRENT_BINARY_DIR}")
        target_compile_options(gles_binding_order_tests PRIVATE ${gles_order_opts})
        foreach(binding lut photo denoise)
            rawlab_add_test(
                NAME gpu_gles_binding_order_${binding}
                COMMAND gles_binding_order_tests ${binding}
                LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
            )
        endforeach()
    endif()
    set(gles_stub_libs Threads::Threads rawlab_hwy)
    if(MINGW)
        list(APPEND gles_stub_libs bcrypt)
    endif()
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND gles_stub_libs ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    if(MSVC)
        set(gles_stub_opts /W4 /utf-8 /UNDEBUG /USONY2FUJI_ENABLE_METAL)
        set(gles_photo_opts /W4 /utf-8 /UNDEBUG /USONY2FUJI_ENABLE_METAL /USONY2FUJI_ENABLE_D3D11)
        set(gles_stub_defs SONY2FUJI_ENABLE_GLES SONY2FUJI_FAKE_EGL_GLES NOMINMAX)
    else()
        set(gles_stub_opts -Wall -Wextra -UNDEBUG -USONY2FUJI_ENABLE_METAL)
        set(gles_photo_opts -Wall -Wextra -UNDEBUG -USONY2FUJI_ENABLE_METAL -USONY2FUJI_ENABLE_D3D11)
        set(gles_stub_defs SONY2FUJI_ENABLE_GLES SONY2FUJI_FAKE_EGL_GLES)
    endif()
    rawlab_add_test(
        NAME gpu_gles_lut_binding
        TARGET gles_lut_binding_tests
        SOURCES tests/gles_lut_binding_tests.cpp
            src/backends/gpu/gles/gles_lut.cpp src/backends/gpu/common/lut_gpu.cpp src/domain/color/lut_applicator.cpp src/domain/color/lut_parser.cpp
        INCLUDES tests/gles_stub
        LIBRARIES ${gles_stub_libs}
        DEFINES ${gles_stub_defs}
        COMPILE_OPTIONS ${gles_stub_opts}
        LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME gpu_gles_lut_init_failure_binding
        COMMAND gles_lut_binding_tests --init-failure
        LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
    )
    rawlab_add_test(
        NAME gpu_gles_lut_init_retry
        COMMAND gles_lut_binding_tests --init-retry
        LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
    )
    set(compute_reuse_defs ${gles_stub_defs})
    if(RAWLAB_GLSLANG)
        list(APPEND compute_reuse_defs RAWLAB_GLSLANG_PATH="${RAWLAB_GLSLANG}")
    endif()
    rawlab_add_test(
        NAME compute_denoise_reuse
        SOURCES tests/compute_denoise_reuse_tests.cpp
            src/backends/gpu/common/compute_denoise.cpp src/backends/gpu/gles/gles_denoise.cpp src/domain/effects/photo_effects.cpp
        INCLUDES tests/gles_stub
        LIBRARIES ${gles_stub_libs}
        DEFINES ${compute_reuse_defs}
        COMPILE_OPTIONS ${gles_photo_opts}
        LABELS gpu gles_shader denoise ci_macos_arm64 ci_macos_x86_64
    )
    if(RAWLAB_GLSLANG)
        set(gles_photo_sources
            src/backends/gpu/gles/gles_photo.cpp
            src/backends/gpu/gles/gles_photo_context.cpp
            src/backends/gpu/gles/gles_photo_passes.cpp
            src/backends/gpu/gles/gles_photo_spatial.cpp
            src/backends/gpu/gles/gles_photo_prelook.cpp
            src/backends/gpu/gles/gles_photo_surface.cpp
            src/backends/gpu/gles/gles_photo_resident.cpp
            src/backends/gpu/gles/gles_photo_dispatch.cpp
            src/backends/gpu/gles/gles_denoise.cpp src/backends/gpu/common/compute_denoise.cpp
            src/backends/gpu/common/capture_sharpening_gpu.cpp
            src/backends/gpu/common/denoise.cpp src/backends/gpu/common/eaw_gpu.cpp src/backends/gpu/common/eaw_gpu_dispatch.cpp src/backends/gpu/gles/gles_lut.cpp src/backends/gpu/common/lut_gpu.cpp
            src/pipeline/sdr/chroma_denoise.cpp src/domain/color/lut_applicator.cpp src/domain/color/lut_parser.cpp
            src/domain/color/color_converter.cpp src/domain/color/photo_color.cpp src/domain/effects/photo_effects.cpp
            src/domain/tone/photo_tone_controls.cpp src/domain/tone/photo_basic_controls_v3.cpp
            src/domain/color/dcp_look.cpp src/base/pinned_source_file.cpp
            src/domain/effects/photo_atmosphere.cpp src/domain/effects/photo_dehaze_v5.cpp src/domain/effects/photo_clarity_v5.cpp src/domain/effects/photo_texture_v5.cpp src/backends/cpu_hwy/simd_hwy.cpp src/domain/color/photo_color_grading.cpp src/domain/tone/photo_tone_curve.cpp
            src/domain/color/photo_calibration.cpp src/domain/color/photo_point_color.cpp src/domain/color/photo_selective_color.cpp
            src/domain/color/photo_bw_mixer.cpp src/domain/effects/photo_sharpen_v2.cpp src/domain/effects/photo_defringe.cpp
            src/domain/effects/photo_film_optics.cpp src/domain/effects/photo_local_masks.cpp src/domain/effects/photo_local_masks_models.cpp src/domain/effects/photo_local_masks_brush_cache.cpp src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.cpp src/domain/effects/photo_spot_heal.cpp
            src/domain/geometry/photo_geometry.cpp src/pipeline/sdr/analog_registry.cpp src/pipeline/sdr/analog_loader.cpp
            src/base/gpu_memory_budget.cpp src/domain/gpu_plan/gpu_execution_plan.cpp src/domain/gpu_plan/photo_gpu_stages.cpp)
        rawlab_add_test(
            NAME gpu_gles_photo_pixel
            TARGET gles_photo_pixel_tests
            SOURCES tests/gles_photo_pixel_tests.cpp ${gles_photo_sources}
            ARGS --skip-basic-v5
            INCLUDES tests/gles_stub third_party
            LIBRARIES ${gles_stub_libs}
            DEFINES ${gles_stub_defs} RAWLAB_GLSLANG_PATH="${RAWLAB_GLSLANG}"
            COMPILE_OPTIONS ${gles_photo_opts}
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
        # 版本 5 的对比单独登记：两部分合在一起会超过 ctest 默认的 1500 秒，分开还能并行。
        rawlab_add_test(
            NAME gpu_gles_photo_pixel_v5
            COMMAND gles_photo_pixel_tests --only-basic-v5
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME gpu_gles_raster_mask
            TARGET gles_raster_mask_tests
            SOURCES tests/gpu/raster_mask_gpu_tests.cpp src/domain/effects/raster_mask_codec.cpp src/domain/effects/raster_mask_feather.cpp ${gles_photo_sources}
            INCLUDES . tests tests/gles_stub third_party
            LIBRARIES ${gles_stub_libs} ZLIB::ZLIB
            DEFINES ${gles_stub_defs} RAWLAB_GLSLANG_PATH="${RAWLAB_GLSLANG}"
            COMPILE_OPTIONS ${gles_photo_opts}
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME gpu_gles_wave3c
            TARGET gles_wave3c_gpu_tests
            SOURCES tests/gles_wave3c_gpu_tests.cpp ${gles_photo_sources}
            INCLUDES tests/gles_stub third_party
            LIBRARIES ${gles_stub_libs}
            DEFINES ${gles_stub_defs} RAWLAB_GLSLANG_PATH="${RAWLAB_GLSLANG}"
            COMPILE_OPTIONS ${gles_photo_opts}
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
        # sony2fuji_core 里的 gpu_memory_budget.cpp 在 Linux 上按宿主 /proc/meminfo 定预算；
        # GLES 关闭时若链接它，测试结果会随宿主内存变化。所以非 Apple 的 Unix 一律自带桩版源文件。
        if(SONY2FUJI_ENABLE_GLES OR (UNIX AND NOT APPLE))
            set(gles_hdr_vm_sources
                src/backends/gpu/gles/gles_hdr.cpp
                src/backends/gpu/gles/gles_hdr_context.cpp
                src/backends/gpu/gles/gles_hdr_passes.cpp
                src/backends/gpu/gles/gles_hdr_surface.cpp
                src/backends/gpu/common/hdr_gpu.cpp
                src/backends/gpu/common/hdr_gpu_plan.cpp
                src/pipeline/hdr/hdr_rendering.cpp
                src/pipeline/hdr/hdr_detail.cpp
                src/pipeline/hdr/hdr_display.cpp
                src/domain/hdr/hdr_look.cpp
                src/backends/cpu_hwy/hdr_hwy.cpp
                src/backends/cpu_hwy/lut_hwy.cpp
                src/backends/cpu_hwy/simd_hwy.cpp
                src/domain/color/lut_parser.cpp
                src/domain/color/lut_applicator.cpp
                src/domain/color/color_converter.cpp
                src/domain/color/photo_color.cpp
                src/domain/color/photo_color_grading.cpp
                src/domain/tone/photo_tone_curve.cpp
                src/domain/effects/photo_effects.cpp
                src/domain/geometry/photo_geometry.cpp
                src/base/gpu_memory_budget.cpp
                src/base/hdr_sdr_bridge.cpp
                src/base/pinned_source_file.cpp)
            set(gles_hdr_vm_libs rawlab_cpu_executor ${gles_stub_libs})
        else()
            set(gles_hdr_vm_sources
                src/backends/gpu/gles/gles_hdr.cpp
                src/backends/gpu/gles/gles_hdr_context.cpp
                src/backends/gpu/gles/gles_hdr_passes.cpp
                src/backends/gpu/gles/gles_hdr_surface.cpp)
            set(gles_hdr_vm_libs sony2fuji_core ${gles_stub_libs})
        endif()
        rawlab_add_test(
            NAME gpu_gles_hdr
            TARGET gles_hdr_gpu_tests
            SOURCES tests/gles_hdr_gpu_tests.cpp ${gles_hdr_vm_sources}
            INCLUDES tests/gles_stub src third_party
            LIBRARIES ${gles_hdr_vm_libs}
            DEFINES ${gles_stub_defs} RAWLAB_GLSLANG_PATH="${RAWLAB_GLSLANG}"
                SONY2FUJI_HDR_LOOK_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/hdr-look-linear.cube"
            COMPILE_OPTIONS ${gles_photo_opts}
            LABELS gpu gles_shader hdr ci_macos_arm64 ci_macos_x86_64
        )
        # 未接真实硬件适配器前的占位探针：所有平台统一返回 77 SKIP，避免空壳绿灯。
        rawlab_add_test(
            NAME gpu_gles_hw_photo
            COMMAND gles_photo_pixel_tests --hardware-gles
            SKIP_RETURN_CODE 77
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME gpu_d3d11_hw_photo
            COMMAND gles_photo_pixel_tests --hardware-d3d11
            SKIP_RETURN_CODE 77
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME gpu_gles_renderer_retry
            TARGET gles_renderer_retry_tests
            SOURCES tests/gles_renderer_retry_tests.cpp ${gles_photo_sources}
            INCLUDES tests/gles_stub tests third_party
            LIBRARIES ${gles_stub_libs}
            DEFINES ${gles_stub_defs} RAWLAB_GLES_TESTING RAWLAB_GLSLANG_PATH="${RAWLAB_GLSLANG}"
            COMPILE_OPTIONS ${gles_photo_opts}
            LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
        )
    elseif(RAWLAB_SHADER_PYTHON)
        foreach(gles_skip_test gpu_gles_photo_pixel gpu_gles_photo_pixel_v5 gpu_gles_hw_photo gpu_d3d11_hw_photo)
            rawlab_add_test(
                NAME ${gles_skip_test}
                COMMAND "${RAWLAB_SHADER_PYTHON}" -c
                    "import sys; print('SKIP ${gles_skip_test}: glslangValidator unavailable'); sys.exit(77)"
                SKIP_RETURN_CODE 77
                LABELS gpu gles_shader ci_macos_arm64 ci_macos_x86_64
            )
        endforeach()
    endif()
    set(d3d11_cache_libs)
    if(WIN32)
        list(APPEND d3d11_cache_libs d3dcompiler)
    endif()
    set(d3d11_cache_opts -Wall -Wextra)
    if(MSVC)
        set(d3d11_cache_opts /W4 /utf-8)
    endif()
    rawlab_add_test(
        NAME d3d11_shader_cache
        SOURCES tests/d3d11_shader_cache_tests.cpp src/base/atomic_output_transaction.cpp
        LIBRARIES ${d3d11_cache_libs}
        COMPILE_OPTIONS ${d3d11_cache_opts}
        LABELS gpu d3d11 ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(APPLE)
        set(metal_retry_libs Threads::Threads "-framework Metal" "-framework Foundation")
        if(SONY2FUJI_DENOISE_LIBRARIES)
            list(APPEND metal_retry_libs ${SONY2FUJI_DENOISE_LIBRARIES})
        endif()
        rawlab_add_test(
            NAME gpu_metal_lut_init_retry
            TARGET metal_lut_init_retry_tests
            SOURCES tests/metal_lut_init_retry_tests.mm
                src/backends/gpu/common/lut_gpu.cpp src/domain/color/lut_applicator.cpp src/domain/color/lut_parser.cpp
                "${SONY2FUJI_METAL_EMBEDDED_CPP}"
            LIBRARIES ${metal_retry_libs}
            COMPILE_OPTIONS -UNDEBUG "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>"
            LABELS gpu metal lut ci_macos_arm64 ci_macos_x86_64
        )
        rawlab_add_test(
            NAME gpu_metal_lut_bounds
            TARGET metal_lut_bounds_tests
            SOURCES tests/metal_lut_bounds_tests.mm
                src/backends/gpu/common/lut_gpu.cpp src/domain/color/lut_applicator.cpp src/domain/color/lut_parser.cpp
                "${SONY2FUJI_METAL_EMBEDDED_CPP}"
            LIBRARIES ${metal_retry_libs}
            COMPILE_OPTIONS -UNDEBUG "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>"
            LABELS gpu metal lut ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    set(no_backend_libs Threads::Threads)
    if(MINGW)
        list(APPEND no_backend_libs bcrypt)
    endif()
    if(SONY2FUJI_DENOISE_LIBRARIES)
        list(APPEND no_backend_libs ${SONY2FUJI_DENOISE_LIBRARIES})
    endif()
    if(MSVC)
        set(no_backend_opts /W4 /utf-8 /UNDEBUG /USONY2FUJI_ENABLE_METAL /USONY2FUJI_ENABLE_GLES /USONY2FUJI_ENABLE_D3D11)
        set(no_backend_defs NOMINMAX)
    else()
        set(no_backend_opts -Wall -Wextra -UNDEBUG -USONY2FUJI_ENABLE_METAL -USONY2FUJI_ENABLE_GLES -USONY2FUJI_ENABLE_D3D11)
        set(no_backend_defs)
    endif()
    rawlab_add_test(
        NAME lut_gpu_no_backend
        SOURCES tests/lut_gpu_no_backend_tests.cpp
            src/backends/gpu/common/lut_gpu.cpp src/domain/color/lut_applicator.cpp src/domain/color/lut_parser.cpp
        LIBRARIES ${no_backend_libs}
        DEFINES ${no_backend_defs}
        COMPILE_OPTIONS ${no_backend_opts}
        LABELS gpu lut ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_GPU AND (APPLE OR WIN32))
        rawlab_add_test(
            NAME gpu_photo
            SOURCES tests/gpu_photo_tests.cpp
            LIBRARIES sony2fuji_core
            ENVIRONMENT "SONY2FUJI_TEST_GPU=1"
            SKIP_RETURN_CODE 77
            LABELS gpu hw_gpu
        )
    endif()
    rawlab_add_test(
        NAME gpu_diagnostics
        SOURCES tests/gpu_diagnostics_tests.cpp
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME photo_spatial_gpu
        TARGET photo_spatial_gpu_tests
        SOURCES tests/photo_spatial_gpu_tests.cpp
        INCLUDES third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    if(SONY2FUJI_ENABLE_GPU AND APPLE)
        rawlab_add_test(
            NAME metal_wave3a_gpu
            SOURCES tests/metal_wave3a_gpu_tests.mm
            INCLUDES src tests
            DEFINES TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
            LIBRARIES sony2fuji_core "-framework Metal" "-framework Foundation"
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG} "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>"
            SKIP_RETURN_CODE 77
            LABELS gpu metal ci_macos_arm64 ci_macos_x86_64
        )
    endif()
    if(SONY2FUJI_ENABLE_GPU AND (APPLE OR WIN32))
        rawlab_add_test(
            NAME d3d11_wave3b_gpu
            SOURCES tests/d3d11_wave3b_gpu_tests.cpp
            INCLUDES src tests
            LIBRARIES sony2fuji_core
            COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
            ENVIRONMENT "SONY2FUJI_TEST_GPU=1"
            SKIP_RETURN_CODE 77
            LABELS gpu d3d11 hw_gpu
        )
    endif()
    rawlab_add_test(
        NAME spot_heal_gpu
        SOURCES tests/spot_heal_gpu_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS gpu spot_heal ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME local_masks_gpu
        SOURCES tests/local_masks_gpu_tests.cpp
        INCLUDES src tests third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        LABELS gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME raster_mask_gpu
        SOURCES tests/gpu/raster_mask_gpu_tests.cpp
        INCLUDES . src tests third_party
        LIBRARIES sony2fuji_core
        COMPILE_OPTIONS ${RAWLAB_UNDEBUG_FLAG}
        SKIP_RETURN_CODE 77
        LABELS gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
    rawlab_add_test(
        NAME m5_surface_contract
        SOURCES tests/m5_surface_contract_tests.cpp
        INCLUDES src third_party
        LIBRARIES sony2fuji_core
        LABELS core gpu ci_macos_arm64 ci_macos_x86_64 ci_windows
    )
endif()
