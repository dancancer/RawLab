#include "pipeline/tether/sony_ptpip_session.h"

#include "base/sha256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <thread>

namespace sony2fuji::sony {
namespace {

static constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int base64CharValue(unsigned char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool decodeBase64Strict(const std::string& input, std::vector<uint8_t>& out) {
    out.clear();
    if (input.empty() || (input.size() % 4) != 0) return false;
    for (size_t i = 0; i < input.size(); i += 4) {
        int vals[4]{};
        int pad = 0;
        for (int j = 0; j < 4; ++j) {
            const unsigned char c = static_cast<unsigned char>(input[i + j]);
            if (c == '=') {
                if (i + 4 != input.size() || j < 2) return false;
                vals[j] = 0;
                ++pad;
            } else {
                if (pad > 0) return false;
                const int v = base64CharValue(c);
                if (v < 0) return false;
                vals[j] = v;
            }
        }
        const uint32_t triple = (static_cast<uint32_t>(vals[0]) << 18) |
                                (static_cast<uint32_t>(vals[1]) << 12) |
                                (static_cast<uint32_t>(vals[2]) << 6) |
                                static_cast<uint32_t>(vals[3]);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xFFu));
        if (pad < 2) out.push_back(static_cast<uint8_t>((triple >> 8) & 0xFFu));
        if (pad < 1) out.push_back(static_cast<uint8_t>(triple & 0xFFu));
    }
    return true;
}

std::string encodeBase64Unpadded(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i < len) {
        const uint32_t b0 = data[i++];
        const bool hasB1 = i < len;
        const uint32_t b1 = hasB1 ? data[i++] : 0;
        const bool hasB2 = i < len;
        const uint32_t b2 = hasB2 ? data[i++] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kBase64Alphabet[(triple >> 18) & 0x3Fu]);
        out.push_back(kBase64Alphabet[(triple >> 12) & 0x3Fu]);
        if (hasB1) out.push_back(kBase64Alphabet[(triple >> 6) & 0x3Fu]);
        if (hasB2) out.push_back(kBase64Alphabet[triple & 0x3Fu]);
    }
    return out;
}

bool hexToBytes32(const std::string& hex, std::array<uint8_t, 32>& out) noexcept {
    if (hex.size() != 64) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < 32; ++i) {
        const int hi = nibble(hex[2 * i]);
        const int lo = nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

uint32_t readLeU32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string kindFromFilename(const std::string& name) {
    auto dot = name.rfind('.');
    if (dot == std::string::npos) return "RAW";
    std::string ext = name.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == "jpg" || ext == "jpeg" || ext == "hif" || ext == "heif") return "JPEG";
    return "RAW";
}

bool hasOperation(const DeviceInfo& info, uint16_t op) noexcept {
    return std::find(info.operations.begin(), info.operations.end(), op) != info.operations.end();
}

bool isRemoteInitRetryCode(uint16_t code) noexcept {
    return code == 0x2002u || code == 0x2005u || code == 0x201eu;
}

uint64_t defaultClockMs() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace

// ============================================================================
// SSH Fingerprint & IPv4 Allowlist
// ============================================================================

std::optional<SshFingerprintResult> parseOpenSshPublicKeyFingerprint(const std::string& openSshPublicKey) {
    size_t i = 0;
    while (i < openSshPublicKey.size() && std::isspace(static_cast<unsigned char>(openSshPublicKey[i]))) ++i;
    size_t typeEnd = i;
    while (typeEnd < openSshPublicKey.size() && !std::isspace(static_cast<unsigned char>(openSshPublicKey[typeEnd]))) ++typeEnd;
    if (typeEnd == i) return std::nullopt;
    const std::string keyType = openSshPublicKey.substr(i, typeEnd - i);

    size_t b64Start = typeEnd;
    while (b64Start < openSshPublicKey.size() && std::isspace(static_cast<unsigned char>(openSshPublicKey[b64Start]))) ++b64Start;
    size_t b64End = b64Start;
    while (b64End < openSshPublicKey.size() && !std::isspace(static_cast<unsigned char>(openSshPublicKey[b64End]))) ++b64End;
    if (b64End == b64Start) return std::nullopt;

    std::vector<uint8_t> keyBlob;
    if (!decodeBase64Strict(openSshPublicKey.substr(b64Start, b64End - b64Start), keyBlob) || keyBlob.empty()) {
        return std::nullopt;
    }
    const std::string hex = sony2fuji::hash::sha256Bytes(keyBlob.data(), keyBlob.size());
    std::array<uint8_t, 32> rawDigest{};
    if (!hexToBytes32(hex, rawDigest)) return std::nullopt;
    return SshFingerprintResult{keyType, "SHA256:" + encodeBase64Unpadded(rawDigest.data(), rawDigest.size())};
}

std::optional<std::string> normalizeSshSha256Fingerprint(const std::string& value) {
    size_t b = 0;
    while (b < value.size() && std::isspace(static_cast<unsigned char>(value[b]))) ++b;
    size_t e = value.size();
    while (e > b && std::isspace(static_cast<unsigned char>(value[e - 1]))) --e;
    const std::string trimmed = value.substr(b, e - b);
    static constexpr const char kPrefix[] = "SHA256:";
    if (trimmed.rfind(kPrefix, 0) != 0) return std::nullopt;
    const std::string payload = trimmed.substr(7);
    if (payload.size() != 43 && payload.size() != 44) return std::nullopt;
    const std::string unpadded = payload.back() == '=' ? payload.substr(0, payload.size() - 1) : payload;
    if (unpadded.size() != 43) return std::nullopt;
    for (unsigned char c : unpadded) {
        if (std::isspace(c) || c == '-' || c == '_') return std::nullopt;
    }
    std::vector<uint8_t> decoded;
    if (!decodeBase64Strict(unpadded + "=", decoded) || decoded.size() != 32) return std::nullopt;
    const std::string canonical = encodeBase64Unpadded(decoded.data(), decoded.size());
    if (canonical != unpadded) return std::nullopt;
    return "SHA256:" + canonical;
}

bool constantTimeEquals(const std::string& lhs, const std::string& rhs) noexcept {
    if (lhs.size() != rhs.size()) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < lhs.size(); ++i) {
        diff |= static_cast<uint8_t>(lhs[i]) ^ static_cast<uint8_t>(rhs[i]);
    }
    return diff == 0;
}

bool isPermittedCameraHostIpv4(const std::string& host, bool allowLoopback) noexcept {
    if (allowLoopback && host == "127.0.0.1") return true;
    std::array<uint8_t, 4> octets{};
    size_t pos = 0;
    for (int idx = 0; idx < 4; ++idx) {
        const size_t dot = (idx < 3) ? host.find('.', pos) : host.size();
        if (dot == std::string::npos || dot == pos || dot - pos > 3) return false;
        int val = 0;
        for (size_t k = pos; k < dot; ++k) {
            const unsigned char c = static_cast<unsigned char>(host[k]);
            if (c < '0' || c > '9') return false;
            val = val * 10 + (c - '0');
        }
        if (val < 0 || val > 255) return false;
        octets[idx] = static_cast<uint8_t>(val);
        pos = dot + 1;
    }
    if (pos != host.size() + 1) return false;
    return octets[0] == 10u ||
           (octets[0] == 172u && octets[1] >= 16u && octets[1] <= 31u) ||
           (octets[0] == 192u && octets[1] == 168u) ||
           (octets[0] == 169u && octets[1] == 254u);
}

// ============================================================================
// Incremental Import & 3x64KiB Sampling
// ============================================================================

std::optional<int64_t> parseCaptureDateEpochMs(
    uint16_t format,
    uint32_t storage,
    const std::string& created) noexcept {
    if (format == 0 && storage == 0) {
        if (created.empty()) return std::nullopt;
        int64_t ms = 0;
        for (unsigned char c : created) {
            if (c < '0' || c > '9') return std::nullopt;
            if (ms > (4102444800000LL - 9) / 10) return std::nullopt;
            ms = ms * 10 + (c - '0');
        }
        if (ms < 946684800000LL || ms >= 4102444800000LL) return std::nullopt;
        return ms;
    }

    if (created.size() < 15 || created[8] != 'T') return std::nullopt;
    auto digit = [&](size_t i) -> int {
        const unsigned char c = static_cast<unsigned char>(created[i]);
        return (c >= '0' && c <= '9') ? static_cast<int>(c - '0') : -1;
    };
    auto two = [&](size_t i) -> int {
        const int a = digit(i);
        const int b = digit(i + 1);
        return (a >= 0 && b >= 0) ? (a * 10 + b) : -1;
    };
    const int yHi = two(0), yLo = two(2), month = two(4), day = two(6);
    const int hour = two(9), minute = two(11), second = two(13);
    if (yHi < 0 || yLo < 0 || month < 0 || day < 0 || hour < 0 || minute < 0 || second < 0) {
        return std::nullopt;
    }
    const int year = yHi * 100 + yLo;
    if (year < 2000 || year > 2099 || month < 1 || month > 12 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
        return std::nullopt;
    }
    int maxDay = 31;
    if (month == 2) {
        const bool isLeap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        maxDay = isLeap ? 29 : 28;
    } else if (month == 4 || month == 6 || month == 9 || month == 11) {
        maxDay = 30;
    }
    if (day < 1 || day > maxDay) return std::nullopt;

    const int y = year - (month <= 2 ? 1 : 0);
    const int era = y / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int days = era * 146097 + doe - 719468;
    const int64_t secs = static_cast<int64_t>(days) * 86400LL +
                         static_cast<int64_t>(hour) * 3600LL +
                         static_cast<int64_t>(minute) * 60LL +
                         static_cast<int64_t>(second);
    if (secs < 946684800LL || secs >= 4102444800LL) return std::nullopt;
    return secs * 1000LL;
}

std::optional<std::array<uint64_t, 3>> sampleOffsets(uint64_t sizeBytes) noexcept {
    if (sizeBytes < kSampleSegmentBytes * 3ULL) return std::nullopt;
    return std::array<uint64_t, 3>{
        0ULL,
        (sizeBytes - kSampleSegmentBytes) / 2ULL,
        sizeBytes - kSampleSegmentBytes,
    };
}

std::optional<int64_t> CameraAssetSnapshot::captureDateEpochMs() const noexcept {
    return parseCaptureDateEpochMs(format, storage, created);
}

std::string CameraAssetSnapshot::anchorKey() const {
    const std::string base = std::to_string(storage) + ":" + std::to_string(format) + ":" +
                             name + ":" + std::to_string(size) + ":" + created + ":" + modified;
    const uint32_t eff = effectiveSlot();
    return eff == 1u ? base : ("slot" + std::to_string(eff) + ":" + base);
}

std::string CameraAssetSnapshot::snapshotKey() const {
    return std::to_string(effectiveSlot()) + ":" + std::to_string(storage) + ":" +
           std::to_string(content) + ":" + std::to_string(file) + ":" + name + ":" + std::to_string(size);
}

CameraAssetSnapshot CameraAssetSnapshot::withoutLocator() const {
    CameraAssetSnapshot copy = *this;
    copy.content = 0;
    copy.file = 0;
    return copy;
}

Json CameraAssetSnapshot::toJson() const {
    return {
        {"content", content},
        {"file", file},
        {"storage", storage},
        {"format", format},
        {"name", name},
        {"size", size},
        {"created", created},
        {"modified", modified},
        {"slot", effectiveSlot()},
        {"kind", kind},
    };
}

CameraAssetSnapshot CameraAssetSnapshot::fromJson(const Json& j) {
    CameraAssetSnapshot s;
    s.content = j.value("content", 0u);
    s.file = j.value("file", 0u);
    s.storage = j.value("storage", 0u);
    s.format = static_cast<uint16_t>(j.value("format", 0u));
    s.name = j.value("name", std::string(""));
    s.size = j.value("size", uint64_t(0));
    s.created = j.value("created", std::string(""));
    s.modified = j.value("modified", std::string(""));
    s.slot = j.value("slot", 1u);
    s.kind = j.value("kind", kindFromFilename(s.name));
    return s;
}

Json CameraRemoteAsset::toJson() const {
    return {{"owner", owner}, {"snapshot", snapshot.toJson()}};
}

CameraRemoteAsset CameraRemoteAsset::fromJson(const Json& j) {
    CameraRemoteAsset a;
    a.owner = j.value("owner", std::string(""));
    a.snapshot = CameraAssetSnapshot::fromJson(j.at("snapshot"));
    return a;
}

std::optional<CameraImportBoundary> CameraImportBoundary::latestFrom(
    const std::vector<CameraAssetSnapshot>& assets,
    const std::set<uint32_t>& storage,
    const std::string& owner) {
    std::optional<int64_t> maxDate;
    for (const auto& a : assets) {
        if (auto d = a.captureDateEpochMs()) {
            if (!maxDate.has_value() || *d > *maxDate) maxDate = *d;
        }
    }
    if (!maxDate.has_value()) return std::nullopt;
    CameraImportBoundary b;
    b.dateMs = *maxDate;
    b.storage = storage;
    b.owner = owner;
    for (const auto& a : assets) {
        if (auto d = a.captureDateEpochMs(); d.has_value() && *d == *maxDate) {
            b.keys.insert(a.snapshotKey());
            b.anchors.insert(a.anchorKey());
        }
    }
    return b;
}

Json CameraImportBoundary::toJson() const {
    return {
        {"date_ms", dateMs},
        {"storage", storage},
        {"keys", keys},
        {"anchors", anchors},
        {"owner", owner},
    };
}

CameraImportBoundary CameraImportBoundary::fromJson(const Json& j) {
    CameraImportBoundary b;
    b.dateMs = j.value("date_ms", int64_t(0));
    b.owner = j.value("owner", std::string(""));
    if (j.contains("storage") && j.at("storage").is_array()) {
        for (const auto& v : j.at("storage")) b.storage.insert(v.get<uint32_t>());
    }
    if (j.contains("keys") && j.at("keys").is_array()) {
        for (const auto& v : j.at("keys")) b.keys.insert(v.get<std::string>());
    }
    if (j.contains("anchors") && j.at("anchors").is_array()) {
        for (const auto& v : j.at("anchors")) b.anchors.insert(v.get<std::string>());
    }
    return b;
}

Json IncrementalScanResult::toJson() const {
    Json arr = Json::array();
    for (const auto& a : assets) arr.push_back(a.toJson());
    Json nextB = Json::object();
    for (const auto& [k, b] : nextBoundaries) nextB[k] = b.toJson();
    return {
        {"assets", std::move(arr)},
        {"undated_count", undatedCount},
        {"start_ms", startMs},
        {"needs_cutoff_confirmation", needsCutoffConfirmation},
        {"next_boundaries", std::move(nextB)},
    };
}

IncrementalScanResult computeIncrementalScan(
    const std::vector<CameraRemoteAsset>& listedAssets,
    const std::map<std::string, CameraImportBoundary>& boundaries,
    int64_t cutoffMs,
    std::optional<int64_t> customCutoffMs,
    const std::vector<std::string>& allowedKinds,
    bool includeUndated,
    const std::set<std::string>& savedKeys,
    const std::set<std::string>& skippedKeys) {
    IncrementalScanResult res;
    const std::optional<std::string> owner = listedAssets.empty()
        ? std::nullopt : std::optional<std::string>(listedAssets.front().owner);
    std::set<uint32_t> storageSet;
    for (const auto& a : listedAssets) storageSet.insert(a.snapshot.storage);

    struct DatedAsset {
        CameraRemoteAsset asset;
        int64_t dateMs;
    };
    std::vector<DatedAsset> dated;
    std::vector<CameraRemoteAsset> undated;
    const std::set<std::string> kindSet(allowedKinds.begin(), allowedKinds.end());

    for (const auto& a : listedAssets) {
        const auto d = a.snapshot.captureDateEpochMs();
        if (d.has_value()) {
            dated.push_back({a, *d});
        } else if (kindSet.count(a.snapshot.kind) > 0 &&
                   savedKeys.count(a.snapshot.snapshotKey()) == 0 &&
                   skippedKeys.count(a.snapshot.snapshotKey()) == 0) {
            undated.push_back(a);
        }
    }
    res.undatedCount = undated.size();

    std::map<std::string, CameraImportBoundary> confirmed;
    for (const auto& kv : boundaries) {
        const auto& kind = kv.first;
        const auto& b = kv.second;
        if (owner.has_value() && b.owner == *owner && b.storage == storageSet) {
            const bool match = std::any_of(dated.begin(), dated.end(), [&](const DatedAsset& da) {
                return da.asset.snapshot.kind == kind &&
                       da.dateMs == b.dateMs &&
                       b.anchors.count(da.asset.snapshot.anchorKey()) > 0;
            });
            if (match) confirmed.emplace(kind, b);
        }
    }

    std::map<std::string, int64_t> starts;
    for (const auto& k : allowedKinds) {
        if (customCutoffMs.has_value()) starts[k] = *customCutoffMs;
        else if (auto it = confirmed.find(k); it != confirmed.end()) starts[k] = it->second.dateMs;
        else starts[k] = cutoffMs;
    }

    res.needsCutoffConfirmation = !customCutoffMs.has_value() && std::any_of(
        allowedKinds.begin(), allowedKinds.end(), [&](const std::string& k) {
            return boundaries.count(k) > 0 && confirmed.count(k) == 0;
        });

    if (res.needsCutoffConfirmation) {
        std::optional<int64_t> minB;
        for (const auto& k : allowedKinds) {
            if (auto it = boundaries.find(k); it != boundaries.end()) {
                if (!minB.has_value() || it->second.dateMs < *minB) minB = it->second.dateMs;
            }
        }
        res.startMs = minB.value_or(cutoffMs);
        return res;
    }

    if (!starts.empty()) {
        int64_t minS = starts.begin()->second;
        for (const auto& [_, v] : starts) minS = std::min(minS, v);
        res.startMs = minS;
    } else {
        res.startMs = cutoffMs;
    }

    auto afterConfirmedBoundary = [&](const CameraRemoteAsset& a, int64_t dateMs) -> bool {
        if (customCutoffMs.has_value()) return true;
        auto it = confirmed.find(a.snapshot.kind);
        if (it == confirmed.end()) return true;
        if (dateMs == it->second.dateMs && a.owner == it->second.owner) {
            return it->second.keys.count(a.snapshot.snapshotKey()) == 0;
        }
        return true;
    };

    std::vector<DatedAsset> eligible;
    for (const auto& da : dated) {
        auto sIt = starts.find(da.asset.snapshot.kind);
        if (sIt == starts.end()) continue;
        if (da.dateMs < sIt->second) continue;
        const std::string key = da.asset.snapshot.snapshotKey();
        if (savedKeys.count(key) > 0 || skippedKeys.count(key) > 0) continue;
        if (!afterConfirmedBoundary(da.asset, da.dateMs)) continue;
        eligible.push_back(da);
    }

    std::sort(eligible.begin(), eligible.end(), [](const DatedAsset& a, const DatedAsset& b) {
        if (a.dateMs != b.dateMs) return a.dateMs < b.dateMs;
        return a.asset.snapshot.snapshotKey() < b.asset.snapshot.snapshotKey();
    });

    for (const auto& da : eligible) res.assets.push_back(da.asset);
    if (includeUndated) {
        res.assets.insert(res.assets.end(), undated.begin(), undated.end());
    }

    if (owner.has_value()) {
        std::map<std::string, std::vector<CameraAssetSnapshot>> selectedByKind;
        for (const auto& da : eligible) {
            selectedByKind[da.asset.snapshot.kind].push_back(da.asset.snapshot);
        }
        for (const auto& [kind, selected] : selectedByKind) {
            if (customCutoffMs.has_value() && confirmed.count(kind) > 0) continue;
            const int64_t kindStart = starts.count(kind) ? starts.at(kind) : cutoffMs;
            std::optional<int64_t> skippedDate;
            for (const auto& da : dated) {
                if (da.asset.snapshot.kind == kind && da.dateMs >= kindStart &&
                    skippedKeys.count(da.asset.snapshot.snapshotKey()) > 0 &&
                    afterConfirmedBoundary(da.asset, da.dateMs)) {
                    if (!skippedDate.has_value() || da.dateMs < *skippedDate) skippedDate = da.dateMs;
                }
            }
            if (skippedDate.has_value()) {
                std::set<std::string> selectedKeys;
                for (const auto& s : selected) selectedKeys.insert(s.snapshotKey());
                std::vector<CameraAssetSnapshot> safe;
                for (const auto& da : dated) {
                    const std::string k = da.asset.snapshot.snapshotKey();
                    if (da.asset.snapshot.kind == kind && da.dateMs >= kindStart && da.dateMs <= *skippedDate &&
                        skippedKeys.count(k) == 0) {
                        const bool inConfirmed = !customCutoffMs.has_value() && confirmed.count(kind) > 0 &&
                            confirmed.at(kind).dateMs == da.dateMs && confirmed.at(kind).keys.count(k) > 0;
                        if (selectedKeys.count(k) > 0 || savedKeys.count(k) > 0 || inConfirmed) {
                            safe.push_back(da.asset.snapshot);
                        }
                    }
                }
                if (auto nextB = CameraImportBoundary::latestFrom(safe, storageSet, *owner)) {
                    res.nextBoundaries[kind] = std::move(*nextB);
                } else if (confirmed.count(kind) > 0) {
                    res.nextBoundaries[kind] = confirmed.at(kind);
                }
            } else {
                if (auto nextB = CameraImportBoundary::latestFrom(selected, storageSet, *owner)) {
                    res.nextBoundaries[kind] = std::move(*nextB);
                }
            }
        }
    }
    return res;
}

std::map<std::string, CameraRemoteAsset> bindTransferJobToListing(
    const std::string& originalListingOwner,
    const std::vector<BindListingItem>& items,
    const std::vector<CameraRemoteAsset>& assets) {
    std::map<std::string, CameraRemoteAsset> result;
    if (assets.empty()) return result;
    const std::string& owner = assets.front().owner;

    auto exactKey = [](const CameraAssetSnapshot& s) {
        return std::to_string(s.content) + ":" + std::to_string(s.file) + ":" +
               std::to_string(s.storage) + ":" + std::to_string(s.format) + ":" +
               s.name + ":" + std::to_string(s.size) + ":" + s.created + ":" +
               s.modified + ":" + std::to_string(s.effectiveSlot());
    };
    auto noLocKey = [](const CameraAssetSnapshot& s) {
        return std::to_string(s.storage) + ":" + std::to_string(s.format) + ":" +
               s.name + ":" + std::to_string(s.size) + ":" + s.created + ":" +
               s.modified + ":" + std::to_string(s.effectiveSlot());
    };

    if (originalListingOwner == owner) {
        std::map<std::string, std::vector<CameraRemoteAsset>> exact;
        for (const auto& a : assets) exact[exactKey(a.snapshot)].push_back(a);
        for (const auto& item : items) {
            auto it = exact.find(exactKey(item.asset));
            if (it != exact.end() && it->second.size() == 1) {
                result.emplace(item.itemId, it->second.front());
            }
        }
        return result;
    }

    std::map<std::string, std::vector<BindListingItem>> stored;
    for (const auto& item : items) stored[noLocKey(item.asset)].push_back(item);
    std::map<std::string, std::vector<CameraRemoteAsset>> listed;
    for (const auto& a : assets) listed[noLocKey(a.snapshot)].push_back(a);

    for (const auto& [key, origs] : stored) {
        if (origs.size() != 1 || !origs.front().sourceDigest.has_value() || origs.front().sourceDigest->empty()) {
            continue;
        }
        auto it = listed.find(key);
        if (it != listed.end() && it->second.size() == 1) {
            result.emplace(origs.front().itemId, it->second.front());
        }
    }
    return result;
}

// ============================================================================
// Sans-I/O PTP/IP Session State Machine
// ============================================================================

PtpipSessionMachine::PtpipSessionMachine(
    SessionPurpose purpose,
    const std::array<uint8_t, 16>& clientGuid,
    std::string clientName,
    std::string ownerId)
    : purpose_(purpose),
      clientGuid_(clientGuid),
      clientName_(std::move(clientName)),
      ownerId_(std::move(ownerId)) {}

void PtpipSessionMachine::setError(const std::string& msg, uint16_t respCode) {
    lastError_ = msg;
    lastResponseCode_ = respCode;
    phase_ = Phase::Error;
    cmdOpState_ = OpState::Inactive;
}

bool PtpipSessionMachine::startRawCmdPacket(const std::vector<uint8_t>& pkt, uint64_t replyBudget) {
    cmdOutBuf_.insert(cmdOutBuf_.end(), pkt.begin(), pkt.end());
    cmdOpState_ = OpState::SendPending;
    currentHeaderBudget_ = replyBudget;
    opExpectedBytes_.reset();
    opReceivedBytes_ = 0;
    opDataEnded_ = false;
    opData_.clear();
    return true;
}

bool PtpipSessionMachine::startRawEvtPacket(const std::vector<uint8_t>& pkt) {
    evtOutBuf_.insert(evtOutBuf_.end(), pkt.begin(), pkt.end());
    return true;
}

bool PtpipSessionMachine::startOp(
    uint16_t opCode,
    const std::vector<uint32_t>& params,
    bool requiresData,
    uint64_t limit) {
    if (opCode == 0x1002u) {
        transactionId_ = 0;
    } else {
        if (transactionId_ == UINT32_MAX) {
            setError("Transaction limit reached");
            return false;
        }
        ++transactionId_;
    }
    currentOpCode_ = opCode;
    currentOpTid_ = transactionId_;
    currentOpRequiresData_ = requiresData;
    currentOpLimit_ = limit;

    std::vector<uint8_t> pkt;
    const sony2fuji_status st = buildOpRequest(
        1u, opCode, currentOpTid_,
        params.empty() ? nullptr : params.data(),
        static_cast<uint32_t>(params.size()),
        pkt);
    if (st != SONY2FUJI_STATUS_OK) {
        setError("Failed building PTP/IP op request");
        return false;
    }
    return startRawCmdPacket(pkt, std::max<uint64_t>(4096u, limit + 4u));
}

bool PtpipSessionMachine::beginHandshake(uint64_t nowMs) {
    (void)nowMs;
    std::vector<uint8_t> pkt;
    if (buildInitCommand(clientGuid_.data(), clientName_, 0x10000u, pkt) != SONY2FUJI_STATUS_OK) {
        setError("Failed building InitCmd");
        return false;
    }
    workflow_ = Workflow::Handshake;
    phase_ = Phase::WaitInitCmdAck;
    evtOpened_ = false;
    remoteReady_ = false;
    contentsEntered_ = false;
    lastError_.clear();
    lastResponseCode_ = 0;
    return startRawCmdPacket(pkt, 4096u);
}

bool PtpipSessionMachine::beginKeepAlive() {
    if (phase_ != Phase::Done && phase_ != Phase::Idle) {
        setError("Session busy");
        return false;
    }
    workflow_ = Workflow::KeepAlive;
    phase_ = Phase::WaitKeepAliveDeviceInfo;
    lastError_.clear();
    lastResponseCode_ = 0;
    return startOp(0x1001u, {}, true, 1u << 20);
}

bool PtpipSessionMachine::beginListAssets() {
    if (phase_ != Phase::Done && phase_ != Phase::Idle) {
        setError("Session busy");
        return false;
    }
    listedAssets_.clear();
    seenAssetKeys_.clear();
    legacyStorages_.clear();
    legacyStorageIndex_ = 0;
    legacyHandles_.clear();
    seenLegacyHandles_.clear();
    legacyHandleIndex_ = 0;
    currentSlot_ = 1;
    mobileCursor_ = 0;
    mobilePages_ = 0;
    slot1MaybeNonEmpty_ = false;
    retryListOnRemoteInit_ = true;
    lastError_.clear();
    lastResponseCode_ = 0;

    if (family_ == ContentsFamily::Mobile) {
        workflow_ = Workflow::ListAssets;
        if (hasOperation(deviceInfo_, 0x923bu)) {
            phase_ = Phase::WaitSlot1Probe;
            return startOp(0x923bu, {1u}, true, kSlotDatesLimit);
        }
        phase_ = Phase::WaitSlot1Page;
        return startNextMobilePage();
    }
    if (family_ == ContentsFamily::Legacy) {
        if (!contentsEntered_) {
            setError("Legacy contents mode not entered");
            return false;
        }
        workflow_ = Workflow::ListAssets;
        phase_ = Phase::WaitLegacyStorages;
        return startOp(0x1004u, {}, true, 4096u);
    }
    setError("Original photo browsing is unavailable");
    return false;
}

bool PtpipSessionMachine::beginPreview(uint32_t content, uint32_t file, uint32_t slot, bool large) {
    if (phase_ != Phase::Done && phase_ != Phase::Idle) {
        setError("Session busy");
        return false;
    }
    targetContent_ = content;
    targetFile_ = file;
    targetSlot_ = slot == 0 ? 1u : slot;
    previewLarge_ = large;
    workflow_ = Workflow::Preview;
    phase_ = Phase::WaitPreviewData;
    lastError_.clear();
    lastResponseCode_ = 0;

    if (family_ == ContentsFamily::Mobile) {
        if (!hasOperation(deviceInfo_, 0x923eu)) {
            setError("Camera previews are unavailable");
            return false;
        }
        return startOp(0x923eu,
            {targetContent_, (targetSlot_ << 24) | targetFile_, previewLarge_ ? 2u : 1u},
            true,
            previewLarge_ ? (8ULL << 20) : (2ULL << 20));
    }
    if (!contentsEntered_ || !hasOperation(deviceInfo_, 0x100au)) {
        setError("Camera thumbnails are unavailable");
        return false;
    }
    return startOp(0x100au, {targetContent_}, true, 2ULL << 20);
}

bool PtpipSessionMachine::beginDownload(uint32_t content, uint32_t file, uint32_t slot, uint64_t sizeBytes) {
    if (phase_ != Phase::Done && phase_ != Phase::Idle) {
        setError("Session busy");
        return false;
    }
    if (sizeBytes == 0 || sizeBytes > (1ULL << 30)) {
        setError("Original size out of transfer budget");
        return false;
    }
    targetContent_ = content;
    targetFile_ = file;
    targetSlot_ = slot == 0 ? 1u : slot;
    downloadTotalSize_ = sizeBytes;
    downloadReceived_ = 0;
    expectedChunkBytes_ = 0;
    downloadBuffer_.clear();
    workflow_ = Workflow::Download;
    phase_ = Phase::WaitDownloadChunk;
    lastError_.clear();
    lastResponseCode_ = 0;

    if (family_ == ContentsFamily::Mobile) {
        return startNextDownloadChunk();
    }
    if (!contentsEntered_) {
        setError("Legacy contents mode not entered");
        return false;
    }
    return startOp(0x1009u, {targetContent_}, true, downloadTotalSize_);
}

bool PtpipSessionMachine::beginFinish() {
    if (contentsEntered_) {
        workflow_ = Workflow::Finish;
        phase_ = Phase::WaitFinishExit;
        return startOp(0x9212u, {2u, 0u, 1u}, false, 0);
    }
    workflow_ = Workflow::Finish;
    phase_ = Phase::Done;
    return true;
}

bool PtpipSessionMachine::startNextDownloadChunk() {
    const uint64_t rem = downloadTotalSize_ - downloadReceived_;
    const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(3ULL << 20, rem));
    expectedChunkBytes_ = count;
    return startOp(0x923du,
        {targetContent_, (targetSlot_ << 24) | targetFile_,
         static_cast<uint32_t>(downloadReceived_ & 0xffffffffULL),
         static_cast<uint32_t>(downloadReceived_ >> 32),
         count},
        true, count);
}

bool PtpipSessionMachine::startNextMobilePage() {
    if (mobilePages_ >= kMaximumMobilePages) {
        setError("Photo limit exceeded");
        return false;
    }
    ++mobilePages_;
    return startOp(0x923cu,
        {static_cast<uint32_t>(mobileCursor_ & 0xffffffffULL),
         static_cast<uint32_t>(mobileCursor_ >> 32),
         100u, currentSlot_, 0u},
        true, kPtpipDataLimit);
}

bool PtpipSessionMachine::startNextLegacyHandles() {
    if (legacyStorageIndex_ >= legacyStorages_.size()) {
        legacyHandleIndex_ = 0;
        return startNextLegacyObject();
    }
    phase_ = Phase::WaitLegacyHandles;
    return startOp(0x1007u, {legacyStorages_[legacyStorageIndex_], 0u, 0u}, true, kPtpipDataLimit);
}

bool PtpipSessionMachine::startNextLegacyObject() {
    if (legacyHandleIndex_ >= legacyHandles_.size()) {
        phase_ = Phase::Done;
        return true;
    }
    phase_ = Phase::WaitLegacyObject;
    return startOp(0x1008u, {legacyHandles_[legacyHandleIndex_]}, true, 4096u);
}

bool PtpipSessionMachine::startRemoteInit(uint64_t nowMs, Phase returnPhase) {
    (void)nowMs;
    if (!hasOperation(deviceInfo_, 0x9201u) || !hasOperation(deviceInfo_, 0x9202u) ||
        !hasOperation(deviceInfo_, 0x9209u)) {
        setError("Remote shooting protocol is unavailable");
        return false;
    }
    returnAfterRemoteInit_ = returnPhase;
    remoteRetryCount_ = 0;
    phase_ = Phase::WaitRemoteMode1;
    return startOp(0x9201u, {1u, 0u, 0u}, false, 65536u);
}

std::vector<uint8_t> PtpipSessionMachine::takeCmdOutgoing() {
    auto out = std::move(cmdOutBuf_);
    cmdOutBuf_.clear();
    if (cmdOpState_ == OpState::SendPending && out.size() > 0) {
        cmdOpState_ = OpState::ReadPacketHeader;
    }
    return out;
}

std::vector<uint8_t> PtpipSessionMachine::takeEvtOutgoing() {
    auto out = std::move(evtOutBuf_);
    evtOutBuf_.clear();
    return out;
}

bool PtpipSessionMachine::notifyEvtOpened() {
    if (phase_ != Phase::WaitOpenEvt) return false;
    evtOpened_ = true;
    std::vector<uint8_t> pkt;
    if (buildInitEvent(connectionNumber_, pkt) != SONY2FUJI_STATUS_OK) {
        setError("Failed building InitEvt");
        return false;
    }
    phase_ = Phase::WaitInitEvtAck;
    return startRawEvtPacket(pkt);
}

bool PtpipSessionMachine::feedCmdBytes(const uint8_t* data, size_t len) {
    if (!data && len > 0) return false;
    cmdInBuf_.insert(cmdInBuf_.end(), data, data + len);
    return true;
}

bool PtpipSessionMachine::feedEvtBytes(
    const uint8_t* data,
    size_t len,
    std::optional<uint16_t>& outEventCode) {
    outEventCode.reset();
    if (!data && len > 0) return false;
    evtInBuf_.insert(evtInBuf_.end(), data, data + len);

    if (phase_ == Phase::WaitInitEvtAck) {
        if (evtInBuf_.size() < 8) return true;
        sony2fuji_sony_ptpip_header hdr{};
        if (parsePtpipHeader(evtInBuf_.data(), 8, 4096u, hdr) != SONY2FUJI_STATUS_OK) {
            setError("Invalid PTP/IP event init header");
            return false;
        }
        if (evtInBuf_.size() < 8 + hdr.payload_size) return true;
        const bool ok = (hdr.packet_type == 4u && hdr.payload_size == 0u);
        evtInBuf_.erase(evtInBuf_.begin(), evtInBuf_.begin() + 8 + hdr.payload_size);
        if (!ok) {
            setError("PTP/IP event initialization rejected");
            return false;
        }
        phase_ = Phase::WaitDeviceInfo;
        return startOp(0x1001u, {}, true, 1u << 20);
    }

    while (evtInBuf_.size() >= 8) {
        sony2fuji_sony_ptpip_header hdr{};
        if (parsePtpipHeader(evtInBuf_.data(), 8, 4096u, hdr) != SONY2FUJI_STATUS_OK) {
            setError("Invalid PTP/IP event header");
            return false;
        }
        if (evtInBuf_.size() < 8 + hdr.payload_size) break;
        const uint8_t* payload = evtInBuf_.data() + 8;
        if (hdr.packet_type == 13u && hdr.payload_size == 0u) {
            std::vector<uint8_t> resp;
            if (buildProbeResponse(resp) == SONY2FUJI_STATUS_OK) {
                startRawEvtPacket(resp);
            }
        } else if (hdr.packet_type == 8u) {
            sony2fuji_sony_ptpip_event evt{};
            if (parseEvent(payload, hdr.payload_size, evt) != SONY2FUJI_STATUS_OK) {
                setError("Invalid PTP event");
                return false;
            }
            outEventCode = evt.event_code;
        } else {
            setError("Unexpected PTP event packet");
            return false;
        }
        evtInBuf_.erase(evtInBuf_.begin(), evtInBuf_.begin() + 8 + hdr.payload_size);
    }
    return true;
}

size_t PtpipSessionMachine::neededCmdBytes() const noexcept {
    if (cmdOpState_ == OpState::ReadPacketHeader) {
        return cmdInBuf_.size() >= 8 ? 0 : (8 - cmdInBuf_.size());
    }
    if (cmdOpState_ == OpState::ReadPacketPayload) {
        const size_t total = 8 + currentHeaderSize_;
        return cmdInBuf_.size() >= total ? 0 : (total - cmdInBuf_.size());
    }
    return 0;
}

size_t PtpipSessionMachine::neededEvtBytes() const noexcept {
    if (phase_ == Phase::WaitInitEvtAck) {
        if (evtInBuf_.size() < 8) return 8 - evtInBuf_.size();
        sony2fuji_sony_ptpip_header hdr{};
        if (parsePtpipHeader(evtInBuf_.data(), 8, 4096u, hdr) == SONY2FUJI_STATUS_OK) {
            const size_t total = 8 + hdr.payload_size;
            return evtInBuf_.size() >= total ? 0 : (total - evtInBuf_.size());
        }
    }
    return 0;
}

bool PtpipSessionMachine::pumpCmdPacket(bool& outCompleted, bool& outPtpError, uint16_t& outRespCode) {
    outCompleted = false;
    outPtpError = false;
    outRespCode = 0;

    while (true) {
        if (cmdOpState_ == OpState::ReadPacketHeader) {
            if (cmdInBuf_.size() < 8) return false;
            sony2fuji_sony_ptpip_header hdr{};
            if (parsePtpipHeader(cmdInBuf_.data(), 8, currentHeaderBudget_, hdr) != SONY2FUJI_STATUS_OK) {
                setError("Invalid PTP/IP packet header");
                return false;
            }
            currentHeaderType_ = hdr.packet_type;
            currentHeaderSize_ = hdr.payload_size;
            cmdOpState_ = OpState::ReadPacketPayload;
        }

        if (cmdOpState_ == OpState::ReadPacketPayload) {
            if (cmdInBuf_.size() < 8 + currentHeaderSize_) return false;
            std::vector<uint8_t> payload(
                cmdInBuf_.begin() + 8,
                cmdInBuf_.begin() + 8 + currentHeaderSize_);
            cmdInBuf_.erase(cmdInBuf_.begin(), cmdInBuf_.begin() + 8 + currentHeaderSize_);

            if (phase_ == Phase::WaitInitCmdAck) {
                if (currentHeaderType_ != 2u ||
                    parseInitCmdAck(payload.data(), payload.size(), connectionNumber_) != SONY2FUJI_STATUS_OK) {
                    setError("PTP/IP command initialization rejected");
                    return false;
                }
                cmdOpState_ = OpState::Inactive;
                outCompleted = true;
                return true;
            }

            if (currentHeaderType_ == 13u && currentHeaderSize_ == 0u) {
                std::vector<uint8_t> resp;
                if (buildProbeResponse(resp) == SONY2FUJI_STATUS_OK) {
                    cmdOutBuf_.insert(cmdOutBuf_.end(), resp.begin(), resp.end());
                    cmdOpState_ = OpState::SendPending;
                    return false;
                }
            } else if (currentHeaderType_ == 9u) {
                if (opExpectedBytes_.has_value()) {
                    setError("Duplicate PTP start data");
                    return false;
                }
                sony2fuji_sony_ptpip_start_data sd{};
                if (parseStartData(payload.data(), payload.size(), sd) != SONY2FUJI_STATUS_OK) {
                    setError("Invalid PTP start data");
                    return false;
                }
                if (sd.transaction_id != currentOpTid_) {
                    setError("PTP start transaction mismatch");
                    return false;
                }
                if (sd.total_bytes > currentOpLimit_) {
                    setError("PTP data exceeds budget");
                    return false;
                }
                opExpectedBytes_ = sd.total_bytes;
                cmdOpState_ = OpState::ReadPacketHeader;
                continue;
            } else if (currentHeaderType_ == 10u || currentHeaderType_ == 12u) {
                if (!opExpectedBytes_.has_value() || opDataEnded_ || payload.size() < 4) {
                    setError("Unexpected PTP data");
                    return false;
                }
                const uint32_t tid = readLeU32(payload.data());
                if (tid != currentOpTid_) {
                    setError("PTP data transaction mismatch");
                    return false;
                }
                const size_t chunkLen = payload.size() - 4;
                if (chunkLen > *opExpectedBytes_ - opReceivedBytes_) {
                    setError("PTP data exceeds declared length");
                    return false;
                }
                opData_.insert(opData_.end(), payload.begin() + 4, payload.end());
                opReceivedBytes_ += chunkLen;
                if (currentHeaderType_ == 12u) {
                    if (opReceivedBytes_ != *opExpectedBytes_) {
                        setError("Incomplete camera data");
                        return false;
                    }
                    opDataEnded_ = true;
                }
                cmdOpState_ = OpState::ReadPacketHeader;
                continue;
            } else if (currentHeaderType_ == 7u) {
                sony2fuji_sony_ptpip_response resp{};
                if (parseResponse(payload.data(), payload.size(), resp) != SONY2FUJI_STATUS_OK) {
                    setError("Invalid PTP response");
                    return false;
                }
                if (resp.transaction_id != currentOpTid_ || (opExpectedBytes_.has_value() && !opDataEnded_)) {
                    setError("PTP response transaction mismatch");
                    return false;
                }
                cmdOpState_ = OpState::Inactive;
                if (resp.response_code != 0x2001u) {
                    outCompleted = true;
                    outPtpError = true;
                    outRespCode = resp.response_code;
                    return true;
                }
                if (currentOpRequiresData_ && !opDataEnded_) {
                    setError("Required camera data missing");
                    return false;
                }
                lastData_ = std::move(opData_);
                outCompleted = true;
                return true;
            } else {
                setError("Unexpected PTP/IP packet");
                return false;
            }
        }
        return false;
    }
}

void PtpipSessionMachine::advanceAfterOpPtpError(uint16_t respCode, uint64_t nowMs) {
    if (phase_ == Phase::WaitSlot1Probe && currentOpCode_ == 0x923bu) {
        if (respCode == 0x201du || respCode == 0x2013u) {
            currentSlot_ = 2;
            phase_ = Phase::WaitSlot2Probe;
            (void)startOp(0x923bu, {2u}, true, kSlotDatesLimit);
            return;
        }
        if (retryListOnRemoteInit_ && purpose_ == SessionPurpose::Importing && !remoteReady_ &&
            isRemoteInitRetryCode(respCode) &&
            hasOperation(deviceInfo_, 0x9201u) && hasOperation(deviceInfo_, 0x9202u) &&
            hasOperation(deviceInfo_, 0x9209u)) {
            retryListOnRemoteInit_ = false;
            (void)startRemoteInit(nowMs, Phase::WaitSlot1Probe);
            return;
        }
        if (isRemoteInitRetryCode(respCode)) {
            setError("PTP response error", respCode);
            return;
        }
        slot1MaybeNonEmpty_ = true;
        currentSlot_ = 1;
        mobileCursor_ = 0;
        phase_ = Phase::WaitSlot1Page;
        (void)startNextMobilePage();
        return;
    }
    if (phase_ == Phase::WaitSlot2Probe && currentOpCode_ == 0x923bu) {
        phase_ = Phase::Done;
        return;
    }
    if ((phase_ == Phase::WaitSlot1Page || phase_ == Phase::WaitSlot2Page) &&
        currentOpCode_ == 0x923cu &&
        retryListOnRemoteInit_ && purpose_ == SessionPurpose::Importing && !remoteReady_ &&
        isRemoteInitRetryCode(respCode) &&
        hasOperation(deviceInfo_, 0x9201u) && hasOperation(deviceInfo_, 0x9202u) &&
        hasOperation(deviceInfo_, 0x9209u)) {
        retryListOnRemoteInit_ = false;
        listedAssets_.clear();
        seenAssetKeys_.clear();
        mobileCursor_ = 0;
        mobilePages_ = 0;
        currentSlot_ = 1;
        (void)startRemoteInit(nowMs, Phase::WaitSlot1Probe);
        return;
    }
    setError("PTP response error", respCode);
}

void PtpipSessionMachine::advanceAfterOpSuccess(uint64_t nowMs) {
    switch (phase_) {
        case Phase::WaitInitCmdAck:
            phase_ = Phase::WaitOpenEvt;
            break;
        case Phase::WaitDeviceInfo: {
            if (parseDeviceInfo(lastData_.data(), lastData_.size(), deviceInfo_) != SONY2FUJI_STATUS_OK) {
                setError("Invalid device info");
                return;
            }
            const bool supportsMobile = hasOperation(deviceInfo_, 0x923cu) && hasOperation(deviceInfo_, 0x923du);
            const bool supportsLegacy = hasOperation(deviceInfo_, 0x9212u) &&
                hasOperation(deviceInfo_, 0x1004u) && hasOperation(deviceInfo_, 0x1007u) &&
                hasOperation(deviceInfo_, 0x1008u) && hasOperation(deviceInfo_, 0x1009u);
            family_ = supportsMobile ? ContentsFamily::Mobile
                : supportsLegacy ? ContentsFamily::Legacy : ContentsFamily::Unknown;
            if (!hasOperation(deviceInfo_, 0x1002u)) {
                setError("Camera session operation is unavailable");
                return;
            }
            phase_ = Phase::WaitOpenSession;
            (void)startOp(0x1002u, {1u}, false, 0);
            break;
        }
        case Phase::WaitOpenSession:
            if (purpose_ == SessionPurpose::Tethering || family_ == ContentsFamily::Legacy) {
                (void)startRemoteInit(nowMs, Phase::Idle);
                return;
            }
            if (purpose_ == SessionPurpose::Importing && family_ == ContentsFamily::Unknown) {
                setError("Original photo browsing is unavailable in this camera mode");
                return;
            }
            phase_ = Phase::Done;
            break;
        case Phase::WaitRemoteMode1:
            phase_ = Phase::WaitRemoteMode2;
            (void)startOp(0x9201u, {2u, 0u, 0u}, false, 65536u);
            break;
        case Phase::WaitRemoteMode2:
            phase_ = Phase::WaitRemoteDescriptor;
            (void)startOp(0x9202u, {0x12cu, 1u}, true, 65536u);
            break;
        case Phase::WaitRemoteDescriptor: {
            bool initialized = false;
            if (!lastData_.empty()) {
                RemoteDescriptor desc;
                if (parseRemoteDescriptor(lastData_.data(), lastData_.size(), desc) != SONY2FUJI_STATUS_OK) {
                    setError("Invalid Sony remote descriptor");
                    return;
                }
                remoteDesc_ = std::move(desc);
                initialized = (!remoteDesc_.properties.empty() || !remoteDesc_.controls.empty());
            }
            if (initialized) {
                phase_ = Phase::WaitRemoteMode3;
                (void)startOp(0x9201u, {3u, 0u, 0u}, false, 65536u);
                return;
            }
            ++remoteRetryCount_;
            if (remoteRetryCount_ >= 20) {
                setError("Remote descriptor timeout");
                return;
            }
            sleepUntilMs_ = nowMs + 100ULL;
            pendingSleepMs_ = 100u;
            phase_ = Phase::SleepRemoteRetry;
            break;
        }
        case Phase::WaitRemoteMode3:
            remoteReady_ = true;
            remoteReadyAtMs_ = nowMs;
            if (returnAfterRemoteInit_ == Phase::WaitSlot1Probe) {
                returnAfterRemoteInit_ = Phase::Idle;
                if (hasOperation(deviceInfo_, 0x923bu)) {
                    phase_ = Phase::WaitSlot1Probe;
                    (void)startOp(0x923bu, {1u}, true, kSlotDatesLimit);
                } else {
                    phase_ = Phase::WaitSlot1Page;
                    (void)startNextMobilePage();
                }
                return;
            }
            if (purpose_ == SessionPurpose::Tethering && family_ == ContentsFamily::Legacy) {
                sleepUntilMs_ = nowMs + 3500ULL;
                pendingSleepMs_ = 3500u;
                phase_ = Phase::SleepTetherLegacySettle;
                return;
            }
            if (purpose_ == SessionPurpose::Importing && family_ == ContentsFamily::Legacy) {
                sleepUntilMs_ = nowMs + 3500ULL;
                pendingSleepMs_ = 3500u;
                phase_ = Phase::SleepEnterContentsSettle;
                return;
            }
            phase_ = Phase::Done;
            break;
        case Phase::WaitEnterContents:
            contentsEntered_ = true;
            storagePollCount_ = 0;
            phase_ = Phase::WaitStoragePoll;
            (void)startOp(0x1004u, {}, true, 4096u);
            break;
        case Phase::WaitStoragePoll: {
            if (lastData_.size() < 4) {
                setError("Invalid camera storage list");
                return;
            }
            const uint32_t count = readLeU32(lastData_.data());
            if (count > 32u || lastData_.size() != 4u + static_cast<size_t>(count) * 4u) {
                setError("Invalid camera storage list");
                return;
            }
            if (count > 0) {
                phase_ = Phase::Done;
                return;
            }
            ++storagePollCount_;
            if (storagePollCount_ >= 20) {
                setError("Camera card is not available");
                return;
            }
            sleepUntilMs_ = nowMs + 250ULL;
            pendingSleepMs_ = 250u;
            phase_ = Phase::SleepStoragePollRetry;
            break;
        }
        case Phase::WaitKeepAliveDeviceInfo:
            phase_ = Phase::Done;
            break;
        case Phase::WaitSlot1Probe: {
            uint32_t count = 0;
            if (parseSlotPhotoCount(lastData_.data(), lastData_.size(), count) != SONY2FUJI_STATUS_OK) {
                setError("Invalid slot photo count");
                return;
            }
            if (count > 0) {
                currentSlot_ = 1;
                mobileCursor_ = 0;
                phase_ = Phase::WaitSlot1Page;
                (void)startNextMobilePage();
            } else {
                currentSlot_ = 2;
                phase_ = Phase::WaitSlot2Probe;
                (void)startOp(0x923bu, {2u}, true, kSlotDatesLimit);
            }
            break;
        }
        case Phase::WaitSlot2Probe: {
            uint32_t count = 0;
            if (parseSlotPhotoCount(lastData_.data(), lastData_.size(), count) != SONY2FUJI_STATUS_OK) {
                setError("Invalid slot photo count");
                return;
            }
            if (count > 0) {
                currentSlot_ = 2;
                mobileCursor_ = 0;
                phase_ = Phase::WaitSlot2Page;
                (void)startNextMobilePage();
            } else {
                phase_ = Phase::Done;
            }
            break;
        }
        case Phase::WaitSlot1Page:
        case Phase::WaitSlot2Page: {
            MobilePage page;
            if (parseMobilePage(lastData_.data(), lastData_.size(), page) != SONY2FUJI_STATUS_OK) {
                setError("Invalid mobile page");
                return;
            }
            for (const auto& a : page.assets) {
                CameraAssetSnapshot snap;
                snap.content = a.info.content;
                snap.file = a.info.file;
                snap.storage = 0;
                snap.format = 0;
                snap.name = a.name;
                snap.size = a.info.size;
                snap.created = std::to_string(a.info.created);
                snap.modified = snap.created;
                snap.slot = currentSlot_;
                snap.kind = kindFromFilename(a.name);
                if (seenAssetKeys_.insert(snap.snapshotKey()).second) {
                    listedAssets_.push_back(CameraRemoteAsset{ownerId_, std::move(snap)});
                }
            }
            if (listedAssets_.size() > kMaximumListedAssets) {
                setError("Photo limit exceeded");
                return;
            }
            if (page.entry_count < 100u) {
                if (phase_ == Phase::WaitSlot1Page && hasOperation(deviceInfo_, 0x923bu)) {
                    currentSlot_ = 2;
                    phase_ = Phase::WaitSlot2Probe;
                    (void)startOp(0x923bu, {2u}, true, kSlotDatesLimit);
                } else {
                    phase_ = Phase::Done;
                }
                return;
            }
            if (page.cursor <= mobileCursor_) {
                setError("Camera page cursor did not advance");
                return;
            }
            mobileCursor_ = page.cursor;
            (void)startNextMobilePage();
            break;
        }
        case Phase::WaitLegacyStorages: {
            if (lastData_.size() < 4) {
                setError("Invalid camera storage list");
                return;
            }
            const uint32_t count = readLeU32(lastData_.data());
            if (count > 32u || lastData_.size() != 4u + static_cast<size_t>(count) * 4u) {
                setError("Invalid camera storage list");
                return;
            }
            legacyStorages_.clear();
            for (uint32_t i = 0; i < count; ++i) {
                legacyStorages_.push_back(readLeU32(lastData_.data() + 4 + i * 4));
            }
            legacyStorageIndex_ = 0;
            (void)startNextLegacyHandles();
            break;
        }
        case Phase::WaitLegacyHandles: {
            if (lastData_.size() < 4) {
                setError("Invalid camera object handles");
                return;
            }
            const uint32_t count = readLeU32(lastData_.data());
            if (lastData_.size() != 4u + static_cast<size_t>(count) * 4u) {
                setError("Invalid camera object handles");
                return;
            }
            if (count > kMaximumListedAssets || seenLegacyHandles_.size() + count > kMaximumListedAssets) {
                setError("Photo limit exceeded");
                return;
            }
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t h = readLeU32(lastData_.data() + 4 + i * 4);
                if (!seenLegacyHandles_.insert(h).second) {
                    setError("Duplicate camera handles");
                    return;
                }
                legacyHandles_.push_back(h);
            }
            ++legacyStorageIndex_;
            (void)startNextLegacyHandles();
            break;
        }
        case Phase::WaitLegacyObject: {
            LegacyObject obj;
            if (parseLegacyObject(lastData_.data(), lastData_.size(), obj) != SONY2FUJI_STATUS_OK) {
                setError("Invalid legacy object");
                return;
            }
            if (isPhotoFilename(obj.name) && obj.info.size > 0) {
                CameraAssetSnapshot snap;
                snap.content = legacyHandles_[legacyHandleIndex_];
                snap.file = 0;
                snap.storage = obj.info.storage;
                snap.format = obj.info.format;
                snap.name = obj.name;
                snap.size = obj.info.size;
                snap.created = obj.created;
                snap.modified = obj.modified;
                snap.slot = 1;
                snap.kind = kindFromFilename(obj.name);
                listedAssets_.push_back(CameraRemoteAsset{ownerId_, std::move(snap)});
            }
            ++legacyHandleIndex_;
            (void)startNextLegacyObject();
            break;
        }
        case Phase::WaitPreviewData:
            phase_ = Phase::Done;
            break;
        case Phase::WaitDownloadChunk:
            if (family_ == ContentsFamily::Mobile) {
                if (lastData_.empty() || static_cast<uint64_t>(lastData_.size()) != expectedChunkBytes_) {
                    setError("Original chunk size changed");
                    return;
                }
                downloadBuffer_.insert(downloadBuffer_.end(), lastData_.begin(), lastData_.end());
                downloadReceived_ += lastData_.size();
                if (downloadReceived_ < downloadTotalSize_) {
                    (void)startNextDownloadChunk();
                } else {
                    lastData_ = std::move(downloadBuffer_);
                    phase_ = Phase::Done;
                }
            } else {
                if (static_cast<uint64_t>(lastData_.size()) != downloadTotalSize_) {
                    setError("Original size mismatch");
                    return;
                }
                phase_ = Phase::Done;
            }
            break;
        case Phase::WaitFinishExit:
            contentsEntered_ = false;
            phase_ = Phase::Done;
            break;
        default:
            break;
    }
}

SessionStepAction PtpipSessionMachine::step(uint64_t nowMs) {
    if (phase_ == Phase::Error) return SessionStepAction::Error;
    if (phase_ == Phase::Done || phase_ == Phase::Idle) return SessionStepAction::Done;

    if (!cmdOutBuf_.empty()) return SessionStepAction::SendCmd;
    if (!evtOutBuf_.empty()) return SessionStepAction::SendEvt;

    if (phase_ == Phase::WaitOpenEvt) return SessionStepAction::OpenEvt;
    if (phase_ == Phase::WaitInitEvtAck) return SessionStepAction::RecvEvt;

    if (phase_ == Phase::SleepRemoteRetry) {
        if (nowMs < sleepUntilMs_) {
            pendingSleepMs_ = static_cast<uint32_t>(sleepUntilMs_ - nowMs);
            return SessionStepAction::SleepMs;
        }
        phase_ = Phase::WaitRemoteDescriptor;
        (void)startOp(0x9202u, {0x12cu, 1u}, true, 65536u);
        return !cmdOutBuf_.empty() ? SessionStepAction::SendCmd : SessionStepAction::Error;
    }
    if (phase_ == Phase::SleepTetherLegacySettle) {
        if (nowMs < sleepUntilMs_) {
            pendingSleepMs_ = static_cast<uint32_t>(sleepUntilMs_ - nowMs);
            return SessionStepAction::SleepMs;
        }
        phase_ = Phase::Done;
        return SessionStepAction::Done;
    }
    if (phase_ == Phase::SleepEnterContentsSettle) {
        if (nowMs < sleepUntilMs_) {
            pendingSleepMs_ = static_cast<uint32_t>(sleepUntilMs_ - nowMs);
            return SessionStepAction::SleepMs;
        }
        phase_ = Phase::WaitEnterContents;
        (void)startOp(0x9212u, {2u, 1u, 0u}, false, 0);
        return !cmdOutBuf_.empty() ? SessionStepAction::SendCmd : SessionStepAction::Error;
    }
    if (phase_ == Phase::SleepStoragePollRetry) {
        if (nowMs < sleepUntilMs_) {
            pendingSleepMs_ = static_cast<uint32_t>(sleepUntilMs_ - nowMs);
            return SessionStepAction::SleepMs;
        }
        phase_ = Phase::WaitStoragePoll;
        (void)startOp(0x1004u, {}, true, 4096u);
        return !cmdOutBuf_.empty() ? SessionStepAction::SendCmd : SessionStepAction::Error;
    }

    while (cmdOpState_ == OpState::ReadPacketHeader || cmdOpState_ == OpState::ReadPacketPayload) {
        bool completed = false;
        bool ptpErr = false;
        uint16_t respCode = 0;
        const bool progressed = pumpCmdPacket(completed, ptpErr, respCode);
        if (phase_ == Phase::Error) return SessionStepAction::Error;
        if (!cmdOutBuf_.empty()) return SessionStepAction::SendCmd;
        if (progressed && completed) {
            if (ptpErr) {
                advanceAfterOpPtpError(respCode, nowMs);
            } else {
                advanceAfterOpSuccess(nowMs);
            }
            if (phase_ == Phase::Error) return SessionStepAction::Error;
            if (!cmdOutBuf_.empty()) return SessionStepAction::SendCmd;
            if (!evtOutBuf_.empty()) return SessionStepAction::SendEvt;
            if (phase_ == Phase::WaitOpenEvt) return SessionStepAction::OpenEvt;
            if (phase_ == Phase::Done) return SessionStepAction::Done;
            if (phase_ == Phase::SleepRemoteRetry || phase_ == Phase::SleepTetherLegacySettle ||
                phase_ == Phase::SleepEnterContentsSettle || phase_ == Phase::SleepStoragePollRetry) {
                return SessionStepAction::SleepMs;
            }
            continue;
        }
        return SessionStepAction::RecvCmd;
    }

    return phase_ == Phase::Done ? SessionStepAction::Done : SessionStepAction::Error;
}

bool runPtpipWorkflow(
    PtpipSessionMachine& machine,
    IByteChannel& cmdChannel,
    IByteChannel* evtChannel,
    const std::function<bool(IByteChannel** outEvt, std::string& err)>& openEvtFn,
    const std::function<uint64_t()>& clockMsFn,
    const std::function<void(uint32_t)>& sleepMsFn) {
    IByteChannel* activeEvt = evtChannel;
    uint64_t virtualClockMs = clockMsFn ? clockMsFn() : defaultClockMs();
    auto getNow = [&]() -> uint64_t {
        return clockMsFn ? clockMsFn() : virtualClockMs;
    };

    for (int iter = 0; iter < 100000; ++iter) {
        const SessionStepAction act = machine.step(getNow());
        switch (act) {
            case SessionStepAction::Done:
                return true;
            case SessionStepAction::Error:
                return false;
            case SessionStepAction::SendCmd: {
                const auto bytes = machine.takeCmdOutgoing();
                std::string err;
                if (!bytes.empty() && !cmdChannel.writeAll(bytes.data(), bytes.size(), err)) {
                    return false;
                }
                break;
            }
            case SessionStepAction::RecvCmd: {
                const size_t need = machine.neededCmdBytes();
                std::vector<uint8_t> buf;
                std::string err;
                if (need > 0 && !cmdChannel.readExact(need, buf, err)) {
                    return false;
                }
                if (!machine.feedCmdBytes(buf.data(), buf.size())) return false;
                break;
            }
            case SessionStepAction::OpenEvt: {
                if (!activeEvt) {
                    if (!openEvtFn) return false;
                    std::string err;
                    if (!openEvtFn(&activeEvt, err) || !activeEvt) return false;
                }
                if (!machine.notifyEvtOpened()) return false;
                break;
            }
            case SessionStepAction::SendEvt: {
                if (!activeEvt) return false;
                const auto bytes = machine.takeEvtOutgoing();
                std::string err;
                if (!bytes.empty() && !activeEvt->writeAll(bytes.data(), bytes.size(), err)) {
                    return false;
                }
                break;
            }
            case SessionStepAction::RecvEvt: {
                if (!activeEvt) return false;
                const size_t need = machine.neededEvtBytes();
                std::vector<uint8_t> buf;
                std::string err;
                if (need > 0 && !activeEvt->readExact(need, buf, err)) {
                    return false;
                }
                std::optional<uint16_t> ev;
                if (!machine.feedEvtBytes(buf.data(), buf.size(), ev)) return false;
                break;
            }
            case SessionStepAction::SleepMs: {
                const uint32_t ms = machine.sleepMs();
                if (sleepMsFn) {
                    sleepMsFn(ms);
                    if (!clockMsFn) virtualClockMs += ms;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                    if (!clockMsFn) virtualClockMs += ms;
                }
                break;
            }
        }
    }
    return false;
}

} // namespace sony2fuji::sony
