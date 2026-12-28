#pragma once

#include "sony2fuji/auto_adjust.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/processing_version.h"

#include <optional>

namespace sony2fuji {

struct AutoAdjustInput {
    const RGB* pixels = nullptr;
    int width = 0;
    int height = 0;
    ColorSpace space = ColorSpace::sRGB;
    // 显示参考输入（栅格、普通 X3F）按 sRGB 在 1.0 处逐通道裁切；场景参考输入经 neutralDisplay 压向白。
    bool displayReferred = false;
    // 起点已经是相机自己给出的亮度；为真时不再压暗曝光，结果不会比相机直出更暗。
    bool cameraReferenced = false;
    bool sceneGamutCompression = false;
    ProcessingVersion processingVersion = ProcessingVersion::BasicV3;
    bool estimateWhiteBalance = true;
    // 采样值到场景绝对亮度的 log2 偏移；缺少光圈时由调用方按常见光圈估算并标记不精确。
    std::optional<float> sceneLuminanceOffsetEv;
    bool sceneLuminanceExact = false;
    AutoAdjustScene scene = AutoAdjustScene::Auto;
};

struct AutoAdjustEstimate {
    bool whiteBalanceChanged = false;
    // 拍摄时白平衡下、修正后应变为中性的线性 sRGB 颜色（G = 1）。
    RGB neutral{1.0f, 1.0f, 1.0f};
    AutoAdjustReport report;
};

// 画面全黑或没有可用像素时返回 false。结果只取决于输入，与线程数无关。
bool estimateAutoAdjust(const AutoAdjustInput& input, AutoAdjustEstimate& out);

}  // namespace sony2fuji
