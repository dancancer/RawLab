include_guard(GLOBAL)

if(NOT TARGET rawlab_pugixml)
    set(_pugixml_dir "${CMAKE_CURRENT_LIST_DIR}/../third_party/pugixml")

    add_library(rawlab_pugixml OBJECT
        "${_pugixml_dir}/pugixml.cpp"
    )
    target_include_directories(rawlab_pugixml PUBLIC "${_pugixml_dir}")
    target_compile_features(rawlab_pugixml PUBLIC cxx_std_17)
    set_target_properties(rawlab_pugixml PROPERTIES
        POSITION_INDEPENDENT_CODE ON
    )
    if(MSVC)
        target_compile_options(rawlab_pugixml PRIVATE /w)
    else()
        target_compile_options(rawlab_pugixml PRIVATE -w)
    endif()

    configure_file(
        "${_pugixml_dir}/LICENSE.md"
        "${CMAKE_BINARY_DIR}/licenses/pugixml/LICENSE.md"
        COPYONLY
    )
endif()
