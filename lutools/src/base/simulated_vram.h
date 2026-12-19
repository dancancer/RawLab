#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace sony2fuji {

// Release-gate switch (#909), not a user setting: size every VRAM-dependent decision as if the
// adapter had at most this many bytes, so a large test card behaves like a mid-range one. Adapter
// selection keeps reading the real DXGI values. Unset, empty, zero or non-decimal means off.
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

// 0 means "off"; an unknown real value (0) stays unknown instead of becoming the simulated size.
constexpr uint64_t capVramBytes(uint64_t real, uint64_t simulated) noexcept {
    return simulated == 0 || real < simulated ? real : simulated;
}

inline uint64_t simulatedVramBytes() noexcept {
    const uint64_t bytes = parseSimulatedVramBytes(std::getenv(kSimulatedVramEnv));
    static std::atomic<bool> logged{false};
    // One line per process so a gate run can prove the switch reached the sizing code.
    if (bytes != 0 && !logged.exchange(true)) {
        std::fprintf(stderr, "RawLab: %s=%llu active; GPU memory sizing capped to %llu MiB (test only)\n",
            kSimulatedVramEnv, static_cast<unsigned long long>(bytes),
            static_cast<unsigned long long>(bytes >> 20));
    }
    return bytes;
}

// Regression/release-gate switch (#933 G5), not a user setting: while the Direct3D 11 photo renderer
// executes at one of the listed tiers, its buffer allocations fail with E_OUTOFMEMORY, so the runtime
// device-OOM step-down (T0 -> T1 -> T2 -> T3) can be exercised on any card. The value lists tier
// digits, e.g. "0", "01" or "012"; unset, empty, or any other character means off.
inline constexpr const char* kSimulatedDeviceOomTiersEnv = "SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS";

// Bit n set = allocations at tier Tn fail.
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
    // One line per process so a test or gate run can prove the switch reached the renderer.
    if (mask != 0 && !logged.exchange(true)) {
        std::fprintf(stderr, "RawLab: %s=%s active; Direct3D 11 photo allocations fail with E_OUTOFMEMORY at "
            "the listed tiers (test only)\n", kSimulatedDeviceOomTiersEnv, value);
    }
    return mask;
}

inline uint64_t effectiveDedicatedVram(uint64_t realBytes) noexcept {
    return capVramBytes(realBytes, simulatedVramBytes());
}

// DXGI_QUERY_VIDEO_MEMORY_INFO::Budget for the local segment.
inline uint64_t effectiveVramBudget(uint64_t realBudgetBytes) noexcept {
    return capVramBytes(realBudgetBytes, simulatedVramBytes());
}

// D3D11 HDR keeps a frame resident when it fits in 1/16 of adapter memory, clamped to
// [floor, 1 GiB]; adapters without dedicated memory size from shared system memory.
// The D3D11 photo renderer applies the same per-buffer rule to bandable recipes through
// GpuMemoryBudget::legacyResidentBufferBytes, and plans the total footprint only for recipes
// that cannot be banded (local masks, spot heal; #933 G2).
inline size_t d3d11ResidentBudget(uint64_t dedicatedBytes, uint64_t sharedSystemBytes, size_t floorBytes) noexcept {
    const uint64_t vram = effectiveDedicatedVram(dedicatedBytes > 0 ? dedicatedBytes : sharedSystemBytes);
    return std::clamp<size_t>(static_cast<size_t>(vram) / 16u, floorBytes, size_t(1024) * 1024 * 1024);
}

} // namespace sony2fuji
