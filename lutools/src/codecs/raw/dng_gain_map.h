#pragma once

#include "sony2fuji/lens_correction.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sony2fuji {

// OpcodeList2/3 的原始字节，大端，内容不可信。
struct DngOpcodeBytes {
    const void* data = nullptr;
    size_t size = 0;
};

// 增益图按 DNG ActiveArea 归一化；输出画面是 ActiveArea 里再按 DefaultCrop 裁出的一块。
struct DngGainLayout {
    int activeWidth = 0, activeHeight = 0;
    int left = 0, top = 0, width = 0, height = 0;
    int colors = 3;       // 去马赛克后的通道数，只支持 1 和 3
    bool mosaic = false;  // 列表 2 作用在单通道的马赛克上
    // ActiveArea 内 (行 % 2) * 2 + 列 % 2 对应的通道；不是普通 2x2 Bayer 时为 -1。
    std::array<int, 4> bayer{-1, -1, -1, -1};
};

/**
 * @brief DNG 文件自带的亮度校正（GainMap，opcode 9）
 *
 * 只认 GainMap，其他条目跳过。列表损坏、不支持或等于没有校正时 parse 返回空，
 * 不会只应用一部分。
 */
class DngGainMap {
public:
    static std::shared_ptr<const DngGainMap> parse(
        const DngOpcodeBytes& list2, const DngOpcodeBytes& list3, const DngGainLayout& layout);

    // 输出画面的像素坐标（未旋转、全尺寸）处三个通道的增益；越界取边缘值。
    std::array<float, 3> at(float x, float y) const;
    float maximum() const { return maximum_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    struct Layer {
        int rows = 0, cols = 0;
        double rowScale = 0, rowOffset = 0, colScale = 0, colOffset = 0;
        std::vector<std::array<float, 3>> points;
    };
    std::vector<Layer> layers_;
    int width_ = 0, height_ = 0;
    float maximum_ = 1;
};

/**
 * @brief 去马赛克之后、相机矩阵之前的镜头几何与亮度增益
 *
 * 整图、局部渲染和 AI 修正量都从这里取增益。文件自带亮度校正时由它
 * 代替 lensfun 暗角，lensfun 的畸变和横向色差照常。
 */
class CameraCorrection {
public:
    // wbUsed 是以绿色归一化的白平衡倍数，用来判断像素是否已被 LibRaw 当作过曝处理。
    // mosaicRedTcaApplied / mosaicBlueTcaApplied 分别表示红、蓝通道是否已在 X-Trans 马赛克阶段对齐。
    CameraCorrection(std::shared_ptr<const LensCorrectionDatabase> database, const LensMetadata& metadata,
        const LensCorrectionOptions& options, int width, int height, int channels,
        std::shared_ptr<const DngGainMap> fileGain, const std::array<float, 3>& wbUsed,
        bool mosaicRedTcaApplied = false, bool mosaicBlueTcaApplied = false);

    bool hasGeometry() const { return hasGeometry_; }
    void map(int x, int y, int width, int height, float* coordinates) const;
    const LensCorrectionReport& report() const { return report_; }
    // 逐像素循环在外面先问一次有没有增益。两种增益不会同时出现。
    bool hasGains() const { return fileGain_ != nullptr || lensVignetting_; }
    bool hasFileGains() const { return fileGain_ != nullptr; }

    // lensfun 暗角只看位置，读像素之前就能算好，和取样放在同一个循环里乘才不拖慢普通照片。
    // coordinates 为空表示没有几何校正。
    std::array<float, 3> lensGains(int col, int row, const float* coordinates) const {
        if (!lensVignetting_) return {1, 1, 1};
        const float first = lens_.gainAt(coordinates ? coordinates[0] : float(col), coordinates ? coordinates[1] : float(row));
        if (!lensTca_) return {first, first, first};
        return {first, lens_.gainAt(coordinates[2], coordinates[3]), lens_.gainAt(coordinates[4], coordinates[5])};
    }
    // 文件自带的增益还要看像素是否过曝。camera 是乘增益之前的相机值，乘 scale 后以绿色归一化。
    std::array<float, 3> fileGains(int col, int row, const float* coordinates,
        const std::array<float, 3>& camera, float scale) const;
    std::array<float, 3> gains(int col, int row, const float* coordinates,
        const std::array<float, 3>& camera, float scale) const {
        return fileGain_ ? fileGains(col, row, coordinates, camera, scale) : lensGains(col, row, coordinates);
    }

private:
    LensCorrectionTransform lens_;
    LensCorrectionReport report_;
    std::shared_ptr<const DngGainMap> fileGain_;
    bool lensVignetting_ = false, lensTca_ = false, lensAppliedTca_ = false, hasGeometry_ = false;
    bool mosaicRedTcaApplied_ = false, mosaicBlueTcaApplied_ = false;
    float step_ = 1;
    float white_ = 1;
};

} // namespace sony2fuji
