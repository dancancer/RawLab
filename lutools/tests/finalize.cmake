set(_rawlab_test_costs
    gpu_gles_photo_pixel 900 gpu_gles_photo_pixel_v5 900 gpu_gles_wave3c 150 look_exactness 140 look_exactness_off 140
    x3f_parallel_contracts 100 look_exactness_fast 75 agent_commands 60 x3f_bridge_contracts 60
    wavelet_chroma 50 x3f_decoder_contracts 40 hsl_wavelet_cache 40 edit_recipe_cli 40
    wavelet_denoise 35 abi_layout_fixture 35)
while(_rawlab_test_costs)
    list(POP_FRONT _rawlab_test_costs _rawlab_cost_test _rawlab_cost_seconds)
    if(TEST "${_rawlab_cost_test}")
        set_tests_properties("${_rawlab_cost_test}" PROPERTIES COST "${_rawlab_cost_seconds}")
    endif()
endwhile()

get_property(_rawlab_registered_test_targets GLOBAL PROPERTY RAWLAB_REGISTERED_TEST_TARGETS)
if(_rawlab_registered_test_targets)
    list(REMOVE_DUPLICATES _rawlab_registered_test_targets)
    add_custom_target(rawlab_test_binaries DEPENDS ${_rawlab_registered_test_targets})
else()
    add_custom_target(rawlab_test_binaries)
endif()
