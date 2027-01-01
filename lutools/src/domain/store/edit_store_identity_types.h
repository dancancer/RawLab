#pragma once

#include "domain/store/edit_store_sqlite.h"
#include "platform/photo_fingerprint.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>

namespace sony2fuji::store {

inline constexpr int64_t kSamePosStrictTimeTolNs = 1000LL;             // 1 微秒
inline constexpr int64_t kLinuxLegacySamePosTimeTolNs = 1000000000LL;  // Linux 无指纹旧记录 1 秒
inline constexpr int64_t kUnfingerprintedMoveTimeTolNs = 2000000000LL; // 规则 4 无指纹搬家 2 秒
inline constexpr size_t kMaxDisplacedEditsRows = 500u;

struct ParsedIdentityInfo {
    bool hasSizeAndTime = false;
    bool isWindowsFormat = false;
    std::string path;
    std::string fileName;
    uint64_t fileSize = 0;
    int64_t mtimeNs = 0;
    bool hasPosixFileNumber = false;
    uint64_t posixFileNumber = 0;
    bool hasWinCreated = false;
    int64_t winCreatedTicks = 0;
    bool hasWinFileId = false;
    std::string winFileId;
};

inline bool isDesktopIdentityPlatform(StorePlatform platform) noexcept {
    return platform != StorePlatform::IOS && platform != StorePlatform::Android;
}

inline bool defaultLinuxLegacyTimeCompat() noexcept {
#if defined(__linux__) && !defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

inline int64_t absDiffInt64(int64_t a, int64_t b) noexcept {
    return (a >= b) ? (a - b) : (b - a);
}

inline int64_t cfSecondsToUnixNs(double modifiedCf) noexcept {
    const double wholeSec = std::floor(modifiedCf);
    const double fracSec = modifiedCf - wholeSec;
    const int64_t unixSec = static_cast<int64_t>(wholeSec) + platform::fp_detail::kUnixToAppleEpochSec;
    const int64_t nsec = static_cast<int64_t>(std::llround(fracSec * 1e9));
    return unixSec * 1000000000LL + nsec;
}

inline double unixNsToCfSeconds(int64_t mtimeNs) noexcept {
    int64_t sec = mtimeNs / 1000000000LL;
    int64_t nsec = mtimeNs % 1000000000LL;
    if (nsec < 0) {
        --sec;
        nsec += 1000000000LL;
    }
    return static_cast<double>(sec - platform::fp_detail::kUnixToAppleEpochSec) +
           (static_cast<double>(nsec) / 1e9);
}

inline int64_t winTicksToUnixNs(int64_t ticks) noexcept {
    return (ticks - platform::fp_detail::kDotNetTicksToUnixEpoch) * 100LL;
}

inline ParsedIdentityInfo parseIdentityJsonObject(
    const Json& idObj,
    const std::string& fallbackPhotoKey) {
    ParsedIdentityInfo out;
    out.path = fallbackPhotoKey;
    out.fileName = platform::fp_detail::extractFileNameUtf8(fallbackPhotoKey);
    if (!idObj.is_object()) {
        return out;
    }

    if (idObj.contains("Length") || idObj.contains("Modified") || idObj.contains("Path")) {
        out.isWindowsFormat = true;
        if (idObj.contains("Path") && idObj.at("Path").is_string()) {
            const std::string p = idObj.at("Path").get<std::string>();
            if (!p.empty()) {
                out.path = p;
                out.fileName = platform::fp_detail::extractFileNameUtf8(p);
            }
        }
        int64_t lenVal = 0;
        int64_t modVal = 0;
        if (idObj.contains("Length") && isStrictIntJson(idObj.at("Length"), lenVal) && lenVal >= 0 &&
            idObj.contains("Modified") && isStrictIntJson(idObj.at("Modified"), modVal)) {
            out.fileSize = static_cast<uint64_t>(lenVal);
            out.mtimeNs = winTicksToUnixNs(modVal);
            out.hasSizeAndTime = true;
        }
        int64_t crtVal = 0;
        if (idObj.contains("Created") && isStrictIntJson(idObj.at("Created"), crtVal) && crtVal > 0) {
            out.hasWinCreated = true;
            out.winCreatedTicks = crtVal;
        }
        if (idObj.contains("FileID") && idObj.at("FileID").is_string()) {
            const std::string fid = idObj.at("FileID").get<std::string>();
            if (!fid.empty()) {
                out.hasWinFileId = true;
                out.winFileId = fid;
            }
        }
        return out;
    }

    if (idObj.contains("path") && idObj.at("path").is_string()) {
        const std::string p = idObj.at("path").get<std::string>();
        if (!p.empty()) {
            out.path = p;
            out.fileName = platform::fp_detail::extractFileNameUtf8(p);
        }
    }
    if (idObj.contains("size") && idObj.contains("modified") && isFiniteNumberJson(idObj.at("modified"))) {
        uint64_t sz = 0;
        bool sizeOk = false;
        if (idObj.at("size").is_number_unsigned()) {
            sz = idObj.at("size").get<uint64_t>();
            sizeOk = true;
        } else {
            int64_t signedSz = 0;
            if (isStrictIntJson(idObj.at("size"), signedSz) && signedSz >= 0) {
                sz = static_cast<uint64_t>(signedSz);
                sizeOk = true;
            }
        }
        if (sizeOk) {
            out.fileSize = sz;
            out.mtimeNs = cfSecondsToUnixNs(idObj.at("modified").get<double>());
            out.hasSizeAndTime = true;
        }
    }
    if (idObj.contains("fileNumber")) {
        uint64_t fn = 0;
        if (idObj.at("fileNumber").is_number_unsigned()) {
            fn = idObj.at("fileNumber").get<uint64_t>();
        } else {
            int64_t signedFn = 0;
            if (isStrictIntJson(idObj.at("fileNumber"), signedFn)) {
                fn = static_cast<uint64_t>(signedFn);
            }
        }
        if (fn != 0u) {
            out.hasPosixFileNumber = true;
            out.posixFileNumber = fn;
        }
    }
    return out;
}

inline ParsedIdentityInfo parseIdentityJsonString(
    const std::string& identityJsonStr,
    const std::string& fallbackPhotoKey) {
    if (identityJsonStr.empty() || identityJsonStr == "{}") {
        ParsedIdentityInfo out;
        out.path = fallbackPhotoKey;
        out.fileName = platform::fp_detail::extractFileNameUtf8(fallbackPhotoKey);
        return out;
    }
    try {
        const Json j = Json::parse(identityJsonStr);
        return parseIdentityJsonObject(j, fallbackPhotoKey);
    } catch (...) {
        ParsedIdentityInfo out;
        out.path = fallbackPhotoKey;
        out.fileName = platform::fp_detail::extractFileNameUtf8(fallbackPhotoKey);
        return out;
    }
}

inline Json buildIdentityJsonFromStamp(
    const platform::PhotoFileStamp& stamp,
    const std::string& photoKey,
    bool isWindows) {
    const std::string effectivePath = stamp.resolvedPath.empty() ? photoKey : stamp.resolvedPath;
    if (isWindows) {
        const int64_t modTicks = (stamp.winModifiedTicks != 0)
            ? stamp.winModifiedTicks
            : ((stamp.mtimeNs / 100LL) + platform::fp_detail::kDotNetTicksToUnixEpoch);
        const int64_t crtTicks = (stamp.winCreatedTicks != 0) ? stamp.winCreatedTicks : modTicks;
        Json j = {
            {"Path", photoKey.empty() ? effectivePath : photoKey},
            {"Length", stamp.fileSize},
            {"Modified", modTicks},
            {"Created", crtTicks},
        };
        if (!stamp.winFileId.empty()) {
            j["FileID"] = stamp.winFileId;
        }
        return j;
    }
    return Json{
        {"fileNumber", stamp.posixFileNumber},
        {"modified", unixNsToCfSeconds(stamp.mtimeNs)},
        {"path", photoKey.empty() ? effectivePath : photoKey},
        {"size", stamp.fileSize},
    };
}

// 文件号（Windows 为 FileID 与创建时间）作为同位置线索：仅当两边都有该线索且不同时才视为变化。
inline bool identityFileClueChanged(
    const ParsedIdentityInfo& stored,
    const ParsedIdentityInfo& current) noexcept {
    if (stored.isWindowsFormat || current.isWindowsFormat) {
        if (stored.hasWinCreated && current.hasWinCreated &&
            stored.winCreatedTicks != current.winCreatedTicks) {
            return true;
        }
        if (stored.hasWinFileId && current.hasWinFileId &&
            stored.winFileId != current.winFileId) {
            return true;
        }
        return false;
    }
    if (stored.hasPosixFileNumber && current.hasPosixFileNumber &&
        stored.posixFileNumber != current.posixFileNumber) {
        return true;
    }
    return false;
}

inline int64_t samePosTimeToleranceNs(
    bool recordHasFingerprint,
    bool linuxLegacyOneSecCompat) noexcept {
    if (!recordHasFingerprint && linuxLegacyOneSecCompat) {
        return kLinuxLegacySamePosTimeTolNs;
    }
    return kSamePosStrictTimeTolNs;
}

inline bool fileNamesEqualForPlatform(
    const std::string& a,
    const std::string& b,
    bool ignoreCase) {
    if (!ignoreCase) {
        return a == b;
    }
    return asciiLower(a) == asciiLower(b);
}

// 刷新记录身份时同步更新 unknown_slices.raw_bridge_slice 中内嵌的 identity/Identity，避免镜像或桥接读到旧身份。
inline std::string rewriteUnknownSlicesIdentity(
    const std::string& unknownSlicesJson,
    const Json& newIdentityObj) {
    if (unknownSlicesJson.empty() || unknownSlicesJson == "{}") {
        return unknownSlicesJson.empty() ? "{}" : unknownSlicesJson;
    }
    try {
        Json unk = Json::parse(unknownSlicesJson);
        if (!unk.is_object() || !unk.contains("raw_bridge_slice") || !unk.at("raw_bridge_slice").is_string()) {
            return unknownSlicesJson;
        }
        Json slice = Json::parse(unk.at("raw_bridge_slice").get<std::string>());
        if (!slice.is_object()) {
            return unknownSlicesJson;
        }
        if (slice.contains("Identity") || newIdentityObj.contains("Path")) {
            slice["Identity"] = newIdentityObj;
        } else if (slice.contains("identity") || newIdentityObj.contains("path")) {
            slice["identity"] = newIdentityObj;
        }
        unk["raw_bridge_slice"] = dumpCompactJson(slice);
        return dumpCompactJson(unk);
    } catch (...) {
        return unknownSlicesJson;
    }
}

inline Json recordEntryToPublicJson(const EditRecordEntry& entry) {
    Json idObj = Json::object();
    Json stObj = Json::object();
    Json unkObj = Json::object();
    if (!entry.identityJson.empty()) {
        try { idObj = Json::parse(entry.identityJson); } catch (...) {}
    }
    if (!entry.canonicalStateJson.empty()) {
        try { stObj = Json::parse(entry.canonicalStateJson); } catch (...) {}
    }
    if (!entry.unknownSlicesJson.empty()) {
        try { unkObj = Json::parse(entry.unknownSlicesJson); } catch (...) {}
    }
    return Json{
        {"photo_key", entry.photoKey},
        {"platform_kind", entry.platformKind},
        {"identity", std::move(idObj)},
        {"state", std::move(stObj)},
        {"unknown_slices", std::move(unkObj)},
        {"raw_unusable_blob", entry.rawUnusableBlob},
        {"is_unusable", entry.isUnusable},
        {"deleted_tombstone", entry.deletedTombstone},
        {"updated_at_ms", entry.updatedAtMs},
        {"source_kind", entry.sourceKind},
        {"source_note", entry.sourceNote},
        {"source_timestamp_ms", entry.sourceTimestampMs},
    };
}

}  // namespace sony2fuji::store
