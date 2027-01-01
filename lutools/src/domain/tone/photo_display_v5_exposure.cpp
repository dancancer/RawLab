#include "domain/tone/photo_display_v5_exposure.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace sony2fuji {

float displayV5RelativeWbKelvinFromSlider(double sliderU) noexcept {
    return displayV5KelvinFromTempSlider(sliderU);
}

float displayV5RelativeWbTintFromSlider(double tint) noexcept {
    return displayV5TintSlider(tint);
}

void solveDisplayV5RelativeWb(
    const RGB& linearSrgbMean,
    double& outTemperatureKelvin,
    double& outTint
) noexcept {
    using namespace display_v5_detail;
    outTemperatureKelvin = kDisplayV5RelativeWbZeroKelvin;
    outTint = 0.0;
    if (!std::isfinite(linearSrgbMean.r) || !std::isfinite(linearSrgbMean.g) || !std::isfinite(linearSrgbMean.b)) {
        return;
    }
    const auto& s2p = targetToProPhotoMatrix(TargetGamut::sRGB);
    RGB pp = applyGamutMat3(linearSrgbMean, s2p);
    pp.r = std::max(0.0f, pp.r);
    pp.g = std::max(0.0f, pp.g);
    pp.b = std::max(0.0f, pp.b);
    const RGB s = huePreserveRgb(pp, displayV5UnE);
    const Vec3d sv{static_cast<double>(s.r), static_cast<double>(s.g), static_cast<double>(s.b)};
    const Vec3d xyz = mulMat3Vec3d(kProPhotoToXyz, sv);
    const double ucsDen = xyz[0] + 15.0 * xyz[1] + 3.0 * xyz[2];
    if (!(xyz[1] > 1e-12) || !(ucsDen > 1e-12)) {
        return;
    }
    const double targetU = 4.0 * xyz[0] / ucsDen;
    const double targetV = 6.0 * xyz[1] / ucsDen;

    auto evalUvFromMd = [&](double m, double d) noexcept -> std::array<double, 2> {
        const Vec3d w = whitePointXyz(std::clamp(m, 5.0, 700.0), d * 1e-3);
        const double den = w[0] + 15.0 * w[1] + 3.0 * w[2];
        return {4.0 * w[0] / den, 6.0 * w[1] / den};
    };

    double m = kM0;
    double d = kD0E3;
    for (int iter = 0; iter < 16; ++iter) {
        const auto uv0 = evalUvFromMd(m, d);
        const double ru = uv0[0] - targetU;
        const double rv = uv0[1] - targetV;
        if (ru * ru + rv * rv < 1e-22) break;
        const double hm = 0.05;
        const double hd = 0.01;
        const double dmStep = (m > 700.0 - hm) ? -hm : hm;
        const double ddStep = (d > 120.0 - hd) ? -hd : hd;
        const auto uvm = evalUvFromMd(m + dmStep, d);
        const auto uvd = evalUvFromMd(m, d + ddStep);
        const double j00 = (uvm[0] - uv0[0]) / dmStep;
        const double j10 = (uvm[1] - uv0[1]) / dmStep;
        const double j01 = (uvd[0] - uv0[0]) / ddStep;
        const double j11 = (uvd[1] - uv0[1]) / ddStep;
        const double det = j00 * j11 - j01 * j10;
        if (std::abs(det) < 1e-18) break;
        const double stepM = (j11 * ru - j01 * rv) / det;
        const double stepD = (-j10 * ru + j00 * rv) / det;
        m = std::clamp(m - std::clamp(stepM, -120.0, 120.0), 5.0, 700.0);
        d = std::clamp(d - std::clamp(stepD, -40.0, 40.0), -120.0, 120.0);
    }

    const double targetDm = m - kM0;
    const double targetDd = d - kD0E3;
    const auto& t = wbTables();
    double u = 0.0;
    double v = 0.0;
    for (int iter = 0; iter < 16; ++iter) {
        double dTmDu = 0.0, dTdDu = 0.0, dImDv = 0.0, dIdDv = 0.0;
        const double curDm = t.tempMired.eval(u, &dTmDu) + t.tintMired.eval(v, &dImDv);
        const double curDd = t.tempDuv.eval(u, &dTdDu) + t.tintDuv.eval(v, &dIdDv);
        const double rm = curDm - targetDm;
        const double rd = curDd - targetDd;
        if (rm * rm + rd * rd < 1e-14) break;
        const double det = dTmDu * dIdDv - dImDv * dTdDu;
        if (std::abs(det) < 1e-12) break;
        const double stepU = (dIdDv * rm - dImDv * rd) / det;
        const double stepV = (-dTdDu * rm + dTmDu * rd) / det;
        const double nextU = std::clamp(u - std::clamp(stepU, -50.0, 50.0), -100.0, 100.0);
        const double nextV = std::clamp(v - std::clamp(stepV, -50.0, 50.0), -100.0, 100.0);
        if (std::abs(nextU - u) < 1e-9 && std::abs(nextV - v) < 1e-9) {
            u = nextU;
            v = nextV;
            break;
        }
        u = nextU;
        v = nextV;
    }

    outTemperatureKelvin = static_cast<double>(displayV5KelvinFromTempSlider(u));
    outTint = std::clamp(v, -100.0, 100.0);
}

}
