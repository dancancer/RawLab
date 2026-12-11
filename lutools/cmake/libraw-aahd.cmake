# AAHD 按固定高度条带流式计算：每条带只保留 48 行滑动窗口，额外内存随并发条带数增长。
configure_file("${CMAKE_CURRENT_LIST_DIR}/../third_party/libraw/rawlab_libraw_parallel.inc"
    "${LIBRAW_SOURCE_DIR}/src/demosaic/rawlab_libraw_parallel.inc" COPYONLY)
configure_file("${CMAKE_CURRENT_LIST_DIR}/../third_party/libraw/aahd_parallel.inc"
    "${LIBRAW_SOURCE_DIR}/src/demosaic/rawlab_aahd_parallel.inc" COPYONLY)
# 仅供测试的几何开关：让整幅图成为一个条带，作为多条带结果的对照。
replace_libraw(libraw/libraw.h
    "  DllDef const char *libraw_version(void);"
    "  DllDef const char *libraw_version(void);\n  DllDef void rawlab_libraw_set_aahd_core_rows(int rows);")
replace_libraw(src/demosaic/aahd_demosaic.cpp
    "#include \"../../internal/dmp_include.h\"\n"
    "#include \"../../internal/dmp_include.h\"\n#include \"rawlab_libraw_parallel.inc\"\n")
replace_libraw(src/demosaic/aahd_demosaic.cpp
    "void LibRaw::aahd_interpolate()\n{\n  AAHD aahd(*this);"
    [=[#include "rawlab_aahd_parallel.inc"

void LibRaw::aahd_interpolate()
{
  if (rawlab_aahd::interpolate(*this, [this](int iteration, int expected) {
        RUN_CALLBACK(LIBRAW_PROGRESS_INTERPOLATE, iteration, expected);
      }))
    return;
  AAHD aahd(*this);]=])
