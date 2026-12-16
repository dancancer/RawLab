#pragma once

#include "analog_engine.h"

#include <cstdint>
#include <limits>

namespace rawlab::analog {

inline constexpr int32_t kAllMajorsUnlocked = std::numeric_limits<int32_t>::max();
inline constexpr uint32_t kAdvancedSinceMajor = 1u;

void setMaxUnlockedMajor(int32_t major) noexcept;
int32_t maxUnlockedMajor() noexcept;

int32_t checkDiffusionExport(uint32_t purpose, const DiffusionRecord& rec) noexcept;
int32_t checkFilmExport(uint32_t purpose, const StockEntry& stock, bool usesAdvanced) noexcept;

} // namespace rawlab::analog
