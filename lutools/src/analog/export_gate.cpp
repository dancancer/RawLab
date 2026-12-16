#include "export_gate.h"

#include <algorithm>
#include <atomic>

namespace rawlab::analog {
namespace {

std::atomic<int32_t> gMaxUnlockedMajor{kAllMajorsUnlocked};

} // namespace

void setMaxUnlockedMajor(int32_t major) noexcept {
    gMaxUnlockedMajor.store(std::max<int32_t>(major, 0), std::memory_order_relaxed);
}

int32_t maxUnlockedMajor() noexcept {
    return gMaxUnlockedMajor.load(std::memory_order_relaxed);
}

int32_t checkDiffusionExport(uint32_t purpose, const DiffusionRecord& rec) noexcept {
    if (purpose == RAWLAB_ANALOG_PURPOSE_PREVIEW) return RAWLAB_ANALOG_OK;
    if (rec.isFree || static_cast<uint32_t>(maxUnlockedMajor()) >= rec.sinceMajor) {
        return RAWLAB_ANALOG_OK;
    }
    return RAWLAB_ANALOG_LICENSE_REQUIRED;
}

int32_t checkFilmExport(uint32_t purpose, const StockEntry& stock, bool usesAdvanced) noexcept {
    if (purpose == RAWLAB_ANALOG_PURPOSE_PREVIEW) return RAWLAB_ANALOG_OK;
    const uint32_t unlocked = static_cast<uint32_t>(maxUnlockedMajor());
    const bool stockOk = stock.isFree || unlocked >= stock.sinceMajor;
    const bool advancedOk = !usesAdvanced || unlocked >= kAdvancedSinceMajor;
    return (stockOk && advancedOk) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_LICENSE_REQUIRED;
}

} // namespace rawlab::analog
