set(RAWLAB_HDR_DISPLAY_ALLOCATOR_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/../../../lutools/src/backends/gpu/common/d3d11_allocator.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../../lutools/src/base/gpu_memory_budget.cpp"
)
add_library(rawlab_hdr_display SHARED Native.cpp ${RAWLAB_HDR_DISPLAY_ALLOCATOR_SOURCES})
target_compile_features(rawlab_hdr_display PRIVATE cxx_std_17)
target_compile_definitions(rawlab_hdr_display PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(rawlab_hdr_display PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../lutools/src")
target_link_libraries(rawlab_hdr_display PRIVATE d3d11 dxgi d3dcompiler d3d9 user32 gdi32)
set_target_properties(rawlab_hdr_display PROPERTIES OUTPUT_NAME rawlab-hdr-display
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/hdr-display")
if(BUILD_TESTING)
    add_executable(hdr_display_tests NativeTests.cpp ${RAWLAB_HDR_DISPLAY_ALLOCATOR_SOURCES})
    target_compile_features(hdr_display_tests PRIVATE cxx_std_17)
    target_compile_definitions(hdr_display_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(hdr_display_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../lutools/src")
    target_link_libraries(hdr_display_tests PRIVATE d3d11 dxgi d3dcompiler d3d9 user32 gdi32)
    add_test(NAME hdr_display_shader_warp COMMAND hdr_display_tests)
    set_tests_properties(hdr_display_shader_warp PROPERTIES SKIP_RETURN_CODE 77 LABELS "windows;hdr;d3d11;ci_windows")
endif()
