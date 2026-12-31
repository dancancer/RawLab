#pragma once

#include "sony2fuji/common.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sony2fuji {

constexpr size_t kBwMixerChannelCount = 8;

struct BwMixerOptions {
    bool enabled = false;
    std::array<float, kBwMixerChannelCount> weights{};

    bool valid() const;
    bool active() const { return enabled; }
    bool isDefault() const;

    bool operator==(const BwMixerOptions& other) const {
        return enabled == other.enabled && weights == other.weights;
    }

    uint64_t hash() const noexcept {
        uint64_t h = enabled ? 14695981039346656037ull : 1099511628211ull;
        if (!enabled) return h;
        for (float w : weights) {
            uint32_t b = 0; std::memcpy(&b, &w, sizeof(b));
            h = (h ^ b) * 1099511628211ull;
        }
        return h;
    }
};

RGB applyBwMixerPixel(const RGB& pixel, const BwMixerOptions& options);
void applyBwMixer(ImageData& image, const BwMixerOptions& options);

}
