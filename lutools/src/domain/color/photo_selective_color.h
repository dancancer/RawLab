#pragma once

#include "sony2fuji/common.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sony2fuji {

enum class SelectiveColorMethod : uint8_t {
    Relative = 0,
    Absolute = 1
};

constexpr size_t kSelectiveColorBandCount = 9;

struct SelectiveColorBand {
    float cyan = 0.0f;
    float magenta = 0.0f;
    float yellow = 0.0f;
    float black = 0.0f;

    bool valid() const;
    bool active() const {
        return cyan != 0.0f || magenta != 0.0f || yellow != 0.0f || black != 0.0f;
    }

    bool operator==(const SelectiveColorBand& other) const {
        return cyan == other.cyan && magenta == other.magenta &&
               yellow == other.yellow && black == other.black;
    }
};

struct SelectiveColorOptions {
    SelectiveColorMethod method = SelectiveColorMethod::Relative;
    std::array<SelectiveColorBand, kSelectiveColorBandCount> bands{};

    bool valid() const;
    bool active() const;
    bool isDefault() const { return method == SelectiveColorMethod::Relative && !active(); }

    bool operator==(const SelectiveColorOptions& other) const {
        return method == other.method && bands == other.bands;
    }

    uint64_t hash() const noexcept {
        uint64_t h = (14695981039346656037ull ^ static_cast<uint32_t>(method)) * 1099511628211ull;
        auto mixF = [&](float f) noexcept {
            uint32_t b = 0; std::memcpy(&b, &f, sizeof(b));
            h = (h ^ b) * 1099511628211ull;
        };
        for (const auto& band : bands) {
            mixF(band.cyan); mixF(band.magenta); mixF(band.yellow); mixF(band.black);
        }
        return h;
    }
};

RGB applySelectiveColorPixel(const RGB& pixel, const SelectiveColorOptions& options, bool unbounded = false);
void applySelectiveColor(ImageData& image, const SelectiveColorOptions& options, bool unbounded = false);

}
