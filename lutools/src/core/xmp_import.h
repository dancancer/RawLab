#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace sony2fuji {
namespace xmp {

enum class XmpKind : int {
    Unknown = 0,
    EnhancedProfile = 1,
    ParametricPreset = 2,
};

enum class XmpErrorKind {
    InvalidArgument,
    IoError,
    SecurityLimit,
    InvalidXml,
    Unsupported,
    ProcessingError,
};

struct XmpImportResult {
    XmpKind kind = XmpKind::Unknown;
    std::string reportJson;
    std::string cubeBytes;
    std::string sourceSha256;
    uint64_t sourceBytes = 0;
    std::string profileName;
    std::string dcTitle;
};

struct XmpOutcome {
    bool ok = false;
    XmpErrorKind errorKind = XmpErrorKind::InvalidArgument;
    std::string errorCode;
    std::string errorMessage;
    XmpImportResult value;
};

XmpOutcome inspectXmpBytes(const void* data, size_t sizeBytes, const std::string& sourceName = {});
XmpOutcome inspectXmpFile(const std::string& path);

XmpOutcome convertEnhancedProfileBytes(const void* data, size_t sizeBytes, const std::string& sourceName = {});
XmpOutcome convertEnhancedProfileFile(const std::string& path);

} // namespace xmp
} // namespace sony2fuji
