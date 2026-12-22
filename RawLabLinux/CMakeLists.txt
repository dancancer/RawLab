cmake_minimum_required(VERSION 3.21)
project(RawLabLinux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Ubuntu 24.04 软件源只有 Qt 6.4，build.sh 用 aqtinstall 装官方 Qt 6.8 LTS 后经 CMAKE_PREFIX_PATH 传入。
find_package(Qt6 6.8 REQUIRED COMPONENTS Gui Qml Quick)
qt_standard_project_setup(REQUIRES 6.8)

# 宿主只能走冻结 C ABI：头文件目录只暴露 ffi/，库取自已构建好的 lutools Linux 目录，不在这里重编核心。
set(RAWLAB_LUTOOLS_BUILD_DIR "" CACHE PATH "lutools Linux build directory that holds libsony2fuji.so")
set(RAWLAB_SONY2FUJI_LIBRARY "${RAWLAB_LUTOOLS_BUILD_DIR}/libsony2fuji.so")
if(NOT EXISTS "${RAWLAB_SONY2FUJI_LIBRARY}")
    message(FATAL_ERROR "${RAWLAB_SONY2FUJI_LIBRARY} not found; build lutools first "
                        "(lutools/platform/linux/verify-headless.sh) or set RAWLAB_LUTOOLS_BUILD_DIR")
endif()
add_library(rawlab_sony2fuji SHARED IMPORTED)
set_target_properties(rawlab_sony2fuji PROPERTIES
    IMPORTED_LOCATION "${RAWLAB_SONY2FUJI_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../lutools/include/sony2fuji/ffi"
)

qt_add_executable(rawlab App/main.cpp)
qt_add_qml_module(rawlab
    URI RawLabLinux
    QML_FILES Qml/Main.qml
)
target_include_directories(rawlab PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(rawlab PRIVATE -Wall -Wextra)
target_link_libraries(rawlab PRIVATE Qt6::Gui Qt6::Quick rawlab_sony2fuji)
