#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 栅格蒙版（Edit JSON v28 `raster` 组件，encoding "zlib-r8"）的唯一编解码入口。
// 客户端把 data 当不透明字符串保存，不要自行解码或重新编码。
//
// 返回值为 sony2fuji_status 的数值：
//   0 成功；1 参数无效（空指针、尺寸不在 1..2048、row_bytes < width、out_size 不足）；
//   2 编码结果超过单个 data 的 262144 字符上限，应降低分辨率后重试；
//   4 data 损坏或与尺寸不符；5 内存不足。

// 输入为 R8，逐行，左上原点。成功时 *out_data 是 NUL 结尾的 base64，用 sony2fuji_raster_mask_free 释放；
// 失败时 *out_data 为 NULL。
int32_t sony2fuji_raster_mask_encode(const uint8_t* pixels, uint32_t width, uint32_t height,
                                     size_t row_bytes, char** out_data);

// out 至少 width*height 字节，紧密排列。失败时不写入 out。
int32_t sony2fuji_raster_mask_decode(const char* data, uint32_t width, uint32_t height,
                                     uint8_t* out, size_t out_size);

void sony2fuji_raster_mask_free(char* data);

#ifdef __cplusplus
}
#endif
