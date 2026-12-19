# Keep the released 0.22.2 ABI while backporting narrowly scoped fixes.
if(NOT DEFINED LIBRAW_SOURCE_DIR)
    message(FATAL_ERROR "LIBRAW_SOURCE_DIR is required")
endif()

function(replace_libraw relative before after)
    if("${before}" STREQUAL "")
        message(FATAL_ERROR "Empty LibRaw patch anchor: ${relative}")
    endif()
    set(path "${LIBRAW_SOURCE_DIR}/${relative}")
    file(READ "${path}" source)
    string(REPLACE "\r\n" "\n" source "${source}")
    string(FIND "${source}" "${after}" patched)
    if(NOT patched EQUAL -1)
        return()
    endif()
    string(FIND "${source}" "${before}" original)
    if(original EQUAL -1)
        message(FATAL_ERROR "Unexpected LibRaw source: ${relative}")
    endif()
    string(REPLACE "${before}" "${after}" source "${source}")
    file(WRITE "${path}" "${source}")
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/libraw-sony-arw6.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/libraw-pana8.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/libraw-cameras.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/libraw-vng.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/libraw-aahd.cmake")

# Sony 私有比例裁切标签会覆盖同一 IFD 的完整 DefaultCrop。
# 识别 RAW IFD 后恢复文件声明的有效区，不从机型、比例或存储填充推算。
file(READ "${LIBRAW_SOURCE_DIR}/src/metadata/identify.cpp" sony_crop_source)
if(NOT sony_crop_source MATCHES "RAWLAB_LEGACY_SONY_CROP")
    replace_libraw(src/metadata/identify.cpp
        "  /* Early reject for damaged images again (after dng fields processing) */" [=[
  if (!dng_version && makeIs(LIBRAW_CAMERAMAKER_Sony))
  {
    const int raw_ifd = find_ifd_by_offset(data_offset);
    if (raw_ifd >= 0)
    {
      const auto &levels = tiff_ifd[raw_ifd].dng_levels;
      const unsigned crop_fields = LIBRAW_DNGFM_CROPORIGIN | LIBRAW_DNGFM_CROPSIZE;
      const auto &crop = levels.default_crop;
      if ((levels.parsedfields & crop_fields) == crop_fields && crop[2] && crop[3] &&
          unsigned(crop[0]) + crop[2] <= raw_width &&
          unsigned(crop[1]) + crop[3] <= raw_height)
      {
        auto &active = imgdata.sizes.raw_inset_crops[0];
        active.cleft = crop[0];
        active.ctop = crop[1];
        active.cwidth = crop[2];
        active.cheight = crop[3];
      }
    }
  }

  /* Early reject for damaged images again (after dng fields processing) */
]=])
    # 在 LibRaw 生成或校正 inset crop 之前保留原路径。可更新已打过 #201 补丁的源码。
    replace_libraw(src/metadata/identify.cpp [=[
  if (!dng_version && makeIs(LIBRAW_CAMERAMAKER_Sony))
  {
    const int raw_ifd = find_ifd_by_offset(data_offset);
]=] [=[
  // RAWLAB_LEGACY_SONY_CROP: keep the inset crop used by released edit records.
  if (!dng_version && makeIs(LIBRAW_CAMERAMAKER_Sony) &&
      !(imgdata.rawparams.options & (1u << 31)))
  {
    const int raw_ifd = find_ifd_by_offset(data_offset);
]=])
endif()

# 只替换 Nikon HE 像素解码，保留 LibRaw 的元数据、白平衡与显影流程。
set(nikon_he_source "${CMAKE_CURRENT_LIST_DIR}/../third_party/nikon_he")
file(MAKE_DIRECTORY "${LIBRAW_SOURCE_DIR}/src/decoders/rawlab_nikon_he")
foreach(name codec.h internal.h parser.cpp entropy.cpp dwt.cpp output.cpp libraw_adapter.inc README.md LICENSE.LGPL-2.1)
    configure_file("${nikon_he_source}/${name}"
        "${LIBRAW_SOURCE_DIR}/src/decoders/rawlab_nikon_he/${name}" COPYONLY)
endforeach()
replace_libraw(src/decoders/decoders_libraw_dcrdefs.cpp
    "#include \"../../internal/dcraw_defs.h\""
    "#include \"../../internal/dcraw_defs.h\"\n#include \"rawlab_nikon_he/codec.h\"")
set(nikon_he_placeholder "void LibRaw::nikon_he_load_raw()\n{\n    if(dng_version)\n    \tthrow LIBRAW_EXCEPTION_UNSUPPORTED_FORMAT; // Never reached\n    throw LIBRAW_EXCEPTION_UNSUPPORTED_FORMAT;\n}\n")
replace_libraw(src/decoders/decoders_libraw_dcrdefs.cpp "${nikon_he_placeholder}"
    "#include \"rawlab_nikon_he/libraw_adapter.inc\"\n")
replace_libraw(src/utils/decoder_info.cpp [=[
    d_info->decoder_name = "nikon_he_load_raw()";
    d_info->decoder_flags = LIBRAW_DECODER_UNSUPPORTED_FORMAT;
]=] [=[
    d_info->decoder_name = "nikon_he_load_raw()";
    d_info->decoder_flags = 0;
]=])
foreach(model "Z 6 III" "Z 8" "Z 9" "Z f")
    replace_libraw(src/tables/cameralist.cpp
        "\"Nikon ${model} (HE/HE* formats are not supported yet)\""
        "\"Nikon ${model}\"")
endforeach()

# SDK 的平台和类布局开关必须与调用方一致，不能把 iOS 强制当成 macOS。
replace_libraw(libraw/libraw_datastream.h [=[
#if defined LIBRAW_WIN32_CALLS
#define qWinOS 1
#define qMacOS 0
#elif defined(__APPLE__)
#define qWinOS 0
#define qMacOS 1
#else
/* define OS types for DNG here */
#endif
#define qDNGXMPDocOps 0
#define qDNGUseLibJPEG 1
#define qDNGXMPFiles 0
#define qDNGExperimental 1
#define qDNGThreadSafe 1
]=] [=[
#if !(defined(qMacOS) || defined(qWinOS) || defined(qiPhone) || defined(qAndroid) || defined(qLinux))
#if defined LIBRAW_WIN32_CALLS
#define qWinOS 1
#define qMacOS 0
#elif defined(__APPLE__)
#define qWinOS 0
#define qMacOS 1
#endif
#endif
#ifndef qDNGXMPDocOps
#define qDNGXMPDocOps 0
#endif
#ifndef qDNGUseLibJPEG
#define qDNGUseLibJPEG 1
#endif
#ifndef qDNGXMPFiles
#define qDNGXMPFiles 0
#endif
#ifndef qDNGExperimental
#define qDNGExperimental 1
#endif
#ifndef qDNGThreadSafe
#define qDNGThreadSafe 1
#endif
]=])

# JPEG XL 没有备用解码器，SDK 失败必须中止，不能回落到占位器或使用半解码数据。
file(READ "${LIBRAW_SOURCE_DIR}/src/decoders/unpack.cpp" unpack_source)
string(FIND "${unpack_source}" "if (dng_result == LIBRAW_UNSUFFICIENT_MEMORY)" has_memory_mapping)
if(has_memory_mapping EQUAL -1)
    replace_libraw(src/decoders/unpack.cpp
        "      try_dngsdk();"
        "      const int dng_result = try_dngsdk();\n      if (load_raw == &LibRaw::jxl_dng_load_raw_placeholder && dng_result != LIBRAW_SUCCESS)\n        throw LIBRAW_EXCEPTION_DECODE_RAW;")

    # 兼容已打过旧补丁的源码缓存，并保留 SDK 返回的内存不足类别。
    replace_libraw(src/decoders/unpack.cpp
        "      if (load_raw == &LibRaw::jxl_dng_load_raw_placeholder && dng_result != LIBRAW_SUCCESS)\n        throw LIBRAW_EXCEPTION_DECODE_RAW;"
        "      if (load_raw == &LibRaw::jxl_dng_load_raw_placeholder && dng_result != LIBRAW_SUCCESS)\n      {\n        if (dng_result == LIBRAW_UNSUFFICIENT_MEMORY)\n          throw LIBRAW_EXCEPTION_ALLOC;\n        throw LIBRAW_EXCEPTION_DECODE_RAW;\n      }")
endif()

# Stage2 的像素已经去掉 ActiveArea 外边缘；DefaultCrop 也要换成新图像坐标。
replace_libraw(src/integration/dngsdk_glue.cpp
    "\t\t\tS.raw_width = S.width = stage2->Bounds().W();"
    "\t\t\tif (stageBits & 2)\n\t\t\t{\n\t\t\t\tfor (auto &crop : S.raw_inset_crops)\n\t\t\t\t{\n\t\t\t\t\tif (crop.cleft == 0xffff || crop.ctop == 0xffff)\n\t\t\t\t\t\tcontinue;\n\t\t\t\t\tif (crop.cleft < S.left_margin || crop.ctop < S.top_margin)\n\t\t\t\t\t\tcrop.cleft = crop.ctop = 0xffff;\n\t\t\t\t\telse\n\t\t\t\t\t{\n\t\t\t\t\t\tcrop.cleft -= S.left_margin;\n\t\t\t\t\t\tcrop.ctop -= S.top_margin;\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t}\n\t\t\tS.raw_width = S.width = stage2->Bounds().W();")
replace_libraw(src/integration/dngsdk_glue.cpp
    "#include \"dng_host.h\""
    "#include \"dng_host.h\"\n#include \"dng_exceptions.h\"\n#include <new>")
replace_libraw(src/integration/dngsdk_glue.cpp [=[
  catch (...)
  {
    imgdata.process_warnings |= LIBRAW_WARN_DNG_NOT_PROCESSED;
    return LIBRAW_UNSPECIFIED_ERROR;
  }
]=] [=[
  catch (const dng_exception &error)
  {
    imgdata.process_warnings |= LIBRAW_WARN_DNG_NOT_PROCESSED;
    return error.ErrorCode() == dng_error_memory ? LIBRAW_UNSUFFICIENT_MEMORY
                                               : LIBRAW_UNSPECIFIED_ERROR;
  }
  catch (const std::bad_alloc &)
  {
    imgdata.process_warnings |= LIBRAW_WARN_DNG_NOT_PROCESSED;
    return LIBRAW_UNSUFFICIENT_MEMORY;
  }
  catch (...)
  {
    imgdata.process_warnings |= LIBRAW_WARN_DNG_NOT_PROCESSED;
    return LIBRAW_UNSPECIFIED_ERROR;
  }
]=])

configure_file("${CMAKE_CURRENT_LIST_DIR}/../third_party/rawspeed-camera-calibration.inc"
    "${LIBRAW_SOURCE_DIR}/src/tables/rawlab_camera_calibration.inc" COPYONLY)
replace_libraw(src/tables/colordata.cpp
    "  } table[] = {"
    "  } table[] = {\n#include \"rawlab_camera_calibration.inc\"")

# These new Nikon model strings must reach the existing JPEG-XS marker check,
# not the legacy lossless decoder; HE/HE* decoding has its own validated path.
replace_libraw(src/metadata/tiff.cpp
    "|| !strcmp(model, \"NIKON Z6_3\")) &&"
    "|| !strcmp(model, \"NIKON Z6_3\") || !strcmp(model, \"NIKON Z5_2\") || !strcmp(model, \"NIKON Z50_2\")) &&")

# PowerShot V1 subversion 65 and R6 III subversion 66 use the existing v12 offsets.
# Layout and Adobe-derived matrix: https://github.com/LibRaw/LibRaw/issues/821
# This is a sample-verified local fix, not a claim of upstream camera support.
# 兼容已缓存的 R6 III 补丁；V1 与 R6 III 共享 V12 布局。
file(READ "${LIBRAW_SOURCE_DIR}/src/metadata/canon.cpp" canon_source)
string(FIND "${canon_source}" "if (len == 3778 && imCanon.ColorDataSubVer == 66)" old_canon_layout)
if(NOT old_canon_layout EQUAL -1)
    replace_libraw(src/metadata/canon.cpp
        "if (len == 3778 && imCanon.ColorDataSubVer == 66)"
        "if (len == 3778 && (imCanon.ColorDataSubVer == 65 || imCanon.ColorDataSubVer == 66))")
endif()
replace_libraw(src/metadata/canon.cpp [=[
      imCanon.ColorDataVer = 11;
      AsShot_Auto_MeasuredWB(0x0069);
]=] [=[
      imCanon.ColorDataVer = 11;
      AsShot_Auto_MeasuredWB(0x0069);
      if (len == 3778 && (imCanon.ColorDataSubVer == 65 || imCanon.ColorDataSubVer == 66))
      {
        imCanon.ColorDataVer = 12;
        fseek(ifp, save1 + ((0x006d+0x0001) << 1), SEEK_SET);
        Canon_WBpresets(2, 12);
        fseek(ifp, save1 + ((0x0069+0x00d7) << 1), SEEK_SET);
        Canon_WBCTpresets(0);
        offsetChannelBlackLevel2 = save1 + ((0x0069+0x0116) << 1);
        offsetChannelBlackLevel  = save1 + ((0x0069+0x0227) << 1);
        offsetWhiteLevels        = save1 + ((0x0069+0x022b) << 1);
        break;
      }
]=])
replace_libraw(src/tables/colordata.cpp
    "#include \"rawlab_camera_calibration.inc\""
    "#include \"rawlab_camera_calibration.inc\"\n    { LIBRAW_CAMERAMAKER_Canon, \"EOS R6 Mark III\", 0, 0,\n      { 8309,-1786,-1095,-4851,12736,2353,-956,1911,5534 } },")

# Upstream bcb267e0d53808a7db857c79a21a4f6d7f2388a8: X2D II uses the same crop.
replace_libraw(src/metadata/identify.cpp
    "else if ((imHassy.SensorCode == 20) && imHassy.uncropped)"
    "else if ((imHassy.SensorCode == 20 || imHassy.SensorCode == 22) && imHassy.uncropped)")
replace_libraw(src/tables/cameralist.cpp
    "\"Hasselblad X2D 100C\","
    "\"Hasselblad X2D 100C\",\n    \"Hasselblad X2D II 100C\",")

# Export host parallel hook and concurrency cap for CpuExecutor unification + mobile fallbacks.
replace_libraw(libraw/libraw.h
    "  DllDef int libraw_versionNumber(void);"
    "  DllDef int libraw_versionNumber(void);\n  DllDef void rawlab_libraw_set_parallel_for(void (*callback)(void *context, int count, void (*task)(void *context, int index)));\n  DllDef void rawlab_libraw_set_max_threads(int max_threads);")
replace_libraw(src/libraw_c_api.cpp
    "#include \"libraw/libraw.h\"\n\n#ifdef __cplusplus"
    "#include \"libraw/libraw.h\"\n#define RAWLAB_LIBRAW_PARALLEL_IMPL\n#include \"demosaic/rawlab_libraw_parallel.inc\"\n\n#ifdef __cplusplus")

# X-Trans tiles read overlapping halos but write their results into image.
# Snapshot all source reads so adjacent workers cannot consume developed pixels,
# and dispatch via rawlab_libraw_parallel_for_each for both OpenMP and OPENMP=OFF builds.
set(xtrans src/demosaic/xtrans_demosaic.cpp)
file(READ "${LIBRAW_SOURCE_DIR}/${xtrans}" xtrans_src)
string(FIND "${xtrans_src}" "rawlab_libraw_parallel.inc" xtrans_has_inc)
if(xtrans_has_inc EQUAL -1)
    string(FIND "${xtrans_src}" "#include <memory>" xtrans_has_mem)
    if(NOT xtrans_has_mem EQUAL -1)
        replace_libraw(${xtrans}
            "#include \"../../internal/dcraw_defs.h\"\n#include <memory>"
            "#include \"../../internal/dcraw_defs.h\"\n#include <memory>\n#include <mutex>\n#include <vector>\n#include \"rawlab_libraw_parallel.inc\"")
    else()
        replace_libraw(${xtrans}
            "#include \"../../internal/dcraw_defs.h\""
            "#include \"../../internal/dcraw_defs.h\"\n#include <memory>\n#include <mutex>\n#include <vector>\n#include \"rawlab_libraw_parallel.inc\"")
    endif()
endif()
string(FIND "${xtrans_src}" "rawlab_libraw_parallel_for_each" xtrans_has_parallel)
if(xtrans_has_parallel EQUAL -1)
    string(FIND "${xtrans_src}" "firstprivate(buffers, allhex, passes, sgrow, sgcol, ndir, source_pixels)" xtrans_has_old_patch)
    if(NOT xtrans_has_old_patch EQUAL -1)
        replace_libraw(${xtrans} [=[
#if defined(LIBRAW_USE_OPENMP)
  int buffer_count = omp_get_max_threads();
#else
  int buffer_count = 1;
#endif

  using SourcePixel = ushort[4];
  const size_t source_count = size_t(width) * height;
  std::unique_ptr<SourcePixel[]> source(new SourcePixel[source_count]);
  memcpy(source.get(), image, source_count * sizeof(SourcePixel));
  const SourcePixel* source_pixels = source.get();

  size_t buffer_size = LIBRAW_AHD_TILE * LIBRAW_AHD_TILE * (ndir * 11 + 6);
  char** buffers = malloc_omp_buffers(buffer_count, buffer_size);

#if defined(LIBRAW_USE_OPENMP)
# pragma omp parallel for schedule(dynamic) default(none) firstprivate(buffers, allhex, passes, sgrow, sgcol, ndir, source_pixels) shared(dir) 
#endif
    for (int top = 3; top < height - 19; top += LIBRAW_AHD_TILE - 16)
    {
#if defined(LIBRAW_USE_OPENMP)
        char* buffer = buffers[omp_get_thread_num()];
#else
        char* buffer = buffers[0];
#endif
]=] [=[
  using SourcePixel = ushort[4];
  const size_t source_count = size_t(width) * height;
  std::unique_ptr<SourcePixel[]> source(new SourcePixel[source_count]);
  memcpy(source.get(), image, source_count * sizeof(SourcePixel));
  const SourcePixel* source_pixels = source.get();

  size_t buffer_size = LIBRAW_AHD_TILE * LIBRAW_AHD_TILE * (ndir * 11 + 6);
  struct XtransBufferPool {
      std::mutex mutex;
      std::vector<char*> free_buffers;
      size_t size;
      explicit XtransBufferPool(size_t s) : size(s) {}
      ~XtransBufferPool() { for (char* p : free_buffers) ::free(p); }
      char* acquire() {
          std::lock_guard<std::mutex> lock(mutex);
          if (!free_buffers.empty()) { char* p = free_buffers.back(); free_buffers.pop_back(); return p; }
          return static_cast<char*>(::malloc(size));
      }
      void release(char* p) {
          std::lock_guard<std::mutex> lock(mutex);
          free_buffers.push_back(p);
      }
  } pool(buffer_size);

  const int top_step = LIBRAW_AHD_TILE - 16;
  const int top_count = (height - 19 > 3) ? ((height - 19 - 3 + top_step - 1) / top_step) : 0;
  rawlab_libraw_parallel_for_each(top_count, [&](int top_idx) {
      const int top = 3 + top_idx * top_step;
      {
          char* buffer = pool.acquire();
          if (!buffer) throw LIBRAW_EXCEPTION_ALLOC;
          struct BufferGuard {
              XtransBufferPool& p; char* b;
              ~BufferGuard() { p.release(b); }
          } guard{pool, buffer};
]=])
    else()
        replace_libraw(${xtrans} [=[
#if defined(LIBRAW_USE_OPENMP)
  int buffer_count = omp_get_max_threads();
#else
  int buffer_count = 1;
#endif

  size_t buffer_size = LIBRAW_AHD_TILE * LIBRAW_AHD_TILE * (ndir * 11 + 6);
  char** buffers = malloc_omp_buffers(buffer_count, buffer_size);

#if defined(LIBRAW_USE_OPENMP)
# pragma omp parallel for schedule(dynamic) default(none) firstprivate(buffers, allhex, passes, sgrow, sgcol, ndir) shared(dir) 
#endif
    for (int top = 3; top < height - 19; top += LIBRAW_AHD_TILE - 16)
    {
#if defined(LIBRAW_USE_OPENMP)
        char* buffer = buffers[omp_get_thread_num()];
#else
        char* buffer = buffers[0];
#endif
]=] [=[
  using SourcePixel = ushort[4];
  const size_t source_count = size_t(width) * height;
  std::unique_ptr<SourcePixel[]> source(new SourcePixel[source_count]);
  memcpy(source.get(), image, source_count * sizeof(SourcePixel));
  const SourcePixel* source_pixels = source.get();

  size_t buffer_size = LIBRAW_AHD_TILE * LIBRAW_AHD_TILE * (ndir * 11 + 6);
  struct XtransBufferPool {
      std::mutex mutex;
      std::vector<char*> free_buffers;
      size_t size;
      explicit XtransBufferPool(size_t s) : size(s) {}
      ~XtransBufferPool() { for (char* p : free_buffers) ::free(p); }
      char* acquire() {
          std::lock_guard<std::mutex> lock(mutex);
          if (!free_buffers.empty()) { char* p = free_buffers.back(); free_buffers.pop_back(); return p; }
          return static_cast<char*>(::malloc(size));
      }
      void release(char* p) {
          std::lock_guard<std::mutex> lock(mutex);
          free_buffers.push_back(p);
      }
  } pool(buffer_size);

  const int top_step = LIBRAW_AHD_TILE - 16;
  const int top_count = (height - 19 > 3) ? ((height - 19 - 3 + top_step - 1) / top_step) : 0;
  rawlab_libraw_parallel_for_each(top_count, [&](int top_idx) {
      const int top = 3 + top_idx * top_step;
      {
          char* buffer = pool.acquire();
          if (!buffer) throw LIBRAW_EXCEPTION_ALLOC;
          struct BufferGuard {
              XtransBufferPool& p; char* b;
              ~BufferGuard() { p.release(b); }
          } guard{pool, buffer};
]=])
    endif()
    replace_libraw(${xtrans} [=[
        }
    }
  
#ifdef LIBRAW_USE_OPENMP
#pragma omp barrier
#endif

    free_omp_buffers(buffers, buffer_count);
]=] [=[
        }
      }
  });
]=])
endif()
replace_libraw(${xtrans}
    "memcpy(rgb[0][row - top][col - left], image[row * width + col], 6);"
    "memcpy(rgb[0][row - top][col - left], source_pixels[row * width + col], 6);")
replace_libraw(${xtrans}
    "ushort (*pix)[4] = image + row * width + col;"
    "const ushort (*pix)[4] = source_pixels + row * width + col;")
replace_libraw(${xtrans}
    "ushort(*pix)[4] = image + row * width + col;"
    "const ushort(*pix)[4] = source_pixels + row * width + col;")

# AHD demosaic: snapshot immutable source_pixels to avoid 2-px halo read-after-write race,
# initialize tls->ahd_data via cielab(0, 0) before parallel section, and dispatch via shared pool.
set(ahd src/demosaic/ahd_demosaic.cpp)
replace_libraw(${ahd}
    "#include \"../../internal/dcraw_defs.h\""
    "#include \"../../internal/dcraw_defs.h\"\n#include <atomic>\n#include <cstring>\n#include <memory>\n#include <mutex>\n#include <vector>\n#include \"rawlab_libraw_parallel.inc\"")
replace_libraw(${ahd} [=[
void LibRaw::ahd_interpolate()
{
    int terminate_flag = 0;
    cielab(0, 0);
    border_interpolate(5);

#ifdef LIBRAW_USE_OPENMP
    int buffer_count = omp_get_max_threads();
#else
    int buffer_count = 1;
#endif

    size_t buffer_size = 26 * LIBRAW_AHD_TILE * LIBRAW_AHD_TILE; /* 1664 kB */
    char** buffers = malloc_omp_buffers(buffer_count, buffer_size);

#ifdef LIBRAW_USE_OPENMP
#pragma omp parallel for schedule(dynamic) default(none) shared(terminate_flag) firstprivate(buffers)
#endif
    for (int top = 2; top < height - 5; top += LIBRAW_AHD_TILE - 6)
    {
#ifdef LIBRAW_USE_OPENMP
        if (0 == omp_get_thread_num())
#endif
            if (callbacks.progress_cb)
            {
                int rr = (*callbacks.progress_cb)(callbacks.progresscb_data,
                    LIBRAW_PROGRESS_INTERPOLATE,
                    top - 2, height - 7);
                if (rr)
                    terminate_flag = 1;
            }

#if defined(LIBRAW_USE_OPENMP)
        char* buffer = buffers[omp_get_thread_num()];
#else
        char* buffer = buffers[0];
#endif

        ushort(*rgb)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3];
        short(*lab)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3];
        char(*homo)[LIBRAW_AHD_TILE][2];

        rgb = (ushort(*)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3])buffer;
        lab = (short(*)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3])(
            buffer + 12 * LIBRAW_AHD_TILE * LIBRAW_AHD_TILE);
        homo = (char(*)[LIBRAW_AHD_TILE][2])(buffer + 24 * LIBRAW_AHD_TILE *
            LIBRAW_AHD_TILE);

        for (int left = 2; !terminate_flag && (left < width - 5);
            left += LIBRAW_AHD_TILE - 6)
        {
            ahd_interpolate_green_h_and_v(top, left, rgb);
            ahd_interpolate_r_and_b_and_convert_to_cielab(top, left, rgb, lab);
            ahd_interpolate_build_homogeneity_map(top, left, lab, homo);
            ahd_interpolate_combine_homogeneous_pixels(top, left, rgb, homo);
        }
    }

    free_omp_buffers(buffers, buffer_count);

    if (terminate_flag)
        throw LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK;
}
]=] [=[
void LibRaw::ahd_interpolate()
{
    std::atomic<int> terminate_flag{0};
    cielab(0, 0);
    border_interpolate(5);

    using SourcePixel = ushort[4];
    const size_t source_count = size_t(width) * height;
    std::unique_ptr<SourcePixel[]> source(new SourcePixel[source_count]);
    memcpy(source.get(), image, source_count * sizeof(SourcePixel));
    const SourcePixel* source_pixels = source.get();

    const auto runGreenHAndV = [&](int top, int left, ushort (*out_rgb)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3]) {
        const int rowlimit = MIN(top + LIBRAW_AHD_TILE, height - 2);
        const int collimit = MIN(left + LIBRAW_AHD_TILE, width - 2);
        for (int row = top; row < rowlimit; row++) {
            int col = left + (FC(row, left) & 1);
            for (int c = FC(row, col); col < collimit; col += 2) {
                const ushort (*pix)[4] = source_pixels + row * width + col;
                int val = ((pix[-1][1] + pix[0][c] + pix[1][1]) * 2 - pix[-2][c] - pix[2][c]) >> 2;
                out_rgb[0][row - top][col - left][1] = ULIM(val, pix[-1][1], pix[1][1]);
                val = ((pix[-width][1] + pix[0][c] + pix[width][1]) * 2 -
                       pix[-2 * width][c] - pix[2 * width][c]) >> 2;
                out_rgb[1][row - top][col - left][1] = ULIM(val, pix[-width][1], pix[width][1]);
            }
        }
    };

    const auto runRAndBAndLab = [&](int top, int left, ushort (*inout_rgb)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3],
                                    short (*out_lab)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3]) {
        const unsigned num_pix_per_row = 4 * width;
        const unsigned rowlimit = MIN(top + LIBRAW_AHD_TILE - 1, height - 3);
        const unsigned collimit = MIN(left + LIBRAW_AHD_TILE - 1, width - 3);
        for (int direction = 0; direction < 2; direction++) {
            ushort (*dir_rgb)[LIBRAW_AHD_TILE][3] = inout_rgb[direction];
            short (*dir_lab)[LIBRAW_AHD_TILE][3] = out_lab[direction];
            for (unsigned row = top + 1; row < rowlimit; row++) {
                const ushort (*pix)[4] = source_pixels + row * width + left;
                ushort (*rix)[3] = &dir_rgb[row - top][0];
                short (*lix)[3] = &dir_lab[row - top][0];
                for (unsigned col = left + 1; col < collimit; col++) {
                    pix++;
                    const ushort* pix_above = &pix[0][0] - num_pix_per_row;
                    const ushort* pix_below = &pix[0][0] + num_pix_per_row;
                    rix++;
                    lix++;
                    int c = 2 - FC(row, col);
                    int val;
                    if (c == 1) {
                        c = FC(row + 1, col);
                        const int t1 = 2 - c;
                        val = pix[0][1] + ((pix[-1][t1] + pix[1][t1] - rix[-1][1] - rix[1][1]) >> 1);
                        rix[0][t1] = CLIP(val);
                        val = pix[0][1] + ((pix_above[c] + pix_below[c] -
                                            rix[-LIBRAW_AHD_TILE][1] - rix[LIBRAW_AHD_TILE][1]) >> 1);
                    } else {
                        const int t1 = -4 + c;
                        const int t2 = 4 + c;
                        val = rix[0][1] +
                              ((pix_above[t1] + pix_above[t2] + pix_below[t1] + pix_below[t2] -
                                rix[-LIBRAW_AHD_TILE - 1][1] - rix[-LIBRAW_AHD_TILE + 1][1] -
                                rix[+LIBRAW_AHD_TILE - 1][1] - rix[+LIBRAW_AHD_TILE + 1][1] + 1) >> 2);
                    }
                    rix[0][c] = CLIP(val);
                    c = FC(row, col);
                    rix[0][c] = pix[0][c];
                    cielab(rix[0], lix[0]);
                }
            }
        }
    };

    const size_t buffer_size = 26 * LIBRAW_AHD_TILE * LIBRAW_AHD_TILE; /* 1664 kB */
    struct AhdBufferPool {
        std::mutex mutex;
        std::vector<char*> free_buffers;
        size_t size;
        explicit AhdBufferPool(size_t s) : size(s) {}
        ~AhdBufferPool() { for (char* p : free_buffers) ::free(p); }
        char* acquire() {
            std::lock_guard<std::mutex> lock(mutex);
            if (!free_buffers.empty()) { char* p = free_buffers.back(); free_buffers.pop_back(); return p; }
            return static_cast<char*>(::malloc(size));
        }
        void release(char* p) {
            std::lock_guard<std::mutex> lock(mutex);
            free_buffers.push_back(p);
        }
    } pool(buffer_size);
    std::mutex progress_mutex;

    const int top_step = LIBRAW_AHD_TILE - 6;
    const int top_count = (height - 5 > 2) ? ((height - 5 - 2 + top_step - 1) / top_step) : 0;
    rawlab_libraw_parallel_for_each(top_count, [&](int top_idx) {
        if (terminate_flag.load(std::memory_order_relaxed)) return;
        const int top = 2 + top_idx * top_step;
        if (callbacks.progress_cb) {
            std::unique_lock<std::mutex> plock(progress_mutex, std::try_to_lock);
            if (plock.owns_lock()) {
                int rr = (*callbacks.progress_cb)(callbacks.progresscb_data,
                    LIBRAW_PROGRESS_INTERPOLATE, top - 2, height - 7);
                if (rr) terminate_flag.store(1, std::memory_order_relaxed);
            }
        }
        char* buffer = pool.acquire();
        if (!buffer) throw LIBRAW_EXCEPTION_ALLOC;
        struct BufferGuard {
            AhdBufferPool& p; char* b;
            ~BufferGuard() { p.release(b); }
        } guard{pool, buffer};

        ushort(*rgb)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3] =
            (ushort(*)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3])buffer;
        short(*lab)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3] =
            (short(*)[LIBRAW_AHD_TILE][LIBRAW_AHD_TILE][3])(buffer + 12 * LIBRAW_AHD_TILE * LIBRAW_AHD_TILE);
        char(*homo)[LIBRAW_AHD_TILE][2] =
            (char(*)[LIBRAW_AHD_TILE][2])(buffer + 24 * LIBRAW_AHD_TILE * LIBRAW_AHD_TILE);

        for (int left = 2; !terminate_flag.load(std::memory_order_relaxed) && (left < width - 5);
             left += LIBRAW_AHD_TILE - 6)
        {
            runGreenHAndV(top, left, rgb);
            runRAndBAndLab(top, left, rgb, lab);
            ahd_interpolate_build_homogeneity_map(top, left, lab, homo);
            ahd_interpolate_combine_homogeneous_pixels(top, left, rgb, homo);
        }
    });

    if (terminate_flag.load(std::memory_order_relaxed))
        throw LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK;
}
]=])

# DHT demosaic: parallelize all row-independent loops on OPENMP=OFF as well as OpenMP.
set(dht src/demosaic/dht_demosaic.cpp)
replace_libraw(${dht}
    "#include \"../../internal/dmp_include.h\""
    "#include \"../../internal/dmp_include.h\"\n#include \"rawlab_libraw_parallel.inc\"")
replace_libraw(${dht} [=[
void DHT::hide_hots()
{
  int iwidth = libraw.imgdata.sizes.iwidth;
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided) firstprivate(iwidth)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
]=] [=[
void DHT::hide_hots()
{
  int iwidth = libraw.imgdata.sizes.iwidth;
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
]=])
replace_libraw(${dht} [=[
                (nraw[nr_offset(y - 2, x)][1] + nraw[nr_offset(y + 2, x)][1]) /
                2;
        }
      }
    }
  }
}

void DHT::restore_hots()
]=] [=[
                (nraw[nr_offset(y - 2, x)][1] + nraw[nr_offset(y + 2, x)][1]) /
                2;
        }
      }
    }
  });
}

void DHT::restore_hots()
]=])
replace_libraw(${dht} [=[
void DHT::restore_hots()
{
  int iwidth = libraw.imgdata.sizes.iwidth;
#if defined(LIBRAW_USE_OPENMP)
#ifdef _MSC_VER
#pragma omp parallel for firstprivate(iwidth)
#else
#pragma omp parallel for schedule(guided) firstprivate(iwidth) collapse(2)
#endif
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    for (int j = 0; j < iwidth; ++j)
    {
      int x = j + nr_leftmargin;
      int y = i + nr_topmargin;
      if (ndir[nr_offset(y, x)] & HOT)
      {
        int l = libraw.COLOR(i, j);
        nraw[nr_offset(i + nr_topmargin, j + nr_leftmargin)][l] =
            libraw.imgdata.image[i * iwidth + j][l];
      }
    }
  }
}

void DHT::make_diag_dirs()
{
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    make_diag_dline(i);
  }
//#if defined(LIBRAW_USE_OPENMP)
//#pragma omp parallel for schedule(guided)
//#endif
//	for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i) {
//		refine_diag_dirs(i, i & 1);
//	}
//#if defined(LIBRAW_USE_OPENMP)
//#pragma omp parallel for schedule(guided)
//#endif
//	for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i) {
//		refine_diag_dirs(i, (i & 1) ^ 1);
//	}
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    refine_idiag_dirs(i);
  }
}

void DHT::make_hv_dirs()
{
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    make_hv_dline(i);
  }
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    refine_hv_dirs(i, i & 1);
  }
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    refine_hv_dirs(i, (i & 1) ^ 1);
  }
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    refine_ihv_dirs(i);
  }
}
]=] [=[
void DHT::restore_hots()
{
  int iwidth = libraw.imgdata.sizes.iwidth;
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    for (int j = 0; j < iwidth; ++j)
    {
      int x = j + nr_leftmargin;
      int y = i + nr_topmargin;
      if (ndir[nr_offset(y, x)] & HOT)
      {
        int l = libraw.COLOR(i, j);
        nraw[nr_offset(i + nr_topmargin, j + nr_leftmargin)][l] =
            libraw.imgdata.image[i * iwidth + j][l];
      }
    }
  });
}

void DHT::make_diag_dirs()
{
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    make_diag_dline(i);
  });
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    refine_idiag_dirs(i);
  });
}

void DHT::make_hv_dirs()
{
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    make_hv_dline(i);
  });
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    refine_hv_dirs(i, i & 1);
  });
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    refine_hv_dirs(i, (i & 1) ^ 1);
  });
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    refine_ihv_dirs(i);
  });
}
]=])
replace_libraw(${dht} [=[
void DHT::make_greens()
{
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    make_gline(i);
  }
}
]=] [=[
void DHT::make_greens()
{
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    make_gline(i);
  });
}
]=])
replace_libraw(${dht} [=[
void DHT::illustrate_dirs()
{
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    illustrate_dline(i);
  }
}
]=] [=[
void DHT::illustrate_dirs()
{
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    illustrate_dline(i);
  });
}
]=])
replace_libraw(${dht} [=[
void DHT::make_rb()
{
#if defined(LIBRAW_USE_OPENMP)
#pragma omp barrier
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    make_rbdiag(i);
  }
#if defined(LIBRAW_USE_OPENMP)
#pragma omp barrier
#pragma omp parallel for schedule(guided)
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    make_rbhv(i);
  }
}

/*
 * перенос изображения в выходной массив
 */
void DHT::copy_to_image()
{
  int iwidth = libraw.imgdata.sizes.iwidth;
#if defined(LIBRAW_USE_OPENMP)
#ifdef _MSC_VER
#pragma omp parallel for
#else
#pragma omp parallel for schedule(guided) collapse(2)
#endif
#endif
  for (int i = 0; i < libraw.imgdata.sizes.iheight; ++i)
  {
    for (int j = 0; j < iwidth; ++j)
    {
      libraw.imgdata.image[i * iwidth + j][0] =
          (unsigned short)(nraw[nr_offset(i + nr_topmargin, j + nr_leftmargin)]
                               [0]);
      libraw.imgdata.image[i * iwidth + j][2] =
          (unsigned short)(nraw[nr_offset(i + nr_topmargin, j + nr_leftmargin)]
                               [2]);
      libraw.imgdata.image[i * iwidth + j][1] =
          libraw.imgdata.image[i * iwidth + j][3] =
              (unsigned short)(nraw[nr_offset(i + nr_topmargin,
                                              j + nr_leftmargin)][1]);
    }
  }
}
]=] [=[
void DHT::make_rb()
{
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    make_rbdiag(i);
  });
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    make_rbhv(i);
  });
}

/*
 * перенос изображения в выходной массив
 */
void DHT::copy_to_image()
{
  int iwidth = libraw.imgdata.sizes.iwidth;
  rawlab_libraw_parallel_for_each(libraw.imgdata.sizes.iheight, [&](int i) {
    for (int j = 0; j < iwidth; ++j)
    {
      libraw.imgdata.image[i * iwidth + j][0] =
          (unsigned short)(nraw[nr_offset(i + nr_topmargin, j + nr_leftmargin)]
                               [0]);
      libraw.imgdata.image[i * iwidth + j][2] =
          (unsigned short)(nraw[nr_offset(i + nr_topmargin, j + nr_leftmargin)]
                               [2]);
      libraw.imgdata.image[i * iwidth + j][1] =
          libraw.imgdata.image[i * iwidth + j][3] =
              (unsigned short)(nraw[nr_offset(i + nr_topmargin,
                                              j + nr_leftmargin)][1]);
    }
  });
}
]=])

# DCB demosaic and FBDD denoising: snapshot read buffers where in-place neighbor reads/writes exist
# and parallelize row loops across rawlab_libraw_parallel_for_each.
set(dcb src/demosaic/dcb_demosaic.cpp)
replace_libraw(${dcb}
    "#include \"../../internal/dcraw_defs.h\""
    "#include \"../../internal/dcraw_defs.h\"\n#include <cstring>\n#include <memory>\n#include <vector>\n#include \"rawlab_libraw_parallel.inc\"")
replace_libraw(${dcb} [=[
void LibRaw::dcb_color()
{
  int row, col, c, d, u = width, indx;

  for (row = 1; row < height - 1; row++)
    for (col = 1 + (FC(row, 1) & 1), indx = row * width + col,
        c = 2 - FC(row, col);
         col < u - 1; col += 2, indx += 2)
    {

      image[indx][c] = CLIP((4 * image[indx][1] - image[indx + u + 1][1] -
                             image[indx + u - 1][1] - image[indx - u + 1][1] -
                             image[indx - u - 1][1] + image[indx + u + 1][c] +
                             image[indx + u - 1][c] + image[indx - u + 1][c] +
                             image[indx - u - 1][c]) /
                            4.0);
    }

  for (row = 1; row < height - 1; row++)
    for (col = 1 + (FC(row, 2) & 1), indx = row * width + col,
        c = FC(row, col + 1), d = 2 - c;
         col < width - 1; col += 2, indx += 2)
    {

      image[indx][c] =
          CLIP((2 * image[indx][1] - image[indx + 1][1] - image[indx - 1][1] +
                image[indx + 1][c] + image[indx - 1][c]) /
               2.0);
      image[indx][d] =
          CLIP((2 * image[indx][1] - image[indx + u][1] - image[indx - u][1] +
                image[indx + u][d] + image[indx - u][d]) /
               2.0);
    }
}
]=] [=[
void LibRaw::dcb_color()
{
  const int u = width;
  if (height <= 2 || width <= 2) return;
  rawlab_libraw_parallel_for_each(height - 2, [&](int r_idx) {
    const int row = 1 + r_idx;
    for (int col = 1 + (FC(row, 1) & 1), indx = row * width + col,
         c = 2 - FC(row, col);
         col < u - 1; col += 2, indx += 2)
    {
      image[indx][c] = CLIP((4 * image[indx][1] - image[indx + u + 1][1] -
                             image[indx + u - 1][1] - image[indx - u + 1][1] -
                             image[indx - u - 1][1] + image[indx + u + 1][c] +
                             image[indx + u - 1][c] + image[indx - u + 1][c] +
                             image[indx - u - 1][c]) /
                            4.0);
    }
  });

  rawlab_libraw_parallel_for_each(height - 2, [&](int r_idx) {
    const int row = 1 + r_idx;
    for (int col = 1 + (FC(row, 2) & 1), indx = row * width + col,
         c = FC(row, col + 1), d = 2 - c;
         col < width - 1; col += 2, indx += 2)
    {
      image[indx][c] =
          CLIP((2 * image[indx][1] - image[indx + 1][1] - image[indx - 1][1] +
                image[indx + 1][c] + image[indx - 1][c]) /
               2.0);
      image[indx][d] =
          CLIP((2 * image[indx][1] - image[indx + u][1] - image[indx - u][1] +
                image[indx + u][d] + image[indx - u][d]) /
               2.0);
    }
  });
}
]=])
replace_libraw(${dcb} [=[
void LibRaw::dcb_color_full()
{
  int row, col, c, d, u = width, w = 3 * u, indx, g1, g2;
  float f[4], g[4], (*chroma)[2];

  chroma = (float(*)[2])calloc(width * height, sizeof *chroma);

  for (row = 1; row < height - 1; row++)
    for (col = 1 + (FC(row, 1) & 1), indx = row * width + col, c = FC(row, col),
        d = c / 2;
         col < u - 1; col += 2, indx += 2)
      chroma[indx][d] = float(image[indx][c] - image[indx][1]);

  for (row = 3; row < height - 3; row++)
    for (col = 3 + (FC(row, 1) & 1), indx = row * width + col,
        c = 1 - FC(row, col) / 2, d = 1 - c;
         col < u - 3; col += 2, indx += 2)
    {
      f[0] = 1.0f /
             (float)(1.0 +
                     fabsf(chroma[indx - u - 1][c] - chroma[indx + u + 1][c]) +
                     fabsf(chroma[indx - u - 1][c] - chroma[indx - w - 3][c]) +
                     fabsf(chroma[indx + u + 1][c] - chroma[indx - w - 3][c]));
      f[1] = 1.0f /
             (float)(1.0 +
                     fabsf(chroma[indx - u + 1][c] - chroma[indx + u - 1][c]) +
                     fabsf(chroma[indx - u + 1][c] - chroma[indx - w + 3][c]) +
                     fabsf(chroma[indx + u - 1][c] - chroma[indx - w + 3][c]));
      f[2] = 1.0f /
             (float)(1.0 +
                     fabsf(chroma[indx + u - 1][c] - chroma[indx - u + 1][c]) +
                     fabsf(chroma[indx + u - 1][c] - chroma[indx + w + 3][c]) +
                     fabsf(chroma[indx - u + 1][c] - chroma[indx + w - 3][c]));
      f[3] = 1.0f /
             (float)(1.0 +
                     fabsf(chroma[indx + u + 1][c] - chroma[indx - u - 1][c]) +
                     fabsf(chroma[indx + u + 1][c] - chroma[indx + w - 3][c]) +
                     fabsf(chroma[indx - u - 1][c] - chroma[indx + w + 3][c]));
      g[0] = 1.325f * chroma[indx - u - 1][c] - 0.175f * chroma[indx - w - 3][c] -
             0.075f * chroma[indx - w - 1][c] - 0.075f * chroma[indx - u - 3][c];
      g[1] = 1.325f * chroma[indx - u + 1][c] - 0.175f * chroma[indx - w + 3][c] -
             0.075f * chroma[indx - w + 1][c] - 0.075f * chroma[indx - u + 3][c];
      g[2] = 1.325f * chroma[indx + u - 1][c] - 0.175f * chroma[indx + w - 3][c] -
             0.075f * chroma[indx + w - 1][c] - 0.075f * chroma[indx + u - 3][c];
      g[3] = 1.325f * chroma[indx + u + 1][c] - 0.175f * chroma[indx + w + 3][c] -
             0.075f * chroma[indx + w + 1][c] - 0.075f * chroma[indx + u + 3][c];
      chroma[indx][c] =
          (f[0] * g[0] + f[1] * g[1] + f[2] * g[2] + f[3] * g[3]) /
          (f[0] + f[1] + f[2] + f[3]);
    }
  for (row = 3; row < height - 3; row++)
    for (col = 3 + (FC(row, 2) & 1), indx = row * width + col,
        c = FC(row, col + 1) / 2;
         col < u - 3; col += 2, indx += 2)
      for (d = 0; d <= 1; c = 1 - c, d++)
      {
        f[0] = 1.0f /
               (float)(1.0f + fabsf(chroma[indx - u][c] - chroma[indx + u][c]) +
                       fabsf(chroma[indx - u][c] - chroma[indx - w][c]) +
                       fabsf(chroma[indx + u][c] - chroma[indx - w][c]));
        f[1] = 1.0f /
               (float)(1.0f + fabsf(chroma[indx + 1][c] - chroma[indx - 1][c]) +
                       fabsf(chroma[indx + 1][c] - chroma[indx + 3][c]) +
                       fabsf(chroma[indx - 1][c] - chroma[indx + 3][c]));
        f[2] = 1.0f /
               (float)(1.0 + fabs(chroma[indx - 1][c] - chroma[indx + 1][c]) +
                       fabs(chroma[indx - 1][c] - chroma[indx - 3][c]) +
                       fabs(chroma[indx + 1][c] - chroma[indx - 3][c]));
        f[3] = 1.0f /
               (float)(1.0 + fabs(chroma[indx + u][c] - chroma[indx - u][c]) +
                       fabs(chroma[indx + u][c] - chroma[indx + w][c]) +
                       fabs(chroma[indx - u][c] - chroma[indx + w][c]));

        g[0] = 0.875f * chroma[indx - u][c] + 0.125f * chroma[indx - w][c];
        g[1] = 0.875f * chroma[indx + 1][c] + 0.125f * chroma[indx + 3][c];
        g[2] = 0.875f * chroma[indx - 1][c] + 0.125f * chroma[indx - 3][c];
        g[3] = 0.875f * chroma[indx + u][c] + 0.125f * chroma[indx + w][c];

        chroma[indx][c] =
            (f[0] * g[0] + f[1] * g[1] + f[2] * g[2] + f[3] * g[3]) /
            (f[0] + f[1] + f[2] + f[3]);
      }

  for (row = 6; row < height - 6; row++)
    for (col = 6, indx = row * width + col; col < width - 6; col++, indx++)
    {
      image[indx][0] = CLIP(chroma[indx][0] + image[indx][1]);
      image[indx][2] = CLIP(chroma[indx][1] + image[indx][1]);

      g1 = MIN(
          image[indx + 1 + u][0],
          MIN(image[indx + 1 - u][0],
              MIN(image[indx - 1 + u][0],
                  MIN(image[indx - 1 - u][0],
                      MIN(image[indx - 1][0],
                          MIN(image[indx + 1][0],
                              MIN(image[indx - u][0], image[indx + u][0])))))));

      g2 = MAX(
          image[indx + 1 + u][0],
          MAX(image[indx + 1 - u][0],
              MAX(image[indx - 1 + u][0],
                  MAX(image[indx - 1 - u][0],
                      MAX(image[indx - 1][0],
                          MAX(image[indx + 1][0],
                              MAX(image[indx - u][0], image[indx + u][0])))))));

      image[indx][0] = ULIM(image[indx][0], g2, g1);

      g1 = MIN(
          image[indx + 1 + u][2],
          MIN(image[indx + 1 - u][2],
              MIN(image[indx - 1 + u][2],
                  MIN(image[indx - 1 - u][2],
                      MIN(image[indx - 1][2],
                          MIN(image[indx + 1][2],
                              MIN(image[indx - u][2], image[indx + u][2])))))));

      g2 = MAX(
          image[indx + 1 + u][2],
          MAX(image[indx + 1 - u][2],
              MAX(image[indx - 1 + u][2],
                  MAX(image[indx - 1 - u][2],
                      MAX(image[indx - 1][2],
                          MAX(image[indx + 1][2],
                              MAX(image[indx - u][2], image[indx + u][2])))))));

      image[indx][2] = ULIM(image[indx][2], g2, g1);
    }

  free(chroma);
}
]=] [=[
void LibRaw::dcb_color_full()
{
  const int u = width, w = 3 * u;
  float (*chroma)[2] = (float(*)[2])calloc(size_t(width) * height, sizeof *chroma);
  if (!chroma) return;

  if (height > 2 && width > 2) {
    rawlab_libraw_parallel_for_each(height - 2, [&](int r_idx) {
      const int row = 1 + r_idx;
      for (int col = 1 + (FC(row, 1) & 1), indx = row * width + col, c = FC(row, col),
           d = c / 2;
           col < u - 1; col += 2, indx += 2)
        chroma[indx][d] = float(image[indx][c] - image[indx][1]);
    });
  }

  if (height > 6 && width > 6) {
    rawlab_libraw_parallel_for_each(height - 6, [&](int r_idx) {
      const int row = 3 + r_idx;
      float f[4], g[4];
      for (int col = 3 + (FC(row, 1) & 1), indx = row * width + col,
           c = 1 - FC(row, col) / 2;
           col < u - 3; col += 2, indx += 2)
      {
        f[0] = 1.0f /
               (float)(1.0 +
                       fabsf(chroma[indx - u - 1][c] - chroma[indx + u + 1][c]) +
                       fabsf(chroma[indx - u - 1][c] - chroma[indx - w - 3][c]) +
                       fabsf(chroma[indx + u + 1][c] - chroma[indx - w - 3][c]));
        f[1] = 1.0f /
               (float)(1.0 +
                       fabsf(chroma[indx - u + 1][c] - chroma[indx + u - 1][c]) +
                       fabsf(chroma[indx - u + 1][c] - chroma[indx - w + 3][c]) +
                       fabsf(chroma[indx + u - 1][c] - chroma[indx - w + 3][c]));
        f[2] = 1.0f /
               (float)(1.0 +
                       fabsf(chroma[indx + u - 1][c] - chroma[indx - u + 1][c]) +
                       fabsf(chroma[indx + u - 1][c] - chroma[indx + w + 3][c]) +
                       fabsf(chroma[indx - u + 1][c] - chroma[indx + w - 3][c]));
        f[3] = 1.0f /
               (float)(1.0 +
                       fabsf(chroma[indx + u + 1][c] - chroma[indx - u - 1][c]) +
                       fabsf(chroma[indx + u + 1][c] - chroma[indx + w - 3][c]) +
                       fabsf(chroma[indx - u - 1][c] - chroma[indx + w + 3][c]));
        g[0] = 1.325f * chroma[indx - u - 1][c] - 0.175f * chroma[indx - w - 3][c] -
               0.075f * chroma[indx - w - 1][c] - 0.075f * chroma[indx - u - 3][c];
        g[1] = 1.325f * chroma[indx - u + 1][c] - 0.175f * chroma[indx - w + 3][c] -
               0.075f * chroma[indx - w + 1][c] - 0.075f * chroma[indx - u + 3][c];
        g[2] = 1.325f * chroma[indx + u - 1][c] - 0.175f * chroma[indx + w - 3][c] -
               0.075f * chroma[indx + w - 1][c] - 0.075f * chroma[indx + u - 3][c];
        g[3] = 1.325f * chroma[indx + u + 1][c] - 0.175f * chroma[indx + w + 3][c] -
               0.075f * chroma[indx + w + 1][c] - 0.075f * chroma[indx + u + 3][c];
        chroma[indx][c] =
            (f[0] * g[0] + f[1] * g[1] + f[2] * g[2] + f[3] * g[3]) /
            (f[0] + f[1] + f[2] + f[3]);
      }
    });

    rawlab_libraw_parallel_for_each(height - 6, [&](int r_idx) {
      const int row = 3 + r_idx;
      float f[4], g[4];
      for (int col = 3 + (FC(row, 2) & 1), indx = row * width + col,
           c = FC(row, col + 1) / 2;
           col < u - 3; col += 2, indx += 2)
        for (int d = 0; d <= 1; c = 1 - c, d++)
        {
          f[0] = 1.0f /
                 (float)(1.0f + fabsf(chroma[indx - u][c] - chroma[indx + u][c]) +
                         fabsf(chroma[indx - u][c] - chroma[indx - w][c]) +
                         fabsf(chroma[indx + u][c] - chroma[indx - w][c]));
          f[1] = 1.0f /
                 (float)(1.0f + fabsf(chroma[indx + 1][c] - chroma[indx - 1][c]) +
                         fabsf(chroma[indx + 1][c] - chroma[indx + 3][c]) +
                         fabsf(chroma[indx - 1][c] - chroma[indx + 3][c]));
          f[2] = 1.0f /
                 (float)(1.0 + fabs(chroma[indx - 1][c] - chroma[indx + 1][c]) +
                         fabs(chroma[indx - 1][c] - chroma[indx - 3][c]) +
                         fabs(chroma[indx + 1][c] - chroma[indx - 3][c]));
          f[3] = 1.0f /
                 (float)(1.0 + fabs(chroma[indx + u][c] - chroma[indx - u][c]) +
                         fabs(chroma[indx + u][c] - chroma[indx + w][c]) +
                         fabs(chroma[indx - u][c] - chroma[indx + w][c]));

          g[0] = 0.875f * chroma[indx - u][c] + 0.125f * chroma[indx - w][c];
          g[1] = 0.875f * chroma[indx + 1][c] + 0.125f * chroma[indx + 3][c];
          g[2] = 0.875f * chroma[indx - 1][c] + 0.125f * chroma[indx - 3][c];
          g[3] = 0.875f * chroma[indx + u][c] + 0.125f * chroma[indx + w][c];

          chroma[indx][c] =
              (f[0] * g[0] + f[1] * g[1] + f[2] * g[2] + f[3] * g[3]) /
              (f[0] + f[1] + f[2] + f[3]);
        }
    });
  }

  // Preserve exact upstream scanline Pass 4 (ULIM reads un-interpolated row+1 neighbors).
  for (int row = 6; row < height - 6; row++)
    for (int col = 6, indx = row * width + col; col < width - 6; col++, indx++)
    {
      image[indx][0] = CLIP(chroma[indx][0] + image[indx][1]);
      image[indx][2] = CLIP(chroma[indx][1] + image[indx][1]);

      int g1 = MIN(
          image[indx + 1 + u][0],
          MIN(image[indx + 1 - u][0],
              MIN(image[indx - 1 + u][0],
                  MIN(image[indx - 1 - u][0],
                      MIN(image[indx - 1][0],
                          MIN(image[indx + 1][0],
                              MIN(image[indx - u][0], image[indx + u][0])))))));
      int g2 = MAX(
          image[indx + 1 + u][0],
          MAX(image[indx + 1 - u][0],
              MAX(image[indx - 1 + u][0],
                  MAX(image[indx - 1 - u][0],
                      MAX(image[indx - 1][0],
                          MAX(image[indx + 1][0],
                              MAX(image[indx - u][0], image[indx + u][0])))))));
      image[indx][0] = ULIM(image[indx][0], g2, g1);

      g1 = MIN(
          image[indx + 1 + u][2],
          MIN(image[indx + 1 - u][2],
              MIN(image[indx - 1 + u][2],
                  MIN(image[indx - 1 - u][2],
                      MIN(image[indx - 1][2],
                          MIN(image[indx + 1][2],
                              MIN(image[indx - u][2], image[indx + u][2])))))));
      g2 = MAX(
          image[indx + 1 + u][2],
          MAX(image[indx + 1 - u][2],
              MAX(image[indx - 1 + u][2],
                  MAX(image[indx - 1 - u][2],
                      MAX(image[indx - 1][2],
                          MAX(image[indx + 1][2],
                              MAX(image[indx - u][2], image[indx + u][2])))))));
      image[indx][2] = ULIM(image[indx][2], g2, g1);
    }

  free(chroma);
}
]=])
replace_libraw(${dcb} [=[
void LibRaw::rgb_to_lch(double (*image2)[3])
{
  int indx;
  for (indx = 0; indx < height * width; indx++)
  {

    image2[indx][0] = image[indx][0] + image[indx][1] + image[indx][2]; // L
    image2[indx][1] = 1.732050808 * (image[indx][0] - image[indx][1]);  // C
    image2[indx][2] =
        2.0 * image[indx][2] - image[indx][0] - image[indx][1]; // H
  }
}

// converts LCH to RGB colorspace and saves it back to image
void LibRaw::lch_to_rgb(double (*image2)[3])
{
  int indx;
  for (indx = 0; indx < height * width; indx++)
  {

    image[indx][0] = CLIP(image2[indx][0] / 3.0 - image2[indx][2] / 6.0 +
                          image2[indx][1] / 3.464101615);
    image[indx][1] = CLIP(image2[indx][0] / 3.0 - image2[indx][2] / 6.0 -
                          image2[indx][1] / 3.464101615);
    image[indx][2] = CLIP(image2[indx][0] / 3.0 + image2[indx][2] / 3.0);
  }
}

// denoising using interpolated neighbours
void LibRaw::fbdd_correction()
{
  int row, col, c, u = width, indx;

  for (row = 2; row < height - 2; row++)
  {
    for (col = 2, indx = row * width + col; col < width - 2; col++, indx++)
    {

      c = fcol(row, col);

      image[indx][c] =
          ULIM(image[indx][c],
               MAX(image[indx - 1][c],
                   MAX(image[indx + 1][c],
                       MAX(image[indx - u][c], image[indx + u][c]))),
               MIN(image[indx - 1][c],
                   MIN(image[indx + 1][c],
                       MIN(image[indx - u][c], image[indx + u][c]))));
    }
  }
}

// corrects chroma noise
void LibRaw::fbdd_correction2(double (*image2)[3])
{
  int indx, v = 2 * width;
  int col, row;
  double Co, Ho, ratio;

  for (row = 6; row < height - 6; row++)
  {
    for (col = 6; col < width - 6; col++)
    {
      indx = row * width + col;

      if (image2[indx][1] * image2[indx][2] != 0)
      {
        Co = (image2[indx + v][1] + image2[indx - v][1] + image2[indx - 2][1] +
              image2[indx + 2][1] -
              MAX(image2[indx - 2][1],
                  MAX(image2[indx + 2][1],
                      MAX(image2[indx - v][1], image2[indx + v][1]))) -
              MIN(image2[indx - 2][1],
                  MIN(image2[indx + 2][1],
                      MIN(image2[indx - v][1], image2[indx + v][1])))) /
             2.0;
        Ho = (image2[indx + v][2] + image2[indx - v][2] + image2[indx - 2][2] +
              image2[indx + 2][2] -
              MAX(image2[indx - 2][2],
                  MAX(image2[indx + 2][2],
                      MAX(image2[indx - v][2], image2[indx + v][2]))) -
              MIN(image2[indx - 2][2],
                  MIN(image2[indx + 2][2],
                      MIN(image2[indx - v][2], image2[indx + v][2])))) /
             2.0;
        ratio = sqrt((Co * Co + Ho * Ho) / (image2[indx][1] * image2[indx][1] +
                                            image2[indx][2] * image2[indx][2]));

        if (ratio < 0.85)
        {
          image2[indx][0] =
              -(image2[indx][1] + image2[indx][2] - Co - Ho) + image2[indx][0];
          image2[indx][1] = Co;
          image2[indx][2] = Ho;
        }
      }
    }
  }
}

// Cubic Spline Interpolation by Li and Randhawa, modified by Jacek Gozdz and
// Luis Sanz Rodríguez
void LibRaw::fbdd_green()
{
  int row, col, c, u = width, v = 2 * u, w = 3 * u, x = 4 * u, y = 5 * u, indx,
                   min, max;
  float f[4], g[4];

  for (row = 5; row < height - 5; row++)
    for (col = 5 + (FC(row, 1) & 1), indx = row * width + col, c = FC(row, col);
         col < u - 5; col += 2, indx += 2)
    {

      f[0] = 1.0f / (1.0f + abs(image[indx - u][1] - image[indx - w][1]) +
                    abs(image[indx - w][1] - image[indx + y][1]));
      f[1] = 1.0f / (1.0f + abs(image[indx + 1][1] - image[indx + 3][1]) +
                    abs(image[indx + 3][1] - image[indx - 5][1]));
      f[2] = 1.0f / (1.0f + abs(image[indx - 1][1] - image[indx - 3][1]) +
                    abs(image[indx - 3][1] - image[indx + 5][1]));
      f[3] = 1.0f / (1.0f + abs(image[indx + u][1] - image[indx + w][1]) +
                    abs(image[indx + w][1] - image[indx - y][1]));

      g[0] = float(CLIP((23 * image[indx - u][1] + 23 * image[indx - w][1] +
                   2 * image[indx - y][1] +
                   8 * (image[indx - v][c] - image[indx - x][c]) +
                   40 * (image[indx][c] - image[indx - v][c])) /
                  48.0f));
      g[1] = float(CLIP((23 * image[indx + 1][1] + 23 * image[indx + 3][1] +
                   2 * image[indx + 5][1] +
                   8 * (image[indx + 2][c] - image[indx + 4][c]) +
                   40 * (image[indx][c] - image[indx + 2][c])) /
                  48.f));
      g[2] = float(CLIP((23 * image[indx - 1][1] + 23 * image[indx - 3][1] +
                   2 * image[indx - 5][1] +
                   8 * (image[indx - 2][c] - image[indx - 4][c]) +
                   40 * (image[indx][c] - image[indx - 2][c])) /
                  48.0f));
      g[3] = float(CLIP((23 * image[indx + u][1] + 23 * image[indx + w][1] +
                   2 * image[indx + y][1] +
                   8 * (image[indx + v][c] - image[indx + x][c]) +
                   40 * (image[indx][c] - image[indx + v][c])) /
                  48.0f));

      image[indx][1] =
          CLIP((f[0] * g[0] + f[1] * g[1] + f[2] * g[2] + f[3] * g[3]) /
               (f[0] + f[1] + f[2] + f[3]));

      min = MIN(
          image[indx + 1 + u][1],
          MIN(image[indx + 1 - u][1],
              MIN(image[indx - 1 + u][1],
                  MIN(image[indx - 1 - u][1],
                      MIN(image[indx - 1][1],
                          MIN(image[indx + 1][1],
                              MIN(image[indx - u][1], image[indx + u][1])))))));

      max = MAX(
          image[indx + 1 + u][1],
          MAX(image[indx + 1 - u][1],
              MAX(image[indx - 1 + u][1],
                  MAX(image[indx - 1 - u][1],
                      MAX(image[indx - 1][1],
                          MAX(image[indx + 1][1],
                              MAX(image[indx - u][1], image[indx + u][1])))))));

      image[indx][1] = ULIM(image[indx][1], max, min);
    }
}
]=] [=[
void LibRaw::rgb_to_lch(double (*image2)[3])
{
  rawlab_libraw_parallel_for_each(height, [&](int row) {
    const int base = row * width;
    for (int col = 0; col < width; ++col) {
      const int indx = base + col;
      image2[indx][0] = image[indx][0] + image[indx][1] + image[indx][2]; // L
      image2[indx][1] = 1.732050808 * (image[indx][0] - image[indx][1]);  // C
      image2[indx][2] =
          2.0 * image[indx][2] - image[indx][0] - image[indx][1]; // H
    }
  });
}

// converts LCH to RGB colorspace and saves it back to image
void LibRaw::lch_to_rgb(double (*image2)[3])
{
  rawlab_libraw_parallel_for_each(height, [&](int row) {
    const int base = row * width;
    for (int col = 0; col < width; ++col) {
      const int indx = base + col;
      image[indx][0] = CLIP(image2[indx][0] / 3.0 - image2[indx][2] / 6.0 +
                            image2[indx][1] / 3.464101615);
      image[indx][1] = CLIP(image2[indx][0] / 3.0 - image2[indx][2] / 6.0 -
                            image2[indx][1] / 3.464101615);
      image[indx][2] = CLIP(image2[indx][0] / 3.0 + image2[indx][2] / 3.0);
    }
  });
}

// denoising using interpolated neighbours
void LibRaw::fbdd_correction()
{
  if (height <= 4 || width <= 4) return;
  const int u = width;

  rawlab_libraw_parallel_for_each(height - 4, [&](int r_idx) {
    const int row = 2 + r_idx;
    for (int col = 2, indx = row * width + col; col < width - 2; col++, indx++)
    {
      const int c = fcol(row, col);
      image[indx][c] =
          ULIM(image[indx][c],
               MAX(image[indx - 1][c],
                   MAX(image[indx + 1][c],
                       MAX(image[indx - u][c], image[indx + u][c]))),
               MIN(image[indx - 1][c],
                   MIN(image[indx + 1][c],
                       MIN(image[indx - u][c], image[indx + u][c]))));
    }
  });
}

// corrects chroma noise
void LibRaw::fbdd_correction2(double (*image2)[3])
{
  if (height <= 12 || width <= 12) return;
  const int v = 2 * width;
  using LchPixel = double[3];
  const size_t total = size_t(width) * height;
  std::unique_ptr<LchPixel[]> snapshot(new LchPixel[total]);
  memcpy(snapshot.get(), image2, total * sizeof(LchPixel));
  const LchPixel* src = snapshot.get();

  rawlab_libraw_parallel_for_each(height - 12, [&](int r_idx) {
    const int row = 6 + r_idx;
    for (int col = 6; col < width - 6; col++)
    {
      const int indx = row * width + col;
      if (src[indx][1] * src[indx][2] != 0)
      {
        const double Co = (src[indx + v][1] + src[indx - v][1] + src[indx - 2][1] +
              src[indx + 2][1] -
              MAX(src[indx - 2][1],
                  MAX(src[indx + 2][1],
                      MAX(src[indx - v][1], src[indx + v][1]))) -
              MIN(src[indx - 2][1],
                  MIN(src[indx + 2][1],
                      MIN(src[indx - v][1], src[indx + v][1])))) /
             2.0;
        const double Ho = (src[indx + v][2] + src[indx - v][2] + src[indx - 2][2] +
              src[indx + 2][2] -
              MAX(src[indx - 2][2],
                  MAX(src[indx + 2][2],
                      MAX(src[indx - v][2], src[indx + v][2]))) -
              MIN(src[indx - 2][2],
                  MIN(src[indx + 2][2],
                      MIN(src[indx - v][2], src[indx + v][2])))) /
             2.0;
        const double ratio = sqrt((Co * Co + Ho * Ho) / (src[indx][1] * src[indx][1] +
                                                         src[indx][2] * src[indx][2]));
        if (ratio < 0.85)
        {
          image2[indx][0] = -(src[indx][1] + src[indx][2] - Co - Ho) + src[indx][0];
          image2[indx][1] = Co;
          image2[indx][2] = Ho;
        }
      }
    }
  });
}

// Cubic Spline Interpolation by Li and Randhawa, modified by Jacek Gozdz and
// Luis Sanz Rodríguez
void LibRaw::fbdd_green()
{
  if (height <= 10 || width <= 10) return;
  const int u = width, v = 2 * u, w = 3 * u, x = 4 * u, y = 5 * u;
  std::vector<ushort> interp_g(size_t(width) * height);

  rawlab_libraw_parallel_for_each(height - 10, [&](int r_idx) {
    const int row = 5 + r_idx;
    float f[4], g[4];
    for (int col = 5 + (FC(row, 1) & 1), indx = row * width + col, c = FC(row, col);
         col < u - 5; col += 2, indx += 2)
    {
      f[0] = 1.0f / (1.0f + abs(image[indx - u][1] - image[indx - w][1]) +
                    abs(image[indx - w][1] - image[indx + y][1]));
      f[1] = 1.0f / (1.0f + abs(image[indx + 1][1] - image[indx + 3][1]) +
                    abs(image[indx + 3][1] - image[indx - 5][1]));
      f[2] = 1.0f / (1.0f + abs(image[indx - 1][1] - image[indx - 3][1]) +
                    abs(image[indx - 3][1] - image[indx + 5][1]));
      f[3] = 1.0f / (1.0f + abs(image[indx + u][1] - image[indx + w][1]) +
                    abs(image[indx + w][1] - image[indx - y][1]));

      g[0] = float(CLIP((23 * image[indx - u][1] + 23 * image[indx - w][1] +
                   2 * image[indx - y][1] +
                   8 * (image[indx - v][c] - image[indx - x][c]) +
                   40 * (image[indx][c] - image[indx - v][c])) /
                  48.0f));
      g[1] = float(CLIP((23 * image[indx + 1][1] + 23 * image[indx + 3][1] +
                   2 * image[indx + 5][1] +
                   8 * (image[indx + 2][c] - image[indx + 4][c]) +
                   40 * (image[indx][c] - image[indx + 2][c])) /
                  48.f));
      g[2] = float(CLIP((23 * image[indx - 1][1] + 23 * image[indx - 3][1] +
                   2 * image[indx - 5][1] +
                   8 * (image[indx - 2][c] - image[indx - 4][c]) +
                   40 * (image[indx][c] - image[indx - 2][c])) /
                  48.0f));
      g[3] = float(CLIP((23 * image[indx + u][1] + 23 * image[indx + w][1] +
                   2 * image[indx + y][1] +
                   8 * (image[indx + v][c] - image[indx + x][c]) +
                   40 * (image[indx][c] - image[indx + v][c])) /
                  48.0f));

      interp_g[indx] =
          CLIP((f[0] * g[0] + f[1] * g[1] + f[2] * g[2] + f[3] * g[3]) /
               (f[0] + f[1] + f[2] + f[3]));
    }
  });

  // Preserve exact upstream scanline ULIM order (row+1 neighbors retain pre-ULIM zeros).
  for (int row = 5; row < height - 5; row++)
  {
    for (int col = 5 + (FC(row, 1) & 1), indx = row * width + col;
         col < u - 5; col += 2, indx += 2)
    {
      image[indx][1] = interp_g[indx];
      const int min = MIN(
          image[indx + 1 + u][1],
          MIN(image[indx + 1 - u][1],
              MIN(image[indx - 1 + u][1],
                  MIN(image[indx - 1 - u][1],
                      MIN(image[indx - 1][1],
                          MIN(image[indx + 1][1],
                              MIN(image[indx - u][1], image[indx + u][1])))))));
      const int max = MAX(
          image[indx + 1 + u][1],
          MAX(image[indx + 1 - u][1],
              MAX(image[indx - 1 + u][1],
                  MAX(image[indx - 1 - u][1],
                      MAX(image[indx - 1][1],
                          MAX(image[indx + 1][1],
                              MAX(image[indx - u][1], image[indx + u][1])))))));
      image[indx][1] = ULIM(image[indx][1], max, min);
    }
  }
}
]=])

# Postprocessing: parallelize purely pointwise blend_highlights rows across mobile/desktop.
set(postaux src/postprocessing/postprocessing_aux.cpp)
replace_libraw(${postaux}
    "#include \"../../internal/dcraw_defs.h\""
    "#include \"../../internal/dcraw_defs.h\"\n#include \"../demosaic/rawlab_libraw_parallel.inc\"")
replace_libraw(${postaux} [=[
void LibRaw::blend_highlights()
{
  int clip = INT_MAX, row, col, c, i, j;
  static const float trans[2][4][4] = {
      {{1, 1, 1}, {1.7320508f, -1.7320508f, 0}, {-1, -1, 2}},
      {{1, 1, 1, 1}, {1, -1, 1, -1}, {1, 1, -1, -1}, {1, -1, -1, 1}}};
  static const float itrans[2][4][4] = {
      {{1, 0.8660254f, -0.5}, {1, -0.8660254f, -0.5}, {1, 0, 1}},
      {{1, 1, 1, 1}, {1, -1, 1, -1}, {1, 1, -1, -1}, {1, -1, -1, 1}}};
  float cam[2][4], lab[2][4], sum[2], chratio;

  if ((unsigned)(colors - 3) > 1)
    return;
  RUN_CALLBACK(LIBRAW_PROGRESS_HIGHLIGHTS, 0, 2);
  FORCC if (clip > (i = int(65535.f * pre_mul[c]))) clip = i;
  for (row = 0; row < height; row++)
    for (col = 0; col < width; col++)
    {
      FORCC if (image[row * width + col][c] > clip) break;
      if (c == colors)
        continue;
      FORCC
      {
        cam[0][c] = image[row * width + col][c];
        cam[1][c] = MIN(cam[0][c], clip);
      }
      for (i = 0; i < 2; i++)
      {
        FORCC for (lab[i][c] = 0, j = 0; j < colors; j++) lab[i][c] +=
            int(trans[colors - 3][c][j] * cam[i][j]);
        for (sum[i] = 0, c = 1; c < colors; c++)
          sum[i] += SQR(lab[i][c]);
      }
      chratio = sqrt(sum[1] / sum[0]);
      for (c = 1; c < colors; c++)
        lab[0][c] *= chratio;
      FORCC for (cam[0][c] = 0, j = 0; j < colors; j++) cam[0][c] +=
          itrans[colors - 3][c][j] * lab[0][j];
      FORCC image[row * width + col][c] = ushort(cam[0][c] / colors);
    }
  RUN_CALLBACK(LIBRAW_PROGRESS_HIGHLIGHTS, 1, 2);
}
]=] [=[
void LibRaw::blend_highlights()
{
  int clip = INT_MAX, c, i;
  static const float trans[2][4][4] = {
      {{1, 1, 1}, {1.7320508f, -1.7320508f, 0}, {-1, -1, 2}},
      {{1, 1, 1, 1}, {1, -1, 1, -1}, {1, 1, -1, -1}, {1, -1, -1, 1}}};
  static const float itrans[2][4][4] = {
      {{1, 0.8660254f, -0.5}, {1, -0.8660254f, -0.5}, {1, 0, 1}},
      {{1, 1, 1, 1}, {1, -1, 1, -1}, {1, 1, -1, -1}, {1, -1, -1, 1}}};

  if ((unsigned)(colors - 3) > 1)
    return;
  RUN_CALLBACK(LIBRAW_PROGRESS_HIGHLIGHTS, 0, 2);
  FORCC if (clip > (i = int(65535.f * pre_mul[c]))) clip = i;
  rawlab_libraw_parallel_for_each(height, [&](int row) {
    float cam[2][4], lab[2][4], sum[2];
    for (int col = 0; col < width; col++)
    {
      int ch;
      for (ch = 0; ch < colors; ++ch)
        if (image[row * width + col][ch] > clip) break;
      if (ch == colors)
        continue;
      for (ch = 0; ch < colors; ++ch)
      {
        cam[0][ch] = image[row * width + col][ch];
        cam[1][ch] = MIN(cam[0][ch], clip);
      }
      for (int pass = 0; pass < 2; pass++)
      {
        for (ch = 0; ch < colors; ++ch) {
          lab[pass][ch] = 0;
          for (int j = 0; j < colors; j++)
            lab[pass][ch] += int(trans[colors - 3][ch][j] * cam[pass][j]);
        }
        for (sum[pass] = 0, ch = 1; ch < colors; ch++)
          sum[pass] += SQR(lab[pass][ch]);
      }
      const float chratio = sqrt(sum[1] / sum[0]);
      for (ch = 1; ch < colors; ch++)
        lab[0][ch] *= chratio;
      for (ch = 0; ch < colors; ++ch) {
        cam[0][ch] = 0;
        for (int j = 0; j < colors; j++)
          cam[0][ch] += itrans[colors - 3][ch][j] * lab[0][j];
      }
      for (ch = 0; ch < colors; ++ch)
        image[row * width + col][ch] = ushort(cam[0][ch] / colors);
    }
  });
  RUN_CALLBACK(LIBRAW_PROGRESS_HIGHLIGHTS, 1, 2);
}
]=])

# Preprocessing: partition copy_bayer by output row so half-size (IO.shrink != 0)
# X-Trans rows sharing an output pixel execute in exact single-threaded order,
# serialize copy_fuji_uncropped when shrunk, and route both through the shared pool.
set(raw2img src/preprocessing/raw2image.cpp)
replace_libraw(${raw2img}
    "#include \"../../internal/libraw_cxx_defs.h\""
    "#include \"../../internal/libraw_cxx_defs.h\"\n#include <atomic>\n#include \"../demosaic/rawlab_libraw_parallel.inc\"")
replace_libraw(${raw2img} [=[
void LibRaw::copy_fuji_uncropped(unsigned short cblack[4],
                                 unsigned short *dmaxp)
{
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(dynamic) default(none) firstprivate(cblack) shared(dmaxp)
#endif
  for (int row = 0; row < int(S.raw_height) - int(S.top_margin) * 2; row++)
  {
    int col;
    unsigned short ldmax = 0;
    for (col = 0;
         col < IO.fuji_width << int(!libraw_internal_data.unpacker_data.fuji_layout)
         && col + int(S.left_margin) < int(S.raw_width);
         col++)
    {
      unsigned r, c;
      if (libraw_internal_data.unpacker_data.fuji_layout)
      {
        r = IO.fuji_width - 1 - col + (row >> 1);
        c = col + ((row + 1) >> 1);
      }
      else
      {
        r = IO.fuji_width - 1 + row - (col >> 1);
        c = row + ((col + 1) >> 1);
      }
      if (r < S.height && c < S.width)
      {
        unsigned short val =
            imgdata.rawdata.raw_image[(row + S.top_margin) * S.raw_pitch / 2 +
                                      (col + S.left_margin)];
        int cc = FC(r, c);
        if (val > cblack[cc])
        {
          val -= cblack[cc];
          if (val > ldmax)
            ldmax = val;
        }
        else
          val = 0;
        imgdata.image[((r) >> IO.shrink) * S.iwidth + ((c) >> IO.shrink)][cc] =
            val;
      }
    }
#if defined(LIBRAW_USE_OPENMP)
#pragma omp critical(dataupdate)
#endif
    {
      if (*dmaxp < ldmax)
        *dmaxp = ldmax;
    }
  }
}
]=] [=[
void LibRaw::copy_fuji_uncropped(unsigned short cblack[4],
                                 unsigned short *dmaxp)
{
  const int row_count = int(S.raw_height) - int(S.top_margin) * 2;
  if (row_count <= 0)
    return;
  std::atomic<unsigned int> shared_dmax{*dmaxp};
  const auto update_dmax = [&](unsigned short ldmax) {
    unsigned int prev = shared_dmax.load(std::memory_order_relaxed);
    while (ldmax > prev &&
           !shared_dmax.compare_exchange_weak(
               prev, static_cast<unsigned int>(ldmax),
               std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
  };
  const auto process_row = [&](int row) {
    unsigned short ldmax = 0;
    for (int col = 0;
         col < IO.fuji_width << int(!libraw_internal_data.unpacker_data.fuji_layout)
         && col + int(S.left_margin) < int(S.raw_width);
         col++)
    {
      unsigned r, c;
      if (libraw_internal_data.unpacker_data.fuji_layout)
      {
        r = IO.fuji_width - 1 - col + (row >> 1);
        c = col + ((row + 1) >> 1);
      }
      else
      {
        r = IO.fuji_width - 1 + row - (col >> 1);
        c = row + ((col + 1) >> 1);
      }
      if (r < S.height && c < S.width)
      {
        unsigned short val =
            imgdata.rawdata.raw_image[(row + S.top_margin) * S.raw_pitch / 2 +
                                      (col + S.left_margin)];
        int cc = FC(r, c);
        if (val > cblack[cc])
        {
          val -= cblack[cc];
          if (val > ldmax)
            ldmax = val;
        }
        else
          val = 0;
        imgdata.image[size_t((r) >> IO.shrink) * S.iwidth + ((c) >> IO.shrink)][cc] =
            val;
      }
    }
    if (ldmax > 0)
      update_dmax(ldmax);
  };
  if (IO.shrink != 0)
  {
    for (int row = 0; row < row_count; ++row)
      process_row(row);
  }
  else
  {
    rawlab_libraw_parallel_for_each(row_count, [&](int row) { process_row(row); });
  }
  *dmaxp = static_cast<unsigned short>(shared_dmax.load(std::memory_order_relaxed));
}
]=])
replace_libraw(${raw2img} [=[
void LibRaw::copy_bayer(unsigned short cblack[4], unsigned short *dmaxp)
{
  // Both cropped and uncropped
  int maxHeight = MIN(int(S.height),int(S.raw_height)-int(S.top_margin));
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(dynamic) default(none) shared(dmaxp) firstprivate(cblack, maxHeight)
#endif
  for (int row = 0; row < maxHeight ; row++)
  {
    int col;
    unsigned short ldmax = 0;
    for (col = 0; col < S.width && col + S.left_margin < S.raw_width; col++)
    {
      unsigned short val =
          imgdata.rawdata.raw_image[(row + S.top_margin) * S.raw_pitch / 2 +
                                    (col + S.left_margin)];
      int cc = fcol(row, col);
      if (val > cblack[cc])
      {
        val -= cblack[cc];
        if (val > ldmax)
          ldmax = val;
      }
      else
        val = 0;
      imgdata.image[((row) >> IO.shrink) * S.iwidth + ((col) >> IO.shrink)][cc] = val;
    }
#if defined(LIBRAW_USE_OPENMP)
#pragma omp critical(dataupdate)
#endif
    {
      if (*dmaxp < ldmax)
        *dmaxp = ldmax;
    }
  }
}
]=] [=[
void LibRaw::copy_bayer(unsigned short cblack[4], unsigned short *dmaxp)
{
  // Both cropped and uncropped.
  // Partition by output row so half-size (IO.shrink != 0) X-Trans rows that map
  // to the same imgdata.image row execute sequentially with exact single-thread order.
  const int maxHeight = MIN(int(S.height), int(S.raw_height) - int(S.top_margin));
  if (maxHeight <= 0)
    return;
  const int shrink = static_cast<int>(IO.shrink);
  const int row_step = 1 << shrink;
  const int out_rows = (maxHeight + row_step - 1) >> shrink;
  std::atomic<unsigned int> shared_dmax{*dmaxp};
  rawlab_libraw_parallel_for_each(out_rows, [&](int out_row) {
    const int row_start = out_row << shrink;
    const int row_end = MIN(row_start + row_step, maxHeight);
    unsigned short ldmax = 0;
    for (int row = row_start; row < row_end; ++row)
    {
      for (int col = 0; col < S.width && col + S.left_margin < S.raw_width; col++)
      {
        unsigned short val =
            imgdata.rawdata.raw_image[(row + S.top_margin) * S.raw_pitch / 2 +
                                      (col + S.left_margin)];
        int cc = fcol(row, col);
        if (val > cblack[cc])
        {
          val -= cblack[cc];
          if (val > ldmax)
            ldmax = val;
        }
        else
          val = 0;
        imgdata.image[size_t(out_row) * S.iwidth + ((col) >> shrink)][cc] = val;
      }
    }
    if (ldmax > 0)
    {
      unsigned int prev = shared_dmax.load(std::memory_order_relaxed);
      while (ldmax > prev &&
             !shared_dmax.compare_exchange_weak(
                 prev, static_cast<unsigned int>(ldmax),
                 std::memory_order_relaxed, std::memory_order_relaxed))
      {
      }
    }
  });
  *dmaxp = static_cast<unsigned short>(shared_dmax.load(std::memory_order_relaxed));
}
]=])
