#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace sony2fuji {

inline std::string asciiLowerString(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

inline bool isSoftwareGpuRendererName(std::string_view rendererName) {
    if (rendererName.empty()) return false;
    const std::string lower = asciiLowerString(rendererName);
    static constexpr std::string_view kSoftwareTokens[] = {
        "llvmpipe",
        "lavapipe",
        "softpipe",
        "swrast",
        "swiftshader",
        "mesa offscreen",
        "microsoft basic render",
        "warp",
        "virgl",
        "qxl",
        "bochs",
        "cirrus",
        "svga3d",
        "vmware",
        "virtualbox",
        "vbox"
    };
    for (const auto token : kSoftwareTokens) {
        if (lower.find(token) != std::string::npos) return true;
    }
    return false;
}

constexpr bool isVirtualLinuxGpuPciVendor(uint32_t vendorId) noexcept {
    return vendorId == 0x1234u ||  // QEMU / Bochs
           vendorId == 0x1af4u ||  // Red Hat VirtIO
           vendorId == 0x15adu ||  // VMware
           vendorId == 0x1b36u ||  // Red Hat QXL
           vendorId == 0x1414u ||  // Microsoft / Hyper-V
           vendorId == 0x80eeu;    // Oracle VirtualBox
}

inline bool isSoftwareLinuxGpuDriverName(std::string_view driverName) {
    if (driverName.empty()) return false;
    const std::string lower = asciiLowerString(driverName);
    static constexpr std::string_view kSoftwareDrivers[] = {
        "simpledrm",
        "vkms",
        "evdi",
        "udl",
        "vgem",
        "bochs",
        "bochs-drm",
        "cirrus",
        "qxl",
        "virtio-gpu",
        "virtio_gpu",
        "vmwgfx",
        "hyperv_drm",
        "ast",
        "mgag200",
        "vboxvideo"
    };
    for (const auto drv : kSoftwareDrivers) {
        if (lower == drv) return true;
    }
    return false;
}

}  // namespace sony2fuji
