set(SONY2FUJI_ENABLE_X3F_DEFAULT OFF)
if(APPLE AND NOT IOS)
    set(SONY2FUJI_ENABLE_X3F_DEFAULT ON)
endif()
option(SONY2FUJI_ENABLE_X3F "Build the pinned normal X3F renderer" ${SONY2FUJI_ENABLE_X3F_DEFAULT})
if(SONY2FUJI_ENABLE_X3F)
    find_program(RAWLAB_CARGO cargo HINTS "$ENV{HOME}/.cargo/bin" REQUIRED)
    find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
    set(RAWLAB_X3F_RUST_TARGET "" CACHE STRING "Explicit Rust target for cross-compiled X3F rendering")
    if(NOT RAWLAB_X3F_RUST_TARGET)
        if(CMAKE_CROSSCOMPILING OR IOS OR ANDROID)
            message(FATAL_ERROR "Cross-compiling X3F requires RAWLAB_X3F_RUST_TARGET and the corresponding Rust target/linker")
        endif()
        if(APPLE)
            if(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
                set(RAWLAB_X3F_RUST_TARGET x86_64-apple-darwin)
            elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64" OR
                   (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64"))
                set(RAWLAB_X3F_RUST_TARGET aarch64-apple-darwin)
            else()
                message(FATAL_ERROR "Build X3F for one explicit Mac architecture at a time")
            endif()
        else()
            execute_process(COMMAND "${RAWLAB_CARGO}" -vV OUTPUT_VARIABLE cargo_version RESULT_VARIABLE cargo_result)
            if(NOT cargo_result EQUAL 0)
                message(FATAL_ERROR "Cannot determine the Rust host target")
            endif()
            string(REGEX MATCH "host: ([^\n\r]+)" ignored "${cargo_version}")
            set(RAWLAB_X3F_RUST_TARGET "${CMAKE_MATCH_1}")
        endif()
    endif()
    set(x3f_source "${CMAKE_CURRENT_SOURCE_DIR}/x3f-bridge")
    set(x3f_target "${CMAKE_CURRENT_BINARY_DIR}/x3f-rust")
    set(x3f_archive "${x3f_target}/${RAWLAB_X3F_RUST_TARGET}/release/librawlab_x3f.a")
    if(WIN32)
        set(x3f_archive "${x3f_target}/${RAWLAB_X3F_RUST_TARGET}/release/rawlab_x3f.lib")
    endif()
    file(GLOB_RECURSE x3f_sources CONFIGURE_DEPENDS "${x3f_source}/src/*.rs" "${x3f_source}/profiles/*.json"
        "${x3f_source}/licenses/*" "${x3f_source}/vendor/x3f-sys/src/*.rs"
        "${x3f_source}/vendor/x3f-sys/csrc/*")
    list(APPEND x3f_sources "${x3f_source}/vendor/x3f-sys/Cargo.toml"
        "${x3f_source}/vendor/x3f-sys/build.rs" "${x3f_source}/vendor/x3f-sys/wrapper.h"
        "${x3f_source}/vendor/x3f-sys/LICENSE")
    set(x3f_notices "${CMAKE_CURRENT_BINARY_DIR}/x3f-licenses.txt")
    option(RAWLAB_COLLECT_X3F_LICENSES "Collect X3F Rust dependency and runtime notices" ON)
    set(x3f_environment "CARGO_TARGET_DIR=${x3f_target}")
    # 通过 --remap-path-prefix 去除编译机和 Cargo 缓存的绝对路径，不改变 panic 行号与诊断信息
    get_filename_component(_x3f_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    set(_x3f_cargo_home "$ENV{CARGO_HOME}")
    if(NOT _x3f_cargo_home)
        if(WIN32 AND DEFINED ENV{USERPROFILE})
            set(_x3f_cargo_home "$ENV{USERPROFILE}/.cargo")
        elseif(DEFINED ENV{HOME})
            set(_x3f_cargo_home "$ENV{HOME}/.cargo")
        endif()
    endif()
    set(_x3f_rustflags_list)
    if(DEFINED ENV{RUSTFLAGS} AND NOT "$ENV{RUSTFLAGS}" STREQUAL "")
        separate_arguments(_x3f_rustflags_list NATIVE_COMMAND "$ENV{RUSTFLAGS}")
    endif()
    file(TO_NATIVE_PATH "${_x3f_repo_root}" _x3f_repo_root_native)
    file(TO_NATIVE_PATH "${x3f_target}" _x3f_target_native)
    set(_x3f_remap_pairs
        "${_x3f_repo_root_native}=/rawlab"
        "${_x3f_target_native}=/rawlab-build/x3f-rust")
    if(_x3f_cargo_home)
        file(TO_NATIVE_PATH "${_x3f_cargo_home}" _x3f_cargo_home_native)
        list(APPEND _x3f_remap_pairs "${_x3f_cargo_home_native}=/cargo")
    endif()
    # 同步映射 Rust 工具链 sysroot 与 RUSTUP_HOME，消除内联标准库源码的编译机路径
    get_filename_component(_x3f_cargo_dir "${RAWLAB_CARGO}" DIRECTORY)
    find_program(_x3f_rustc rustc HINTS "${_x3f_cargo_dir}")
    if(_x3f_rustc)
        execute_process(COMMAND "${_x3f_rustc}" --print sysroot
            OUTPUT_VARIABLE _x3f_rustc_sysroot OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _x3f_rustc_rc ERROR_QUIET)
        if(_x3f_rustc_rc EQUAL 0 AND _x3f_rustc_sysroot)
            file(TO_NATIVE_PATH "${_x3f_rustc_sysroot}" _x3f_rustc_sysroot_native)
            list(APPEND _x3f_remap_pairs "${_x3f_rustc_sysroot_native}=/rustc")
        endif()
    endif()
    if(DEFINED ENV{RUSTUP_HOME} AND NOT "$ENV{RUSTUP_HOME}" STREQUAL "")
        file(TO_NATIVE_PATH "$ENV{RUSTUP_HOME}" _x3f_rustup_home_native)
        list(APPEND _x3f_remap_pairs "${_x3f_rustup_home_native}=/rustup")
    endif()
    foreach(_x3f_pair IN LISTS _x3f_remap_pairs)
        # RUSTFLAGS 以空白分隔，避免含空格路径拆断参数，且不使用 0x1F 控制字符（MSBuild .vcxproj XML 1.0 不允许）
        if(NOT _x3f_pair MATCHES "[ \t]")
            list(APPEND _x3f_rustflags_list "--remap-path-prefix=${_x3f_pair}")
        endif()
    endforeach()
    if(_x3f_rustflags_list)
        string(JOIN " " _x3f_rustflags_str ${_x3f_rustflags_list})
        list(APPEND x3f_environment "RUSTFLAGS=${_x3f_rustflags_str}")
    endif()
    if(IOS)
        list(APPEND x3f_environment "IPHONEOS_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
        # bindgen must use the slice's SDK, including the Intel simulator.
        list(APPEND x3f_environment "BINDGEN_EXTRA_CLANG_ARGS=-isysroot ${CMAKE_OSX_SYSROOT}")
    elseif(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
        list(APPEND x3f_environment "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    elseif(ANDROID)
        get_filename_component(ndk_bin "${CMAKE_C_COMPILER}" DIRECTORY)
        string(REGEX REPLACE "^android-" "" android_api "${ANDROID_PLATFORM}")
        if(NOT android_api MATCHES "^[0-9]+$")
            message(FATAL_ERROR "X3F requires an explicit numeric ANDROID_PLATFORM")
        endif()
        if(ANDROID_ABI STREQUAL "arm64-v8a")
            set(android_clang_target aarch64-linux-android)
        elseif(ANDROID_ABI STREQUAL "x86_64")
            set(android_clang_target x86_64-linux-android)
        else()
            message(FATAL_ERROR "Unsupported X3F Android ABI: ${ANDROID_ABI}")
        endif()
        string(REPLACE "-" "_" rust_environment_target "${RAWLAB_X3F_RUST_TARGET}")
        string(TOUPPER "${rust_environment_target}" rust_environment_target_upper)
        set(android_cc "${ndk_bin}/${android_clang_target}${android_api}-clang")
        list(APPEND x3f_environment
            "CC_${rust_environment_target}=${android_cc}"
            "AR_${rust_environment_target}=${CMAKE_AR}"
            "CARGO_TARGET_${rust_environment_target_upper}_LINKER=${android_cc}"
            "BINDGEN_EXTRA_CLANG_ARGS=--sysroot=${CMAKE_SYSROOT} --target=${android_clang_target}${android_api}")
    endif()
    if(RAWLAB_COLLECT_X3F_LICENSES)
        add_custom_command(OUTPUT "${x3f_archive}" "${x3f_notices}"
            COMMAND "${CMAKE_COMMAND}" -E env ${x3f_environment}
                "${RAWLAB_CARGO}" build --release --locked --manifest-path "${x3f_source}/Cargo.toml"
                --target "${RAWLAB_X3F_RUST_TARGET}"
            COMMAND "${Python3_EXECUTABLE}" "${x3f_source}/collect_licenses.py" --cargo "${RAWLAB_CARGO}"
                --manifest "${x3f_source}/Cargo.toml" --target "${RAWLAB_X3F_RUST_TARGET}" --output "${x3f_notices}"
            DEPENDS ${x3f_sources} "${x3f_source}/Cargo.toml" "${x3f_source}/Cargo.lock" "${x3f_source}/collect_licenses.py"
            WORKING_DIRECTORY "${x3f_source}"
            COMMENT "Building pinned X3F renderer (${RAWLAB_X3F_RUST_TARGET})" VERBATIM)
        add_custom_target(rawlab_x3f_build DEPENDS "${x3f_archive}" "${x3f_notices}")
    else()
        add_custom_command(OUTPUT "${x3f_archive}"
            COMMAND "${CMAKE_COMMAND}" -E env ${x3f_environment}
                "${RAWLAB_CARGO}" build --release --locked --manifest-path "${x3f_source}/Cargo.toml"
                --target "${RAWLAB_X3F_RUST_TARGET}"
            DEPENDS ${x3f_sources} "${x3f_source}/Cargo.toml" "${x3f_source}/Cargo.lock"
            WORKING_DIRECTORY "${x3f_source}"
            COMMENT "Building pinned X3F renderer (${RAWLAB_X3F_RUST_TARGET})" VERBATIM)
        add_custom_target(rawlab_x3f_build DEPENDS "${x3f_archive}")
    endif()
    add_library(rawlab_x3f STATIC IMPORTED GLOBAL)
    set_target_properties(rawlab_x3f PROPERTIES IMPORTED_LOCATION "${x3f_archive}"
        INTERFACE_INCLUDE_DIRECTORIES "${x3f_source}")
    add_dependencies(rawlab_x3f rawlab_x3f_build)
    add_compile_definitions(SONY2FUJI_ENABLE_X3F)
    if(WIN32)
        set_property(TARGET rawlab_x3f APPEND PROPERTY INTERFACE_LINK_LIBRARIES ws2_32 userenv bcrypt ntdll)
    elseif(APPLE)
        set_property(TARGET rawlab_x3f APPEND PROPERTY INTERFACE_LINK_LIBRARIES iconv)
    elseif(ANDROID)
        set_property(TARGET rawlab_x3f APPEND PROPERTY INTERFACE_LINK_LIBRARIES dl log m)
    else()
        set_property(TARGET rawlab_x3f APPEND PROPERTY INTERFACE_LINK_LIBRARIES dl pthread m)
    endif()
endif()
