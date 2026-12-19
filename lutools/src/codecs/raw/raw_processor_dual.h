#pragma once

// v4 双去马赛克在 RAWProcessor 里的测试与诊断钩子。只在设置它的线程上生效，生产代码不设置。

#include "codecs/raw/dual_demosaic_weight.h"
#include <cstdint>
#include <functional>
#include <vector>

namespace sony2fuji::detail {

struct DualDemosaicTrace {
    enum class Phase { Vng, Aahd, Blend };
    // 每段插值开始前在解码线程上调用；测试借它在指定阶段触发取消。
    std::function<void(Phase)> beforePhase;
    // 为 true 时记录每次解码的权重与插值结束时的相机通道（内存随图像大小增长，只给小图用）。
    bool keepPixels = false;

    struct Decode {
        int left = 0, top = 0, width = 0, height = 0;  // 解码窗口在整幅有效区域里的位置
        bool fullFrame = true;
        bool paramsOnly = false;  // ROI 解码前的整幅参数预估
        bool estimated = false;   // 本次解码自己估计了噪声参数（否则沿用给定参数）
        bool blended = false;
        dual_demosaic::NoiseParams params;
        std::vector<float> weights;    // AAHD 权重，行优先
        std::vector<uint16_t> camera;  // 插值结束时的前 3 个相机通道，行优先、每像素 3 个
    };
    std::vector<Decode> decodes;
};

// nullptr 关闭。
void setDualDemosaicTrace(DualDemosaicTrace* trace);

} // namespace sony2fuji::detail
