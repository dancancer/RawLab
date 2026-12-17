#pragma once

#include <cstdint>

namespace sony2fuji {

// 源图、中间缓冲区和 C ABI 入参共用的像素数健全性上限（#933）。它挡的是溢出、
// 解压炸弹和虚报尺寸的缓冲区，不是内存预算：本机放不放得下由各阶段的
// hdr::admitMemory 按当前可用内存判断。Rust 侧 x3f-bridge 的 MAX_SOURCE_PIXELS
// 是同值副本，必须同步修改；CLI 能力声明的 max_pixels 直接取自本常量。
// CLI 只能依赖 sony2fuji/ 公开头文件，所以本文件放在公开头文件目录。
// Android 栅格导入（Kotlin/JNI）按维护者决定暂时另有自己的上限，不跟随本常量。
inline constexpr uint64_t kMaxSourcePixels = 128'000'000;

// libjpeg-turbo 的 JPEG_MAX_DIMENSION；Ultra HDR 编码器也按同一值编译。
inline constexpr int kMaxJpegSide = 65500;

// TIFF/DNG 与流式 HDR 中间文件使用的 16 位边长上限。
inline constexpr int kMaxTiffSide = 65535;

} // namespace sony2fuji
