# 固定 256 行快照保留 VNG 的两行读邻域，避免并行写回覆盖下一批输入。
configure_file("${CMAKE_CURRENT_LIST_DIR}/../third_party/libraw/rawlab_libraw_parallel.inc"
    "${LIBRAW_SOURCE_DIR}/src/demosaic/rawlab_libraw_parallel.inc" COPYONLY)
configure_file("${CMAKE_CURRENT_LIST_DIR}/../third_party/libraw/vng_parallel.inc"
    "${LIBRAW_SOURCE_DIR}/src/demosaic/rawlab_vng_parallel.inc" COPYONLY)
file(READ "${LIBRAW_SOURCE_DIR}/src/demosaic/misc_demosaic.cpp" misc_demosaic_src)
string(FIND "${misc_demosaic_src}" "rawlab_libraw_parallel.inc" misc_has_parallel)
if(misc_has_parallel EQUAL -1)
    string(FIND "${misc_demosaic_src}" "RAWLAB_VNG_FORCE_STD_THREAD" misc_has_old_vng)
    if(NOT misc_has_old_vng EQUAL -1)
        replace_libraw(src/demosaic/misc_demosaic.cpp
            "#include \"../../internal/dcraw_defs.h\"\n#ifdef LIBRAW_USE_OPENMP\n#include <omp.h>\n#endif"
            "#include \"../../internal/dcraw_defs.h\"\n#ifdef LIBRAW_USE_OPENMP\n#include <omp.h>\n#endif\n#include \"rawlab_libraw_parallel.inc\"")
    else()
        replace_libraw(src/demosaic/misc_demosaic.cpp
            "#include \"../../internal/dcraw_defs.h\""
            "#include <memory>\n#include \"../../internal/dcraw_defs.h\"\n#include \"rawlab_libraw_parallel.inc\"")
    endif()
endif()
replace_libraw(src/demosaic/misc_demosaic.cpp
    "  static const signed char *cp,\n      terms[] ="
    "  const signed char *cp;\n  static const signed char terms[] =")
replace_libraw(src/demosaic/misc_demosaic.cpp
    "  brow[4] = (ushort(*)[4])calloc(width * 3, sizeof **brow);"
    "#include \"rawlab_vng_parallel.inc\"\n  brow[4] = (ushort(*)[4])calloc(width * 3, sizeof **brow);")
