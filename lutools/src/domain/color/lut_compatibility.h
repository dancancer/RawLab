#pragma once
#include "sony2fuji/lut_contract.h"
#include <string>
#include <memory>

namespace sony2fuji {
class LUT3D;
struct RGB;
const RGB* lutTableData(const LUT3D& lut) noexcept;
LUTContractState parseLUTColorContract(const std::string& text, LUTColorContract& out);
std::string inspectLUTCompatibility(const std::string& path);
std::string prepareLUTCompatibility(const std::string& path, const std::string& request);
std::shared_ptr<LUT3D> loadLUTCompatibilityPreview(const std::string& path, const std::string& request);
}
