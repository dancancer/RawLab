#pragma once

#include "../CatalogModels.h"

namespace rawlab {

// 畸变校正会移动画面内容，而冻结的蒙版不跟着动，主体边缘可能错开。生成蒙版时的镜头设置记在 source 末尾，
// 跟着蒙版复制、保存和撤销；与现在的不同就提醒重新选择。

// 照片现在的镜头设置。普通图片和普通显影的 X3F 不能校正镜头，算作没有校正。
QString subjectLensMark(const DarkroomState& state);

// 没有记录的蒙版无从判断，不参与；只要有一个蒙版与当前镜头设置相符就不提醒。
bool subjectMasksMisaligned(const LocalMaskStackState& masks, const QString& mark);

// 加上记录后 source 超出长度上限时保持原样：蒙版本身可用，只是以后不再提醒。
std::shared_ptr<const RasterMaskParams> withSubjectLensMark(const RasterMaskParams& raster, const QString& mark);

}  // namespace rawlab
