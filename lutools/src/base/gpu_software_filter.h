#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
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

inline bool isNouveauEglDriverName(std::string_view driverName) {
    return !driverName.empty() && asciiLowerString(driverName) == "nouveau";
}

inline bool isNouveauGlesDriver(std::string_view vendorName, std::string_view rendererName) {
    if (!vendorName.empty() && asciiLowerString(vendorName).find("nouveau") != std::string::npos) {
        return true;
    }
    if (!rendererName.empty() && asciiLowerString(rendererName).find("nouveau") != std::string::npos) {
        return true;
    }
    return false;
}

inline bool nouveauGlesAllowedByEnv() noexcept {
    const char* raw = std::getenv("RAWLAB_ALLOW_NOUVEAU_GLES");
    return raw != nullptr && (raw[0] == '1' || raw[0] == 't' || raw[0] == 'T' || raw[0] == 'y' || raw[0] == 'Y');
}

inline bool softwareGlesAllowedInAutoByEnv() noexcept {
    const char* raw = std::getenv("RAWLAB_ALLOW_SOFTWARE_GLES");
    return raw != nullptr && (raw[0] == '1' || raw[0] == 't' || raw[0] == 'T' || raw[0] == 'y' || raw[0] == 'Y');
}

inline bool isUnsupportedLinuxGlesDriver(std::string_view vendorName, std::string_view rendererName) {
    return !nouveauGlesAllowedByEnv() && isNouveauGlesDriver(vendorName, rendererName);
}

inline bool isUnsupportedLinuxGlesContextDriver(
    std::string_view eglDriverName,
    std::string_view vendorName,
    std::string_view rendererName
) {
    if (nouveauGlesAllowedByEnv()) return false;
    if (!eglDriverName.empty()) {
        return isNouveauEglDriverName(eglDriverName);
    }
    return isNouveauGlesDriver(vendorName, rendererName);
}

inline bool isDrmGpuNodeName(std::string_view name) noexcept {
    auto allDigits = [](std::string_view tail) noexcept {
        if (tail.empty()) return false;
        for (unsigned char ch : tail) {
            if (ch < '0' || ch > '9') return false;
        }
        return true;
    };
    if (name.rfind("renderD", 0) == 0) return allDigits(name.substr(7));
    if (name.rfind("card", 0) == 0) return allDigits(name.substr(4));
    return false;
}

inline bool linuxDrmSystemUsesOnlyNouveau(const std::filesystem::path& drmClassRoot) noexcept {
    try {
        if (nouveauGlesAllowedByEnv()) return false;
        if (const char* sw = std::getenv("LIBGL_ALWAYS_SOFTWARE"); sw != nullptr && sw[0] != '\0' && sw[0] != '0') {
            return false;
        }
        if (const char* loader = std::getenv("MESA_LOADER_DRIVER_OVERRIDE"); loader != nullptr && loader[0] != '\0') {
            if (asciiLowerString(loader) != "nouveau") return false;
        }
        if (const char* gallium = std::getenv("GALLIUM_DRIVER"); gallium != nullptr && gallium[0] != '\0') {
            if (asciiLowerString(gallium) != "nouveau") return false;
        }
        std::error_code ec;
        if (!std::filesystem::is_directory(drmClassRoot, ec)) return false;
        bool sawHardwareDriver = false;
        for (const auto& entry : std::filesystem::directory_iterator(drmClassRoot, ec)) {
            if (ec) break;
            const std::string name = entry.path().filename().u8string();
            if (!isDrmGpuNodeName(name)) continue;
            std::error_code linkEc;
            const auto linkTarget = std::filesystem::read_symlink(entry.path() / "device" / "driver", linkEc);
            if (linkEc || linkTarget.empty()) continue;
            const std::string drv = asciiLowerString(linkTarget.filename().u8string());
            if (drv.empty() || isSoftwareLinuxGpuDriverName(drv)) continue;
            sawHardwareDriver = true;
            if (drv != "nouveau") return false;
        }
        return sawHardwareDriver;
    } catch (...) {
        return false;
    }
}

inline bool linuxDrmSystemUsesOnlyNouveau() noexcept {
    return linuxDrmSystemUsesOnlyNouveau(std::filesystem::u8path("/sys/class/drm"));
}

inline bool isUnsupportedLinuxEglDisplayDriver(
    std::string_view eglDriverName,
    const std::filesystem::path& drmClassRoot
) noexcept {
    if (nouveauGlesAllowedByEnv()) return false;
    if (!eglDriverName.empty()) {
        return isNouveauEglDriverName(eglDriverName);
    }
    return linuxDrmSystemUsesOnlyNouveau(drmClassRoot);
}

inline bool isUnsupportedLinuxEglDisplayDriver(std::string_view eglDriverName) noexcept {
    return isUnsupportedLinuxEglDisplayDriver(
        eglDriverName, std::filesystem::u8path("/sys/class/drm"));
}

}  // namespace sony2fuji
