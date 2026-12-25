#pragma once

#include "LocalMaskTypes.h"

#include <optional>

namespace rawlab {

// 选中图像蒙版时可以直接在画布上涂抹，识别出的蒙版数据不变。笔画存进图层末尾的“添加”和“减去”画笔组件，
// 放在最后才能保证新的一笔总是生效；画笔满了就在后面再接一个。规则与 Shared/RawLabKit/LocalMaskBrushTarget.swift 相同。

// 把一笔加进图层。stroke.erase 表示从选区里去掉；usedPoints 是整叠蒙版在这一笔之前已有的点数。
// 要新建画笔组件时用 newBrushId，画的过程中反复调用也不会换编号。数量超限时返回空，调用方保持原样。
std::optional<LocalMaskLayerState> paintOnImageMask(
    const LocalMaskLayerState& layer, size_t usedPoints, const BrushStrokeParams& stroke, const std::string& newBrushId);

// 图像蒙版已经不能再画时为 true，面板据此说明原因。
bool imageMaskBrushIsFull(const LocalMaskStackState& stack, size_t layerIndex, bool erase);

}  // namespace rawlab
