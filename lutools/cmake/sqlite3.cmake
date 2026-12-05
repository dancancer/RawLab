include_guard(GLOBAL)

set(_rawlab_sqlite3_dir "${CMAKE_CURRENT_LIST_DIR}/../third_party/sqlite3")

add_library(rawlab_sqlite3 OBJECT "${_rawlab_sqlite3_dir}/sqlite3.c")
set_target_properties(rawlab_sqlite3 PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(rawlab_sqlite3 PUBLIC "${_rawlab_sqlite3_dir}")
target_compile_definitions(rawlab_sqlite3 PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_OMIT_LOAD_EXTENSION=1
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DQS=0
)
if(MSVC)
    target_compile_options(rawlab_sqlite3 PRIVATE /W0 /O2 /utf-8)
    target_compile_definitions(rawlab_sqlite3 PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(rawlab_sqlite3 PRIVATE -w -O3)
endif()
if(UNIX AND NOT APPLE AND NOT ANDROID)
    find_package(Threads REQUIRED)
    target_link_libraries(rawlab_sqlite3 PUBLIC Threads::Threads)
endif()

if(EXISTS "${_rawlab_sqlite3_dir}/NOTICE")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/licenses/sqlite3")
    configure_file("${_rawlab_sqlite3_dir}/NOTICE"
        "${CMAKE_BINARY_DIR}/licenses/sqlite3/NOTICE" COPYONLY)
endif()
