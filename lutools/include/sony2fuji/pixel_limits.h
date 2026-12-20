#pragma once

#include <cstdint>

namespace sony2fuji {

// 源图、中间缓冲区和 C ABI 入参共用的像素数健全性上限（#933）。它挡的是溢出、
// 解压炸弹和虚报尺寸的缓冲区，不是内存预算：本机放不放得下由各阶段的
// hdr::admitMemory 按当前可用内存判断。到 2 亿像素时一个 RGB float 平面约 2.4 GB，
// 已超过 INT32_MAX，所以由像素数推出的字节数和偏移一律用 size_t/uint64_t 计算。
// Rust 侧 x3f-bridge 的 MAX_SOURCE_PIXELS 是同值副本，必须同步修改；CLI 能力声明的
// max_pixels 直接取自本常量，CLI 只能依赖 sony2fuji/ 公开头文件，所以放在这里。
// 移动端栅格导入另用 kMaxMobileRasterPixels。
inline constexpr uint64_t kMaxSourcePixels = 200'000'000;

// 移动端栅格（显示图）导入的像素上限：iOS 的 display_image 与 Android 的 Bitmap 导入
// 在解码前没有内存准入，超大图在移动端更可能被系统直接杀进程，而不是干净地报内存不足，
// 所以按维护者决定暂时保持 128 MP，随 #933 的 G7 再评估。移动端 HDR 路径有内存准入，
// 仍跟随 kMaxSourcePixels。Android 的 Kotlin/JNI 检查各自写着同一数值，改动时一起改。
inline constexpr uint64_t kMaxMobileRasterPixels = 128'000'000;

// libjpeg-turbo 的 JPEG_MAX_DIMENSION；Ultra HDR 编码器也按同一值编译。
inline constexpr int kMaxJpegSide = 65500;

// TIFF/DNG 与流式 HDR 中间文件使用的 16 位边长上限。
inline constexpr int kMaxTiffSide = 65535;

} // namespace sony2fuji
