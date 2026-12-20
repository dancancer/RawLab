#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace sony2fuji {

inline constexpr const char* kSimulatedVramEnv = "SONY2FUJI_SIMULATED_VRAM_BYTES";

inline uint64_t parseSimulatedVramBytes(const char* value) noexcept {
    if (!value || !*value) return 0;
    uint64_t bytes = 0;
    for (const char* p = value; *p; ++p) {
        if (*p < '0' || *p > '9') return 0;
        const uint64_t digit = static_cast<uint64_t>(*p - '0');
        if (bytes > (UINT64_MAX - digit) / 10u) return 0;
        bytes = bytes * 10u + digit;
    }
    return bytes;
}

constexpr uint64_t capVramBytes(uint64_t real, uint64_t simulated) noexcept {
    return simulated == 0 || real < simulated ? real : simulated;
}

inline uint64_t simulatedVramBytes() noexcept {
    const uint64_t bytes = parseSimulatedVramBytes(std::getenv(kSimulatedVramEnv));
    static std::atomic<bool> logged{false};
    if (bytes != 0 && !logged.exchange(true)) {
        std::fprintf(stderr, "RawLab: %s=%llu active; GPU memory sizing capped to %llu MiB (test only)\n",
            kSimulatedVramEnv, static_cast<unsigned long long>(bytes),
            static_cast<unsigned long long>(bytes >> 20));
    }
    return bytes;
}

inline constexpr const char* kSimulatedDeviceOomTiersEnv = "SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS";

inline uint32_t parseSimulatedDeviceOomTiers(const char* value) noexcept {
    if (!value || !*value) return 0;
    uint32_t mask = 0;
    for (const char* p = value; *p; ++p) {
        if (*p < '0' || *p > '2') return 0;
        mask |= 1u << static_cast<unsigned>(*p - '0');
    }
    return mask;
}

inline uint32_t simulatedDeviceOomTierMask() noexcept {
    const char* value = std::getenv(kSimulatedDeviceOomTiersEnv);
    const uint32_t mask = parseSimulatedDeviceOomTiers(value);
    static std::atomic<bool> logged{false};
    if (mask != 0 && !logged.exchange(true)) {
        std::fprintf(stderr, "RawLab: %s=%s active; Direct3D 11 photo allocations fail with E_OUTOFMEMORY at "
            "the listed tiers (test only)\n", kSimulatedDeviceOomTiersEnv, value);
    }
    return mask;
}

inline uint64_t effectiveDedicatedVram(uint64_t realBytes) noexcept {
    return capVramBytes(realBytes, simulatedVramBytes());
}

inline uint64_t effectiveVramBudget(uint64_t realBudgetBytes) noexcept {
    return capVramBytes(realBudgetBytes, simulatedVramBytes());
}

constexpr uint64_t d3d11ResidentBudgetBytes(uint64_t vramBytes, uint64_t floorBytes) noexcept {
    constexpr uint64_t kMaxResidentBytes = uint64_t(1024) * 1024 * 1024;
    return std::min(std::max(vramBytes / 16u, floorBytes), kMaxResidentBytes);
}

inline size_t d3d11ResidentBudget(uint64_t dedicatedBytes, uint64_t sharedSystemBytes, size_t floorBytes) noexcept {
    const uint64_t vram = effectiveDedicatedVram(dedicatedBytes > 0 ? dedicatedBytes : sharedSystemBytes);
    return static_cast<size_t>(d3d11ResidentBudgetBytes(vram, static_cast<uint64_t>(floorBytes)));
}

}
