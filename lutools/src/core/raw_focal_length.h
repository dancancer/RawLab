#pragma once

#include <libraw/libraw.h>

namespace sony2fuji {

// RAW 交给 Analog 的 35mm 等效焦距。优先用 35mm 等效标签（EXIF，其次厂商私有标签）；
// 没有标签时只在 LibRaw 给出尺寸明确的画幅时返回“物理焦距 × 裁切系数”；
// 其余情况返回 0（Analog ABI 约定 <= 0 表示未知，由引擎按默认焦距处理），不把物理焦距当等效焦距。
float resolveRawFocalLength35mm(const libraw_data_t& data) noexcept;

} // namespace sony2fuji
