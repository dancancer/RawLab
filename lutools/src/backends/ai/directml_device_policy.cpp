#include "backends/ai/directml_device.h"
#include "backends/gpu/common/dxgi_adapter_policy.h"
#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace sony2fuji::ai {
bool isDirectMLHardware(uint32_t flags, uint32_t vendor, uint32_t device) {
    return sony2fuji::isHardwareDxgiAdapter(flags, vendor, device);
}

DirectMLAdapter selectDirectMLAdapter(const std::vector<DirectMLAdapter>& adapters, const std::string& requestedID) {
    const DirectMLAdapter* selected = nullptr;
    auto rank = [](const DirectMLAdapter& adapter) {
        return std::make_tuple(adapter.integrated,
            adapter.preference < 0 ? std::numeric_limits<int>::max() : adapter.preference,
            std::numeric_limits<uint64_t>::max() - adapter.dedicatedMemory);
    };
    for (const auto& adapter : adapters) {
        if (!requestedID.empty()) {
            if (adapter.id != requestedID) continue;
            if (selected) throw std::runtime_error("The selected AI GPU identity is ambiguous; choose Auto in Settings");
            selected = &adapter;
        } else if (adapter.available && (!selected || rank(adapter) < rank(*selected))) selected = &adapter;
    }
    if (selected && selected->available) return *selected;
    if (!requestedID.empty())
        throw std::runtime_error("The selected AI GPU is unavailable; choose an available GPU or Auto in Settings");
    throw std::runtime_error("DirectML requires a hardware D3D12 adapter; software/WARP is not supported");
}

std::string directMLAdapterIdentity(const DirectMLAdapter& adapter) {
    return adapter.id + (adapter.id.rfind("hardware:",0) == 0 ? ":" + adapter.luid : "") + ":" + std::to_string(adapter.vendor) + ":" +
        std::to_string(adapter.device) + ":" + adapter.driverVersion;
}

bool isDirectMLOutOfMemoryMessage(const std::string& message) {
    std::string lower;
    lower.reserve(message.size());
    for (unsigned char ch : message) lower.push_back(static_cast<char>(std::tolower(ch)));
    static constexpr const char* kPatterns[] = {
        "e_outofmemory",
        "8007000e",
        "dxgi_error_device_removed",
        "dxgi_error_device_reset",
        "887a0005",
        "887a0007",
        "out of memory",
        "insufficient memory",
        "not enough memory",
        "memory resources are available"
    };
    for (const char* pat : kPatterns) {
        if (lower.find(pat) != std::string::npos) return true;
    }
    return false;
}

std::string enrichDirectMLMemoryError(const std::string& baseMessage, bool suggestFastMode,
                                      uint64_t budgetBytes, uint64_t usageBytes) {
    if (!isDirectMLOutOfMemoryMessage(baseMessage)) return baseMessage;
    std::ostringstream out;
    out << baseMessage;
    if (budgetBytes > 0u) {
        const uint64_t budgetMB = budgetBytes / (1024ull * 1024ull);
        const uint64_t usageMB = usageBytes / (1024ull * 1024ull);
        const uint64_t availMB = budgetBytes > usageBytes ? (budgetBytes - usageBytes) / (1024ull * 1024ull) : 0ull;
        out << " [GPU VRAM: " << usageMB << " MB used / " << budgetMB
            << " MB budget, " << availMB << " MB available]";
    }
    if (suggestFastMode) {
        out << " (Try switching AI Denoise mode from Quality to Fast to reduce GPU VRAM usage.)";
    }
    return out.str();
}
}
