#include "domain/store/batch_journal.h"

#include "domain/store/edit_store_sqlite.h"
#include "platform/file_lock.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace sony2fuji::batch {
namespace {

namespace fs = std::filesystem;

std::string formatUtcTimestampCompact() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d%02d%02dT%02d%02d%02dZ",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                  utc.tm_hour, utc.tm_min, utc.tm_sec);
    return std::string(buf);
}

void appendBeU16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>(v & 0xffu));
}

void appendBeU32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>(v & 0xffu));
}

bool readBeU16(const uint8_t* data, size_t len, size_t& offset, uint16_t& out) {
    if (offset + 2 > len) return false;
    out = static_cast<uint16_t>((static_cast<uint16_t>(data[offset]) << 8) | data[offset + 1]);
    offset += 2;
    return true;
}

bool readBeU32(const uint8_t* data, size_t len, size_t& offset, uint32_t& out) {
    if (offset + 4 > len) return false;
    out = (static_cast<uint32_t>(data[offset]) << 24) |
          (static_cast<uint32_t>(data[offset + 1]) << 16) |
          (static_cast<uint32_t>(data[offset + 2]) << 8) |
          static_cast<uint32_t>(data[offset + 3]);
    offset += 4;
    return true;
}

std::string trimAscii(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool parseIntStrict(const std::string& s, int& out) {
    const std::string t = trimAscii(s);
    if (t.empty()) return false;
    size_t idx = 0;
    try {
        const int v = std::stoi(t, &idx, 10);
        if (idx != t.size()) return false;
        out = v;
        return true;
    } catch (...) {
        return false;
    }
}

BatchRowStatus parseRowStatus(const std::string& s) {
    const std::string lower = store::asciiLower(s);
    if (lower == "pending" || lower == "waiting") return BatchRowStatus::Pending;
    if (lower == "processing" || lower == "running") return BatchRowStatus::Processing;
    if (lower == "publishing") return BatchRowStatus::Publishing;
    if (lower == "needs_confirmation" || lower == "needsconfirmation") return BatchRowStatus::NeedsConfirmation;
    if (lower == "succeeded" || lower == "success") return BatchRowStatus::Succeeded;
    if (lower == "failed") return BatchRowStatus::Failed;
    if (lower == "cancelled") return BatchRowStatus::Cancelled;
    throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid batch row status: " + s);
}

std::string rowStatusToString(BatchRowStatus s) {
    switch (s) {
        case BatchRowStatus::Pending: return "pending";
        case BatchRowStatus::Processing: return "processing";
        case BatchRowStatus::Publishing: return "publishing";
        case BatchRowStatus::NeedsConfirmation: return "needs_confirmation";
        case BatchRowStatus::Succeeded: return "succeeded";
        case BatchRowStatus::Failed: return "failed";
        case BatchRowStatus::Cancelled: return "cancelled";
    }
    return "pending";
}

BatchOutputFormat parseOutputFormat(const std::string& s) {
    const std::string lower = store::asciiLower(s);
    if (lower == "jpeg" || lower == "jpg") return BatchOutputFormat::Jpeg;
    if (lower == "png") return BatchOutputFormat::Png;
    if (lower == "rendered_dng" || lower == "rendereddng" || lower == "dng") return BatchOutputFormat::RenderedDng;
    if (lower == "tiff" || lower == "tif") return BatchOutputFormat::Tiff;
    throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid output format: " + s);
}

std::string outputFormatToString(BatchOutputFormat fmt) {
    switch (fmt) {
        case BatchOutputFormat::Jpeg: return "jpeg";
        case BatchOutputFormat::Png: return "png";
        case BatchOutputFormat::RenderedDng: return "rendered_dng";
        case BatchOutputFormat::Tiff: return "tiff";
    }
    return "jpeg";
}

TiffCompression parseTiffCompression(const std::string& s) {
    const std::string lower = store::asciiLower(s);
    if (lower == "deflate" || lower == "zip") return TiffCompression::Deflate;
    if (lower == "lzw") return TiffCompression::Lzw;
    throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid tiff compression: " + s);
}

ExportColorSpace parseBatchColorSpace(const std::string& s) {
    const std::string lower = store::asciiLower(s);
    ExportColorSpace cs = ExportColorSpace::sRGB;
    if (!parseExportColorSpace(lower, cs)) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid export color space: " + s);
    }
    return cs;
}

BatchOutputSharpening parseOutputSharpening(const std::string& s) {
    const std::string lower = store::asciiLower(s);
    if (lower == "off" || lower.empty()) return BatchOutputSharpening::Off;
    if (lower == "low") return BatchOutputSharpening::Low;
    if (lower == "standard") return BatchOutputSharpening::Standard;
    if (lower == "high") return BatchOutputSharpening::High;
    throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid output sharpening: " + s);
}

std::string outputSharpeningToString(BatchOutputSharpening sh) {
    switch (sh) {
        case BatchOutputSharpening::Off: return "off";
        case BatchOutputSharpening::Low: return "low";
        case BatchOutputSharpening::Standard: return "standard";
        case BatchOutputSharpening::High: return "high";
    }
    return "off";
}

bool isFutureIntJson(const Json& obj, const char* key, int limit) {
    if (!obj.is_object() || !obj.contains(key)) return false;
    int64_t v = 0;
    return store::isStrictIntJson(obj.at(key), v) && v > limit;
}

bool hasFutureSettingsJson(const Json& settings) {
    if (!settings.is_object()) return false;
    if (isFutureIntJson(settings, "SettingsVersion", 1) ||
        isFutureIntJson(settings, "settingsVersion", 1)) {
        return true;
    }
    for (const char* pKey : {"processing", "Processing"}) {
        if (settings.contains(pKey) && settings.at(pKey).is_object()) {
            const Json& p = settings.at(pKey);
            const std::string fam = p.value("family", std::string("rawlab"));
            if (fam == "rawlab" && isFutureIntJson(p, "version", kCurrentProcessingVersion)) {
                return true;
            }
        }
    }
    if (isFutureIntJson(settings, "masterRecipeSettingsVersion", 5) ||
        isFutureIntJson(settings, "MasterRecipeSettingsVersion", 5) ||
        isFutureIntJson(settings, "ProRAWDecodeVersion", 1)) {
        return true;
    }
    for (const char* hKey : {"hdr", "HDR"}) {
        if (settings.contains(hKey) && settings.at(hKey).is_object()) {
            const Json& h = settings.at(hKey);
            if (isFutureIntJson(h, "hdr_processing_version", 10) ||
                isFutureIntJson(h, "record_version", 11)) {
                return true;
            }
            if (h.contains("camera_development") && h.at("camera_development").is_object() &&
                isFutureIntJson(h.at("camera_development"), "version", 1)) {
                return true;
            }
        }
    }
    return false;
}

bool isFuturePropertiesSettingsValue(const std::string& val) {
    if (val.empty()) return false;
    std::string body = val;
    std::optional<int> prefixVersion;
    if (val.size() >= 3 && val[0] == 'v') {
        auto colon = val.find(':');
        if (colon != std::string::npos) {
            int pv = 0;
            if (parseIntStrict(val.substr(1, colon - 1), pv)) {
                prefixVersion = pv;
                body = val.substr(colon + 1);
            }
        }
    }
    const std::string trimmed = trimAscii(body);
    if (!trimmed.empty() && trimmed[0] == '{') {
        try {
            const Json root = Json::parse(trimmed);
            if (prefixVersion.has_value() && *prefixVersion > 3) return true;
            if (isFutureIntJson(root, "version", 3)) return true;
            if (root.contains("settings") && hasFutureSettingsJson(root.at("settings"))) return true;
        } catch (...) {
        }
    }
    // Pipe-delimited legacy properties format: field 53 is "rawlab,<ver>"
    std::vector<std::string> fields;
    std::stringstream ss(val);
    std::string item;
    while (std::getline(ss, item, '|')) fields.push_back(item);
    if (fields.size() > 53) {
        auto comma = fields[53].find(',');
        if (comma != std::string::npos) {
            const std::string fam = fields[53].substr(0, comma);
            int ver = 0;
            if (fam == "rawlab" && parseIntStrict(fields[53].substr(comma + 1), ver) && ver > kCurrentProcessingVersion) {
                return true;
            }
        }
    }
    return prefixVersion.has_value() && *prefixVersion > 3;
}

std::unordered_map<std::string, std::string> parsePropertiesText(const std::string& text) {
    std::unordered_map<std::string, std::string> props;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = trimAscii(line);
        if (t.empty() || t[0] == '#' || t[0] == '!') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) eq = line.find(':');
        if (eq == std::string::npos) continue;
        std::string key = trimAscii(line.substr(0, eq));
        std::string val = line.substr(eq + 1);
        props[std::move(key)] = std::move(val);
    }
    return props;
}

bool isValidId(const std::string& id) {
    if (id.empty() || id == "." || id == "..") return false;
    for (unsigned char c : id) {
        if (c < 0x20 || c == '/' || c == '\\' || c == ':') return false;
    }
    return true;
}

bool readLogHeaderGeneration(const std::vector<uint8_t>& bytes, std::string& outGen) {
    size_t offset = 0;
    uint32_t magic = 0;
    if (!readBeU32(bytes.data(), bytes.size(), offset, magic) || magic != kRbj3Magic) {
        return false;
    }
    uint16_t genLen = 0;
    if (!readBeU16(bytes.data(), bytes.size(), offset, genLen)) return false;
    if (offset + genLen > bytes.size()) return false;
    outGen.assign(reinterpret_cast<const char*>(bytes.data() + offset), genLen);
    return true;
}

} // namespace

bool isLowerHex64(const std::string& value) noexcept {
    if (value.size() != 64) return false;
    for (unsigned char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

uint32_t crc32Ieee(const uint8_t* data, size_t size) noexcept {
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc = kTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t crc32Ieee(const std::string& bytes) noexcept {
    return crc32Ieee(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

void BatchFrozenSettings::validate() const {
    if (version != 1 || settingsVersion != 1 || ordinal < 0) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid frozen settings version or ordinal");
    }
    if (longEdge.has_value() && (*longEdge < 1 || *longEdge > 65535)) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid frozen longEdge bounds (must be 1..65535)");
    }
    if (jpegQuality < 1 || jpegQuality > 100) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid frozen jpeg_quality bounds (must be 1..100)");
    }
    if (!validTiffCompression(tiffCompression) || !validExportColorSpace(exportColorSpace)) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid frozen TIFF compression or color space");
    }
    if (inputSha256.has_value() && !isLowerHex64(*inputSha256)) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid frozen input_sha256");
    }
    if (lookPath.has_value() && !lookPath->empty()) {
        if (!lookSha256.has_value() || !isLowerHex64(*lookSha256)) {
            throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Missing or invalid frozen look_sha256");
        }
    } else if (lookSha256.has_value() && !lookSha256->empty()) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Frozen look_sha256 present without look");
    }
    if (!settings.is_object()) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Frozen settings must be an object");
    }
}

BatchFrozenSettings BatchFrozenSettings::fromJson(const Json& j) {
    if (!j.is_object()) throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "frozen must be object");
    BatchFrozenSettings f;
    f.version = j.value("version", j.value("Version", 1));
    f.settingsVersion = j.value("settings_version", j.value("settingsVersion", j.value("SettingsVersion", 1)));
    if (!j.contains("ordinal") && !j.contains("Ordinal")) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "frozen missing ordinal");
    }
    f.ordinal = j.contains("ordinal") ? j.at("ordinal").get<int>() : j.at("Ordinal").get<int>();
    f.settings = j.contains("settings") ? j.at("settings")
        : (j.contains("Settings") ? j.at("Settings") : Json::object());
    if (j.contains("input_sha256") && j.at("input_sha256").is_string()) {
        f.inputSha256 = j.at("input_sha256").get<std::string>();
    } else if (j.contains("inputSHA256") && j.at("inputSHA256").is_string()) {
        f.inputSha256 = j.at("inputSHA256").get<std::string>();
    } else if (j.contains("inputSha256") && j.at("inputSha256").is_string()) {
        f.inputSha256 = j.at("inputSha256").get<std::string>();
    } else if (j.contains("InputSha256") && j.at("InputSha256").is_string()) {
        f.inputSha256 = j.at("InputSha256").get<std::string>();
    }
    if (j.contains("look") && j.at("look").is_string()) f.lookPath = j.at("look").get<std::string>();
    else if (j.contains("lookURL") && j.at("lookURL").is_string()) f.lookPath = j.at("lookURL").get<std::string>();
    else if (j.contains("Look") && j.at("Look").is_string()) f.lookPath = j.at("Look").get<std::string>();

    if (j.contains("look_sha256") && j.at("look_sha256").is_string()) f.lookSha256 = j.at("look_sha256").get<std::string>();
    else if (j.contains("lookSHA256") && j.at("lookSHA256").is_string()) f.lookSha256 = j.at("lookSHA256").get<std::string>();
    else if (j.contains("LookSha256") && j.at("LookSha256").is_string()) f.lookSha256 = j.at("LookSha256").get<std::string>();

    f.lookName = j.value("look_name", j.value("lookName", j.value("LookName", std::string(""))));
    if (j.contains("output_format") && j.at("output_format").is_string()) {
        f.outputFormat = parseOutputFormat(j.at("output_format").get<std::string>());
    } else if (j.contains("outputFormat") && j.at("outputFormat").is_string()) {
        f.outputFormat = parseOutputFormat(j.at("outputFormat").get<std::string>());
    } else if (j.contains("OutputFormat") && j.at("OutputFormat").is_string()) {
        f.outputFormat = parseOutputFormat(j.at("OutputFormat").get<std::string>());
    }
    for (const char* leKey : {"long_edge", "longEdge", "LongEdge"}) {
        if (j.contains(leKey) && !j.at(leKey).is_null()) {
            int64_t le = 0;
            if (!store::isStrictIntJson(j.at(leKey), le)) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "longEdge must be integer");
            }
            f.longEdge = static_cast<int>(le);
            break;
        }
    }
    for (const char* jqKey : {"jpeg_quality", "jpegQuality", "JpegQuality"}) {
        if (j.contains(jqKey) && !j.at(jqKey).is_null()) {
            int64_t jq = 0;
            if (!store::isStrictIntJson(j.at(jqKey), jq)) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "jpeg_quality must be integer");
            }
            f.jpegQuality = static_cast<int>(jq);
            break;
        }
    }
    for (const char* shKey : {"output_sharpening", "outputSharpening", "OutputSharpening"}) {
        if (j.contains(shKey) && j.at(shKey).is_string()) {
            f.outputSharpening = parseOutputSharpening(j.at(shKey).get<std::string>());
            break;
        }
    }
    for (const char* tcKey : {"tiff_compression", "tiffCompression", "TiffCompression"}) {
        if (j.contains(tcKey) && j.at(tcKey).is_string()) {
            f.tiffCompression = parseTiffCompression(j.at(tcKey).get<std::string>());
            break;
        }
    }
    for (const char* csKey : {"color_space", "colorSpace", "ColorSpace", "export_color_space"}) {
        if (j.contains(csKey) && j.at(csKey).is_string()) {
            f.exportColorSpace = parseBatchColorSpace(j.at(csKey).get<std::string>());
            break;
        }
    }
    for (const char* locKey : {"include_location", "includeLocation", "IncludeLocation"}) {
        if (j.contains(locKey)) {
            if (!j.at(locKey).is_boolean()) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "include_location must be boolean");
            }
            f.includeLocation = j.at(locKey).get<bool>();
            break;
        }
    }
    for (const char* serKey : {"include_serial_numbers", "includeSerialNumbers", "IncludeSerialNumbers"}) {
        if (j.contains(serKey)) {
            if (!j.at(serKey).is_boolean()) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "include_serial_numbers must be boolean");
            }
            f.includeSerialNumbers = j.at(serKey).get<bool>();
            break;
        }
    }
    if (f.outputFormat == BatchOutputFormat::RenderedDng) {
        f.includeLocation = false;
        f.includeSerialNumbers = false;
    }
    f.validate();
    return f;
}

Json BatchFrozenSettings::toJson() const {
    Json out = {
        {"version", version},
        {"settings_version", settingsVersion},
        {"ordinal", ordinal},
        {"settings", settings},
        {"output_format", outputFormatToString(outputFormat)},
        {"output_sharpening", outputSharpeningToString(effectiveOutputSharpening())},
    };
    if (outputFormat == BatchOutputFormat::Tiff ||
        tiffCompression != TiffCompression::Deflate) {
        out["tiff_compression"] = tiffCompressionName(tiffCompression);
    }
    if (outputFormat == BatchOutputFormat::Jpeg || effectiveJpegQuality() != 95) {
        out["jpeg_quality"] = effectiveJpegQuality();
    }
    if (exportColorSpace != ExportColorSpace::sRGB) {
        out["color_space"] = exportColorSpaceName(exportColorSpace);
    }
    if (outputFormat != BatchOutputFormat::RenderedDng && includeLocation) out["include_location"] = true;
    if (outputFormat != BatchOutputFormat::RenderedDng && includeSerialNumbers) out["include_serial_numbers"] = true;
    if (inputSha256.has_value()) out["input_sha256"] = *inputSha256;
    if (lookPath.has_value()) out["look"] = *lookPath;
    if (lookSha256.has_value()) out["look_sha256"] = *lookSha256;
    if (!lookName.empty()) out["look_name"] = lookName;
    if (longEdge.has_value()) out["long_edge"] = *longEdge;
    return out;
}

BatchRow BatchRow::fromJson(const Json& j) {
    if (!j.is_object()) throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "row must be object");
    BatchRow r;
    r.id = j.value("id", j.value("Id", std::string("")));
    if (r.id.empty()) throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "row missing id");
    r.inputPath = j.value("input_path", j.value("sourceURL", j.value("Input", std::string(""))));
    r.displayName = j.value("display_name", j.value("displayName", r.inputPath));
    r.sourceKind = j.value("source_kind", j.value("sourceKind", std::string("raw")));
    if (j.contains("status") && j.at("status").is_string()) {
        r.status = parseRowStatus(j.at("status").get<std::string>());
    } else if (j.contains("Status") && j.at("Status").is_string()) {
        r.status = parseRowStatus(j.at("Status").get<std::string>());
    }
    if (j.contains("error") && j.at("error").is_string()) r.error = j.at("error").get<std::string>();
    else if (j.contains("errorMessage") && j.at("errorMessage").is_string()) r.error = j.at("errorMessage").get<std::string>();
    r.outputName = j.value("output_name", j.value("outputName", std::string("")));
    if (j.contains("output_uri") && j.at("output_uri").is_string()) r.outputUri = j.at("output_uri").get<std::string>();
    r.outputReady = j.value("output_ready", false);
    r.awaitingTargetSettings = j.value("awaiting_target_settings", j.value("AwaitingTargetSettings", false));
    if (j.contains("frozen") && !j.at("frozen").is_null()) {
        r.frozen = BatchFrozenSettings::fromJson(j.at("frozen"));
    } else if (j.contains("Frozen") && !j.at("Frozen").is_null()) {
        r.frozen = BatchFrozenSettings::fromJson(j.at("Frozen"));
    }
    return r;
}

Json BatchRow::toJson() const {
    Json out = {
        {"id", id},
        {"input_path", inputPath},
        {"display_name", displayName},
        {"source_kind", sourceKind},
        {"status", rowStatusToString(status)},
        {"output_name", outputName},
        {"output_ready", outputReady},
        {"awaiting_target_settings", awaitingTargetSettings},
    };
    if (error.has_value()) out["error"] = *error;
    if (outputUri.has_value()) out["output_uri"] = *outputUri;
    if (frozen.has_value()) out["frozen"] = frozen->toJson();
    return out;
}

void BatchJob::validate() const {
    if (!isValidId(id)) {
        throw BatchJournalError(BatchJournalErrorKind::InvalidArgument, "Invalid batch job id");
    }
    if (version < 1 || version > kMaxPropertiesJournalVersion) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Unsupported batch job version");
    }
    if (aiBackend != 0 && aiBackend != 2 && aiBackend != 3) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid AI backend in batch job");
    }
    if (aiDeviceId.size() > 256) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid AI device ID length");
    }
    if (longEdge.has_value() && (*longEdge < 1 || *longEdge > 65535)) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid job longEdge bounds (1..65535)");
    }
    if (jpegQuality < 1 || jpegQuality > 100) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid job jpeg_quality bounds (1..100)");
    }
    if (!validTiffCompression(tiffCompression) || !validExportColorSpace(exportColorSpace)) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid job TIFF compression or color space");
    }
    if (aiBackend == 0) {
        const bool srcAi = source.is_object() && source.value("settings", Json::object()).value("ai_denoise_enabled", false);
        bool rowAi = false;
        for (const auto& r : rows) {
            if (r.frozen && r.frozen->settings.value("ai_denoise_enabled", false)) rowAi = true;
        }
        if (srcAi || rowAi) {
            throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "AI denoise does not support CPU backend");
        }
    }

    if (settingsMode == BatchSettingsMode::UniformFrozen) {
        for (const auto& r : rows) {
            if (r.frozen.has_value() || r.awaitingTargetSettings) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Frozen items require per_target_frozen mode");
            }
        }
        return;
    }

    if (version < 2 || rows.empty()) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "per_target_frozen requires version >= 2 and non-empty rows");
    }
    std::unordered_set<std::string> seenIds;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        if (!seenIds.insert(r.id).second) {
            throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Duplicate row id in batch job");
        }
        if (r.awaitingTargetSettings) {
            if (r.status != BatchRowStatus::Failed || r.frozen.has_value()) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid deferred batch row");
            }
            continue;
        }
        if (!r.frozen.has_value()) {
            throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Missing frozen settings for per-target row");
        }
        if (r.frozen->ordinal != static_cast<int>(i) ||
            r.frozen->outputFormat != outputFormat ||
            r.frozen->longEdge != longEdge ||
            r.frozen->tiffCompression != tiffCompression ||
            r.frozen->exportColorSpace != exportColorSpace ||
            r.frozen->includeLocation != includeLocation ||
            r.frozen->includeSerialNumbers != includeSerialNumbers ||
            r.frozen->effectiveJpegQuality() != effectiveJpegQuality() ||
            r.frozen->effectiveOutputSharpening() != effectiveOutputSharpening()) {
            throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Frozen row mismatch against job settings");
        }
        r.frozen->validate();
    }
}

BatchJob BatchJob::fromJson(const Json& j) {
    if (!j.is_object()) throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "BatchJob must be object");
    BatchJob job;
    job.version = j.value("version", j.value("Version", 1));
    const std::string modeStr = j.value("settings_mode", j.value("settingsMode", j.value("SettingsMode", std::string("uniform_frozen"))));
    if (modeStr == "uniform_frozen" || modeStr == "uniformFrozen") {
        job.settingsMode = BatchSettingsMode::UniformFrozen;
    } else if (modeStr == "per_target_frozen" || modeStr == "perTargetFrozen") {
        job.settingsMode = BatchSettingsMode::PerTargetFrozen;
    } else {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "Invalid settings_mode: " + modeStr);
    }
    job.id = j.value("id", j.value("Id", std::string("")));
    job.generation = j.value("generation", std::string(""));
    if (j.contains("source") && j.at("source").is_object()) job.source = j.at("source");
    if (j.contains("output_format") && j.at("output_format").is_string()) {
        job.outputFormat = parseOutputFormat(j.at("output_format").get<std::string>());
    } else if (j.contains("outputFormat") && j.at("outputFormat").is_string()) {
        job.outputFormat = parseOutputFormat(j.at("outputFormat").get<std::string>());
    } else if (j.value("png", j.value("Png", false))) {
        job.outputFormat = BatchOutputFormat::Png;
    }
    for (const char* leKey : {"long_edge", "longEdge", "LongEdge"}) {
        if (j.contains(leKey) && !j.at(leKey).is_null()) {
            int64_t le = 0;
            if (!store::isStrictIntJson(j.at(leKey), le)) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "long_edge must be integer");
            }
            job.longEdge = static_cast<int>(le);
            break;
        }
    }
    for (const char* jqKey : {"jpeg_quality", "jpegQuality", "JpegQuality"}) {
        if (j.contains(jqKey) && !j.at(jqKey).is_null()) {
            int64_t jq = 0;
            if (!store::isStrictIntJson(j.at(jqKey), jq)) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "jpeg_quality must be integer");
            }
            job.jpegQuality = static_cast<int>(jq);
            break;
        }
    }
    for (const char* shKey : {"output_sharpening", "outputSharpening", "OutputSharpening"}) {
        if (j.contains(shKey) && j.at(shKey).is_string()) {
            job.outputSharpening = parseOutputSharpening(j.at(shKey).get<std::string>());
            break;
        }
    }
    for (const char* tcKey : {"tiff_compression", "tiffCompression", "TiffCompression"}) {
        if (j.contains(tcKey) && j.at(tcKey).is_string()) {
            job.tiffCompression = parseTiffCompression(j.at(tcKey).get<std::string>());
            break;
        }
    }
    for (const char* csKey : {"color_space", "colorSpace", "ColorSpace", "export_color_space"}) {
        if (j.contains(csKey) && j.at(csKey).is_string()) {
            job.exportColorSpace = parseBatchColorSpace(j.at(csKey).get<std::string>());
            break;
        }
    }
    for (const char* locKey : {"include_location", "includeLocation", "IncludeLocation"}) {
        if (j.contains(locKey)) {
            if (!j.at(locKey).is_boolean()) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "include_location must be boolean");
            }
            job.includeLocation = j.at(locKey).get<bool>();
            break;
        }
    }
    for (const char* serKey : {"include_serial_numbers", "includeSerialNumbers", "IncludeSerialNumbers"}) {
        if (j.contains(serKey)) {
            if (!j.at(serKey).is_boolean()) {
                throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "include_serial_numbers must be boolean");
            }
            job.includeSerialNumbers = j.at(serKey).get<bool>();
            break;
        }
    }
    job.aiBackend = j.value("ai_backend", j.value("AIBackend", 2));
    job.aiDeviceId = j.value("ai_device_id", j.value("AIDeviceID", std::string("")));
    if (j.contains("global_error") && j.at("global_error").is_string()) {
        job.globalError = j.at("global_error").get<std::string>();
    }
    if (job.outputFormat == BatchOutputFormat::RenderedDng) {
        job.includeLocation = false;
        job.includeSerialNumbers = false;
    }
    const char* rowsKey = j.contains("rows") ? "rows" : (j.contains("targets") ? "targets" : (j.contains("Items") ? "Items" : "items"));
    if (j.contains(rowsKey)) {
        if (!j.at(rowsKey).is_array()) throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, "rows must be array");
        for (const auto& rj : j.at(rowsKey)) {
            job.rows.push_back(BatchRow::fromJson(rj));
        }
    }
    job.validate();
    return job;
}

Json BatchJob::toJson() const {
    Json rowsArr = Json::array();
    for (const auto& r : rows) rowsArr.push_back(r.toJson());
    Json out = {
        {"version", version},
        {"settings_mode", settingsMode == BatchSettingsMode::PerTargetFrozen ? "per_target_frozen" : "uniform_frozen"},
        {"id", id},
        {"generation", generation},
        {"source", source},
        {"output_format", outputFormatToString(outputFormat)},
        {"output_sharpening", outputSharpeningToString(effectiveOutputSharpening())},
        {"ai_backend", aiBackend},
        {"ai_device_id", aiDeviceId},
        {"rows", std::move(rowsArr)},
    };
    if (outputFormat == BatchOutputFormat::Tiff ||
        tiffCompression != TiffCompression::Deflate) {
        out["tiff_compression"] = tiffCompressionName(tiffCompression);
    }
    if (outputFormat == BatchOutputFormat::Jpeg || effectiveJpegQuality() != 95) {
        out["jpeg_quality"] = effectiveJpegQuality();
    }
    if (exportColorSpace != ExportColorSpace::sRGB) {
        out["color_space"] = exportColorSpaceName(exportColorSpace);
    }
    if (outputFormat != BatchOutputFormat::RenderedDng && includeLocation) out["include_location"] = true;
    if (outputFormat != BatchOutputFormat::RenderedDng && includeSerialNumbers) out["include_serial_numbers"] = true;
    if (longEdge.has_value()) out["long_edge"] = *longEdge;
    if (globalError.has_value()) out["global_error"] = *globalError;
    return out;
}

bool isUnsupportedFutureJournal(const std::string& rawBytes, int maxJobVersion) {
    const std::string trimmed = trimAscii(rawBytes);
    if (!trimmed.empty() && trimmed[0] == '{') {
        try {
            const Json root = Json::parse(trimmed);
            if (!root.is_object()) return false;
            if (isFutureIntJson(root, "version", maxJobVersion) ||
                isFutureIntJson(root, "Version", maxJobVersion)) {
                return true;
            }
            if (root.contains("settings") && hasFutureSettingsJson(root.at("settings"))) return true;
            if (root.contains("Settings") && hasFutureSettingsJson(root.at("Settings"))) return true;
            if (root.contains("source") && root.at("source").is_object() &&
                root.at("source").contains("settings") && hasFutureSettingsJson(root.at("source").at("settings"))) {
                return true;
            }
            for (const char* listKey : {"rows", "targets", "items", "Items"}) {
                if (root.contains(listKey) && root.at(listKey).is_array()) {
                    for (const auto& entry : root.at(listKey)) {
                        if (!entry.is_object()) continue;
                        for (const char* fKey : {"frozen", "Frozen"}) {
                            if (entry.contains(fKey) && entry.at(fKey).is_object()) {
                                const Json& f = entry.at(fKey);
                                if (isFutureIntJson(f, "version", 1) ||
                                    isFutureIntJson(f, "Version", 1) ||
                                    isFutureIntJson(f, "settingsVersion", 1) ||
                                    isFutureIntJson(f, "settings_version", 1) ||
                                    isFutureIntJson(f, "SettingsVersion", 1)) {
                                    return true;
                                }
                                if (f.contains("settings") && hasFutureSettingsJson(f.at("settings"))) return true;
                                if (f.contains("Settings") && hasFutureSettingsJson(f.at("Settings"))) return true;
                            }
                        }
                    }
                }
            }
            return false;
        } catch (...) {
            return false;
        }
    }

    const auto props = parsePropertiesText(rawBytes);
    auto jVerIt = props.find("journal.version");
    if (jVerIt != props.end()) {
        int jv = 0;
        if (parseIntStrict(jVerIt->second, jv) && jv > maxJobVersion) return true;
    }
    auto srcSettingsIt = props.find("source.settings");
    if (srcSettingsIt != props.end() && isFuturePropertiesSettingsValue(srcSettingsIt->second)) return true;

    auto countIt = props.find("row.count");
    int count = 0;
    if (countIt != props.end() && parseIntStrict(countIt->second, count)) {
        count = std::min(std::max(0, count), 10000);
        for (int i = 0; i < count; ++i) {
            const std::string p = "row." + std::to_string(i) + ".";
            int fv = 0;
            auto it1 = props.find(p + "frozen.version");
            if (it1 != props.end() && parseIntStrict(it1->second, fv) && fv > 1) return true;
            auto it2 = props.find(p + "frozen.settingsVersion");
            if (it2 != props.end() && parseIntStrict(it2->second, fv) && fv > 1) return true;
            auto it3 = props.find(p + "frozen.settings");
            if (it3 != props.end() && isFuturePropertiesSettingsValue(it3->second)) return true;
        }
    }
    return false;
}

std::vector<uint8_t> encodeRbj3Header(const std::string& generation) {
    if (generation.size() > 65535u) {
        throw BatchJournalError(BatchJournalErrorKind::InvalidArgument, "Generation exceeds 64KiB");
    }
    std::vector<uint8_t> out;
    out.reserve(6 + generation.size());
    appendBeU32(out, kRbj3Magic);
    appendBeU16(out, static_cast<uint16_t>(generation.size()));
    out.insert(out.end(), generation.begin(), generation.end());
    return out;
}

std::vector<uint8_t> encodeRbj3RowFrame(int rowIndex, const BatchRow& row) {
    Json payload = {
        {"row.index", rowIndex},
        {"row.id", row.id},
        {"status", rowStatusToString(row.status)},
        {"output", row.outputName},
        {"output.ready", row.outputReady},
    };
    if (row.error.has_value()) payload["error"] = *row.error;
    if (row.outputUri.has_value()) payload["output.uri"] = *row.outputUri;
    const std::string bytes = store::dumpCompactJson(payload);
    const uint32_t crc = crc32Ieee(bytes);

    std::vector<uint8_t> frame;
    frame.reserve(8 + bytes.size());
    appendBeU32(frame, static_cast<uint32_t>(bytes.size()));
    frame.insert(frame.end(), bytes.begin(), bytes.end());
    appendBeU32(frame, crc);
    return frame;
}

void replayRbj3RowLog(BatchJob& job, const std::string& expectedGeneration, const std::vector<uint8_t>& logBytes) {
    if (expectedGeneration.empty() || logBytes.size() < 6) return;
    size_t offset = 0;
    uint32_t magic = 0;
    uint16_t genLen = 0;
    if (!readBeU32(logBytes.data(), logBytes.size(), offset, magic) || magic != kRbj3Magic) return;
    if (!readBeU16(logBytes.data(), logBytes.size(), offset, genLen)) return;
    if (offset + genLen > logBytes.size()) return;
    const std::string gen(reinterpret_cast<const char*>(logBytes.data() + offset), genLen);
    offset += genLen;
    if (gen != expectedGeneration) return;

    while (logBytes.size() - offset >= 4) {
        uint32_t payloadLenU = 0;
        if (!readBeU32(logBytes.data(), logBytes.size(), offset, payloadLenU)) break;
        const int32_t payloadLen = static_cast<int32_t>(payloadLenU);
        if (payloadLen <= 0 || static_cast<size_t>(payloadLen) + 4u > logBytes.size() - offset) {
            break;
        }
        const uint8_t* payloadPtr = logBytes.data() + offset;
        offset += static_cast<size_t>(payloadLen);
        uint32_t recordedCrc = 0;
        if (!readBeU32(logBytes.data(), logBytes.size(), offset, recordedCrc)) break;
        if (crc32Ieee(payloadPtr, static_cast<size_t>(payloadLen)) != recordedCrc) {
            break;
        }
        const std::string payloadStr(reinterpret_cast<const char*>(payloadPtr), static_cast<size_t>(payloadLen));
        const std::string trimmed = trimAscii(payloadStr);
        try {
            if (!trimmed.empty() && trimmed[0] == '{') {
                const Json pj = Json::parse(trimmed);
                if (!pj.is_object() || !pj.contains("row.index") || !pj.contains("row.id")) break;
                int64_t idx64 = -1;
                if (!store::isStrictIntJson(pj.at("row.index"), idx64)) break;
                if (idx64 < 0 || static_cast<size_t>(idx64) >= job.rows.size()) break;
                BatchRow& row = job.rows[static_cast<size_t>(idx64)];
                if (pj.at("row.id").get<std::string>() != row.id) break;
                if (pj.contains("status") && pj.at("status").is_string()) {
                    row.status = parseRowStatus(pj.at("status").get<std::string>());
                }
                if (pj.contains("error") && pj.at("error").is_string()) {
                    const std::string err = pj.at("error").get<std::string>();
                    row.error = err.empty() ? std::nullopt : std::optional<std::string>(err);
                } else if (pj.contains("error") && pj.at("error").is_null()) {
                    row.error = std::nullopt;
                }
                if (pj.contains("output") && pj.at("output").is_string()) {
                    row.outputName = pj.at("output").get<std::string>();
                }
                if (pj.contains("output.uri") && pj.at("output.uri").is_string()) {
                    const std::string u = pj.at("output.uri").get<std::string>();
                    row.outputUri = u.empty() ? std::nullopt : std::optional<std::string>(u);
                }
                if (pj.contains("output.ready") && pj.at("output.ready").is_boolean()) {
                    row.outputReady = pj.at("output.ready").get<bool>();
                }
            } else {
                const auto props = parsePropertiesText(payloadStr);
                auto idxIt = props.find("row.index");
                auto idIt = props.find("row.id");
                int idx = -1;
                if (idxIt == props.end() || idIt == props.end() || !parseIntStrict(idxIt->second, idx)) break;
                if (idx < 0 || static_cast<size_t>(idx) >= job.rows.size()) break;
                BatchRow& row = job.rows[static_cast<size_t>(idx)];
                if (trimAscii(idIt->second) != row.id) break;
                if (auto it = props.find("status"); it != props.end()) row.status = parseRowStatus(it->second);
                if (auto it = props.find("error"); it != props.end()) {
                    const std::string t = trimAscii(it->second);
                    row.error = t.empty() ? std::nullopt : std::optional<std::string>(t);
                }
                if (auto it = props.find("output"); it != props.end()) row.outputName = trimAscii(it->second);
                if (auto it = props.find("output.uri"); it != props.end()) {
                    const std::string t = trimAscii(it->second);
                    row.outputUri = t.empty() ? std::nullopt : std::optional<std::string>(t);
                }
                if (auto it = props.find("output.ready"); it != props.end()) {
                    row.outputReady = (store::asciiLower(trimAscii(it->second)) == "true");
                }
            }
        } catch (...) {
            break;
        }
    }
}

BatchRowStatus recoverRowStatus(BatchRowStatus status) noexcept {
    if (status == BatchRowStatus::Processing) return BatchRowStatus::Pending;
    if (status == BatchRowStatus::Publishing) return BatchRowStatus::NeedsConfirmation;
    return status;
}

void applyRecoveryToJob(BatchJob& job) noexcept {
    for (auto& r : job.rows) {
        r.status = recoverRowStatus(r.status);
    }
}

BatchJournal::BatchJournal(fs::path directory) : directory_(std::move(directory)) {
    std::error_code ec;
    fs::create_directories(directory_, ec);
    if (ec) {
        throw BatchJournalError(BatchJournalErrorKind::IoError, "Cannot create batch journal directory");
    }
}

fs::path BatchJournal::lockPath() const { return directory_ / ".batch.lock"; }
fs::path BatchJournal::snapshotPath(const std::string& id) const { return directory_ / (id + ".json"); }
fs::path BatchJournal::rowLogPath(const std::string& id) const { return directory_ / (id + ".rows"); }
fs::path BatchJournal::jobSubdirPath(const std::string& id) const { return directory_ / id; }

bool BatchJournal::contains(const std::string& id) const {
    if (!isValidId(id)) return false;
    platform::ScopedFileLock lock(lockPath());
    std::error_code ec;
    return fs::is_regular_file(snapshotPath(id), ec);
}

void BatchJournal::saveLocked(const BatchJob& job, const std::string& generation) {
    BatchJob copy = job;
    copy.generation = generation;
    copy.validate();

    const std::string snapshotBytes = store::dumpCompactJson(copy.toJson());
    platform::atomicWriteBytesFast(snapshotPath(copy.id), snapshotBytes);

    const std::vector<uint8_t> header = encodeRbj3Header(generation);
    const std::string headerStr(reinterpret_cast<const char*>(header.data()), header.size());
    platform::atomicWriteBytesFast(rowLogPath(copy.id), headerStr);
}

std::string BatchJournal::save(const BatchJob& job) {
    job.validate();
    platform::ScopedFileLock lock(lockPath());
    if (fs::is_regular_file(snapshotPath(job.id))) {
        try {
            (void)loadLocked(job.id);
        } catch (const BatchJournalError& err) {
            if (err.kind != BatchJournalErrorKind::CorruptEntry) throw;
            (void)quarantineLocked(job.id);
        }
    }
    const std::string generation = platform::generateUuidV4Lowercase();
    saveLocked(job, generation);
    return generation;
}

void BatchJournal::recordRow(const BatchJob& job, size_t rowIndex) {
    job.validate();
    if (rowIndex >= job.rows.size()) {
        throw BatchJournalError(BatchJournalErrorKind::InvalidArgument, "Row index out of range");
    }
    platform::ScopedFileLock lock(lockPath());
    const fs::path snap = snapshotPath(job.id);
    const fs::path logP = rowLogPath(job.id);

    std::string expectedGen = job.generation;
    std::string currentLogGen;
    bool needReset = expectedGen.empty() || !fs::is_regular_file(snap) || !fs::is_regular_file(logP);
    if (!needReset) {
        try {
            const std::string bytes = platform::readFileBytes(logP);
            const std::vector<uint8_t> vec(bytes.begin(), bytes.end());
            if (!readLogHeaderGeneration(vec, currentLogGen) || currentLogGen != expectedGen) {
                needReset = true;
            }
        } catch (...) {
            needReset = true;
        }
    }
    if (needReset) {
        const std::string newGen = platform::generateUuidV4Lowercase();
        saveLocked(job, newGen);
        return;
    }

    const std::vector<uint8_t> frame = encodeRbj3RowFrame(static_cast<int>(rowIndex), job.rows[rowIndex]);
    std::ofstream out(logP, std::ios::binary | std::ios::app);
    if (!out) {
        throw BatchJournalError(BatchJournalErrorKind::IoError, "Cannot open batch row log for append");
    }
    out.write(reinterpret_cast<const char*>(frame.data()), static_cast<std::streamsize>(frame.size()));
    out.flush();
    if (!out) {
        throw BatchJournalError(BatchJournalErrorKind::IoError, "Failed appending to batch row log");
    }
}

std::optional<BatchJob> BatchJournal::loadLocked(const std::string& id) {
    if (!isValidId(id)) {
        throw BatchJournalError(BatchJournalErrorKind::InvalidArgument, "Invalid job id");
    }
    const fs::path snap = snapshotPath(id);
    std::error_code ec;
    if (!fs::is_regular_file(snap, ec)) return std::nullopt;

    const std::string snapBytes = platform::readFileBytes(snap);
    std::vector<uint8_t> logVec;
    const fs::path logP = rowLogPath(id);
    if (fs::is_regular_file(logP, ec)) {
        const std::string logStr = platform::readFileBytes(logP);
        logVec.assign(logStr.begin(), logStr.end());
    }

    if (isUnsupportedFutureJournal(snapBytes, kMaxJsonJobVersion)) {
        throw BatchJournalError(BatchJournalErrorKind::UnsupportedFuture, "Unsupported future batch journal version");
    }

    try {
        const Json root = Json::parse(snapBytes);
        BatchJob job = BatchJob::fromJson(root);
        if (!logVec.empty() && !job.generation.empty()) {
            replayRbj3RowLog(job, job.generation, logVec);
        }
        applyRecoveryToJob(job);
        return job;
    } catch (const BatchJournalError& err) {
        if (err.kind == BatchJournalErrorKind::UnsupportedFuture) throw;
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, err.what());
    } catch (const std::exception& err) {
        throw BatchJournalError(BatchJournalErrorKind::CorruptEntry, err.what());
    }
}

std::optional<BatchJob> BatchJournal::load(const std::string& id) {
    platform::ScopedFileLock lock(lockPath());
    return loadLocked(id);
}

std::vector<std::string> BatchJournal::quarantineLocked(const std::string& id) {
    const std::string ts = formatUtcTimestampCompact();
    std::vector<std::string> moved;
    auto uniqueTarget = [&](const std::string& baseName) -> fs::path {
        const std::string prefix = baseName + ".corrupt-" + ts;
        fs::path target = directory_ / prefix;
        int suffix = 1;
        std::error_code ec;
        while (fs::exists(target, ec)) {
            target = directory_ / (prefix + "-" + std::to_string(suffix++));
        }
        return target;
    };
    auto isolate = [&](const fs::path& src) {
        std::error_code ec;
        if (!fs::exists(src, ec)) return;
        const fs::path dst = uniqueTarget(platform::pathToUtf8(src.filename()));
        fs::rename(src, dst, ec);
        if (ec) {
            throw BatchJournalError(BatchJournalErrorKind::IoError, "Cannot isolate corrupt batch entry");
        }
        moved.push_back(platform::pathToUtf8(dst.filename()));
    };
    isolate(snapshotPath(id));
    isolate(rowLogPath(id));
    isolate(jobSubdirPath(id));
    lastQuarantinedPaths_ = moved;
    return moved;
}

std::vector<std::string> BatchJournal::quarantine(const std::string& id) {
    if (!isValidId(id)) throw BatchJournalError(BatchJournalErrorKind::InvalidArgument, "Invalid job id");
    platform::ScopedFileLock lock(lockPath());
    return quarantineLocked(id);
}

void BatchJournal::discard(const std::string& id) {
    if (!isValidId(id)) return;
    platform::ScopedFileLock lock(lockPath());
    std::error_code ec;
    fs::remove(snapshotPath(id), ec);
    fs::remove(rowLogPath(id), ec);
    fs::remove_all(jobSubdirPath(id), ec);
}

std::vector<std::string> BatchJournal::pending() {
    platform::ScopedFileLock lock(lockPath());
    std::vector<std::string> result;
    std::vector<std::string> ids;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(directory_, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const fs::path p = entry.path();
        if (p.extension() == ".json") {
            ids.push_back(platform::pathToUtf8(p.stem()));
        }
    }
    std::sort(ids.begin(), ids.end());
    for (const auto& id : ids) {
        try {
            auto loaded = loadLocked(id);
            if (!loaded.has_value()) continue;
            if (!loaded->rows.empty()) {
                const bool allDone = std::all_of(loaded->rows.begin(), loaded->rows.end(),
                    [](const BatchRow& r) { return r.status == BatchRowStatus::Succeeded; });
                if (allDone) {
                    fs::remove(snapshotPath(id), ec);
                    fs::remove(rowLogPath(id), ec);
                    fs::remove_all(jobSubdirPath(id), ec);
                    continue;
                }
                result.push_back(id);
            }
        } catch (const BatchJournalError& err) {
            if (err.kind != BatchJournalErrorKind::CorruptEntry) throw;
            (void)quarantineLocked(id);
        }
    }
    return result;
}

} // namespace sony2fuji::batch
