#include "platform/host_memory_budget.h"

namespace sony2fuji::hdr {

std::string formatMemoryUnit(uint64_t bytes, bool useGiB, int roundMode) {
    constexpr uint64_t kMiB = 1024ull * 1024ull;
    constexpr uint64_t kGiB = 1024ull * kMiB;
    if (useGiB) {
        const uint64_t whole = bytes / kGiB;
        const uint64_t rem = bytes % kGiB;
        uint64_t remTenths = 0;
        if (roundMode > 0) remTenths = (rem * 10u + kGiB - 1u) / kGiB;
        else if (roundMode == 0) remTenths = (rem * 10u + kGiB / 2u) / kGiB;
        else remTenths = (rem * 10u) / kGiB;
        const uint64_t carry = remTenths / 10u;
        const uint64_t frac = remTenths % 10u;
        return std::to_string(whole + carry) + "." + std::to_string(frac) + " GiB";
    }
    const uint64_t whole = bytes / kMiB;
    const uint64_t rem = bytes % kMiB;
    uint64_t carry = 0;
    if (roundMode > 0) carry = rem != 0 ? 1u : 0u;
    else if (roundMode == 0) carry = (rem + kMiB / 2u) / kMiB;
    return std::to_string(whole + carry) + " MiB";
}

std::pair<std::string, std::string> formatMemoryPair(uint64_t neededBytes, uint64_t availableBytes) {
    constexpr uint64_t kGiB = 1024ull * 1024ull * 1024ull;
    std::string needed = formatMemoryUnit(neededBytes, neededBytes >= kGiB, 0);
    std::string available = formatMemoryUnit(availableBytes, availableBytes >= kGiB, 0);
    if (neededBytes > availableBytes &&
        (needed == available || (needed == "1.0 GiB" && available == "1024 MiB"))) {
        needed = formatMemoryUnit(neededBytes, false, 1);
        available = formatMemoryUnit(availableBytes, false, -1);
    }
    return {std::move(needed), std::move(available)};
}

} // namespace sony2fuji::hdr
