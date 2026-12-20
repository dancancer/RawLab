#pragma once
#include "sony2fuji/color_converter.h"
#include "sony2fuji/lut_parser.h"
#include <algorithm>
#include <cmath>
#include <memory>

namespace sony2fuji::look_oracle {
class LUT3D {
public:
    LUT3D(int size, std::vector<RGB> data, RGB low = {0, 0, 0}, RGB high = {1, 1, 1})
        : size_(size), data_(std::move(data)), low_(low), high_(high) {}
    int getSize() const { return size_; }
    bool isValid() const { return size_ > 0 && !data_.empty(); }
    const RGB& domainMin() const { return low_; }
    const RGB& domainMax() const { return high_; }
    RGB getValue(int r, int g, int b) const;
private:
    int size_;
    std::vector<RGB> data_;
    RGB low_, high_;
};

class LUTApplicator {
public:
    explicit LUTApplicator(std::shared_ptr<LUT3D> lut);

    RGB apply(const RGB& input) const;

    ErrorCode applyToImage(ImageData& image) const;

    ErrorCode applyToImage(const ImageData& input, ImageData& output) const;

private:
    std::shared_ptr<LUT3D> lut_;

    RGB trilinearInterpolate(float r, float g, float b) const;

    static float lerp(float a, float b, float t) {
        return a + t * (b - a);
    }

    static RGB lerpRGB(const RGB& a, const RGB& b, float t) {
        return RGB(
            lerp(a.r, b.r, t),
            lerp(a.g, b.g, t),
            lerp(a.b, b.b, t)
        );
    }
};

class GammaConverter : public sony2fuji::GammaConverter {
public:
    static float applySRGBGamma(float linear);
    static float applyFLog2(float linear);
    static RGB applyFLog2ToRGB(const RGB& rgb);
    static FLog2Diagnostics applyFLog2ToImage(ImageData& image, const FLog2Options& options);
};

inline float neutralDisplay(float linear) {
    if (linear<=0) return 0;
    constexpr float gray=.1845f;
    const float shoulder=(1-gray)/gray*std::pow(gray/linear,1.5f);
    return GammaConverter::applySRGBGamma(1/(1+shoulder));
}
}
