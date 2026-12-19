#include "domain/store/edit_store_internal.h"

#include "domain/recipe/adjustment_field_spec.generated.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace sony2fuji {
namespace store {

using platform::StoreError;

// ---------------------------------------------------------------------------
// Shared Strict JSON & Validation Implementations
// ---------------------------------------------------------------------------

bool isIntegerLiteral(const std::string& lit) {
    if (lit.empty()) return false;
    size_t i = (lit[0] == '-') ? 1 : 0;
    if (i >= lit.size()) return false;
    for (; i < lit.size(); ++i) {
        if (lit[i] < '0' || lit[i] > '9') return false;
    }
    return true;
}

bool isVersionOneLiteral(const JsonNode* node) {
    if (node == nullptr || node->kind != JsonNode::Kind::Number || !isIntegerLiteral(node->numberLiteral)) {
        return false;
    }
    try {
        size_t pos = 0;
        const long long val = std::stoll(node->numberLiteral, &pos);
        return pos == node->numberLiteral.size() && val == 1;
    } catch (const std::exception&) {
        return false;
    }
}

StrictJsonScanner::StrictJsonScanner(const std::string& bytes) : data_(bytes) {
    if (data_.size() >= 3 &&
        static_cast<unsigned char>(data_[0]) == 0xEF &&
        static_cast<unsigned char>(data_[1]) == 0xBB &&
        static_cast<unsigned char>(data_[2]) == 0xBF) {
        idx_ = 3;
    }
}

void StrictJsonScanner::skipWs() {
    while (idx_ < data_.size()) {
        const char c = data_[idx_];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            ++idx_;
        } else {
            break;
        }
    }
}

uint32_t StrictJsonScanner::parseHex4() {
    if (idx_ + 4 > data_.size()) {
        throw StoreError(6, "output_io_error", "Truncated \\u escape in JSON");
    }
    auto isHex = [](char c, uint32_t& out) {
        if (c >= '0' && c <= '9') { out = static_cast<uint32_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = static_cast<uint32_t>(10 + c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { out = static_cast<uint32_t>(10 + c - 'A'); return true; }
        return false;
    };
    uint32_t val = 0;
    for (int i = 0; i < 4; ++i) {
        uint32_t d = 0;
        if (!isHex(data_[idx_ + static_cast<size_t>(i)], d)) {
            throw StoreError(6, "output_io_error", "Invalid hex digit in \\u escape");
        }
        val = (val << 4) | d;
    }
    idx_ += 4;
    return val;
}

std::string StrictJsonScanner::parseString() {
    ++idx_; // consume opening '"'
    std::string out;
    while (idx_ < data_.size()) {
        const unsigned char b = static_cast<unsigned char>(data_[idx_]);
        if (b == '"') {
            ++idx_;
            return out;
        }
        if (b == '\\') {
            ++idx_;
            if (idx_ >= data_.size()) {
                throw StoreError(6, "output_io_error", "Unterminated escape in JSON");
            }
            const char esc = data_[idx_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    const uint32_t code = parseHex4();
                    if (code >= 0xD800 && code <= 0xDBFF) {
                        if (idx_ + 2 > data_.size() || data_[idx_] != '\\' || data_[idx_ + 1] != 'u') {
                            throw StoreError(6, "output_io_error", "Missing low surrogate in JSON");
                        }
                        idx_ += 2;
                        const uint32_t low = parseHex4();
                        if (low < 0xDC00 || low > 0xDFFF) {
                            throw StoreError(6, "output_io_error", "Invalid low surrogate in JSON");
                        }
                        const uint32_t cp = 0x10000 + (((code - 0xD800) << 10) | (low - 0xDC00));
                        appendUtf8Codepoint(out, cp);
                    } else if (code >= 0xDC00 && code <= 0xDFFF) {
                        throw StoreError(6, "output_io_error", "Lone low surrogate in JSON");
                    } else {
                        appendUtf8Codepoint(out, code);
                    }
                    break;
                }
                default:
                    throw StoreError(6, "output_io_error", "Invalid escape sequence in JSON");
            }
        } else {
            if (b < 0x20) {
                throw StoreError(6, "output_io_error", "Unescaped control char in JSON string");
            }
            size_t len = 1;
            uint32_t cp = b;
            if (b < 0x80) {
                len = 1;
            } else if ((b & 0xE0) == 0xC0) {
                if (idx_ + 1 >= data_.size()) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                const unsigned char b1 = static_cast<unsigned char>(data_[idx_ + 1]);
                if ((b1 & 0xC0) != 0x80) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                cp = (static_cast<uint32_t>(b & 0x1F) << 6) | (b1 & 0x3F);
                if (cp < 0x80) throw StoreError(6, "output_io_error", "Overlong UTF-8 in JSON");
                len = 2;
            } else if ((b & 0xF0) == 0xE0) {
                if (idx_ + 2 >= data_.size()) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                const unsigned char b1 = static_cast<unsigned char>(data_[idx_ + 1]);
                const unsigned char b2 = static_cast<unsigned char>(data_[idx_ + 2]);
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                cp = (static_cast<uint32_t>(b & 0x0F) << 12) | (static_cast<uint32_t>(b1 & 0x3F) << 6) | (b2 & 0x3F);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                len = 3;
            } else if ((b & 0xF8) == 0xF0) {
                if (idx_ + 3 >= data_.size()) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                const unsigned char b1 = static_cast<unsigned char>(data_[idx_ + 1]);
                const unsigned char b2 = static_cast<unsigned char>(data_[idx_ + 2]);
                const unsigned char b3 = static_cast<unsigned char>(data_[idx_ + 3]);
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
                    throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                cp = (static_cast<uint32_t>(b & 0x07) << 18) | (static_cast<uint32_t>(b1 & 0x3F) << 12) |
                     (static_cast<uint32_t>(b2 & 0x3F) << 6) | (b3 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) throw StoreError(6, "output_io_error", "Invalid UTF-8 in JSON");
                len = 4;
            } else {
                throw StoreError(6, "output_io_error", "Invalid UTF-8 byte in JSON");
            }
            out.append(data_, idx_, len);
            idx_ += len;
        }
    }
    throw StoreError(6, "output_io_error", "Unterminated JSON string");
}

JsonNode StrictJsonScanner::parseValue(int depth) {
    if (depth > 64) {
        throw StoreError(6, "output_io_error", "JSON nesting depth exceeded");
    }
    skipWs();
    if (idx_ >= data_.size()) {
        throw StoreError(6, "output_io_error", "Unexpected end of JSON");
    }
    const size_t start = idx_;
    const unsigned char b = static_cast<unsigned char>(data_[idx_]);
    if (b == '{') {
        ++idx_;
        JsonNode node;
        node.kind = JsonNode::Kind::Object;
        node.start = start;
        std::unordered_set<std::string> seen;
        skipWs();
        if (idx_ < data_.size() && data_[idx_] == '}') {
            ++idx_;
            node.end = idx_;
            return node;
        }
        while (true) {
            skipWs();
            if (idx_ >= data_.size() || data_[idx_] != '"') {
                throw StoreError(6, "output_io_error", "Expected JSON object key string");
            }
            std::string key = parseString();
            skipWs();
            if (idx_ >= data_.size() || data_[idx_] != ':') {
                throw StoreError(6, "output_io_error", "Expected ':' after JSON object key");
            }
            ++idx_;
            JsonNode child = parseValue(depth + 1);
            node.nestedDuplicateKey = node.nestedDuplicateKey || child.nestedDuplicateKey;
            if (!seen.insert(key).second) {
                node.ownDuplicateKey = true;
            }
            node.members.emplace_back(std::move(key), std::move(child));
            skipWs();
            if (idx_ < data_.size() && data_[idx_] == '}') {
                ++idx_;
                break;
            }
            if (idx_ >= data_.size() || data_[idx_] != ',') {
                throw StoreError(6, "output_io_error", "Expected ',' or '}' in JSON object");
            }
            ++idx_;
        }
        node.end = idx_;
        node.nestedDuplicateKey = node.nestedDuplicateKey || node.ownDuplicateKey;
        return node;
    }
    if (b == '[') {
        ++idx_;
        JsonNode node;
        node.kind = JsonNode::Kind::Array;
        node.start = start;
        skipWs();
        if (idx_ < data_.size() && data_[idx_] == ']') {
            ++idx_;
            node.end = idx_;
            return node;
        }
        while (true) {
            JsonNode item = parseValue(depth + 1);
            node.nestedDuplicateKey = node.nestedDuplicateKey || item.nestedDuplicateKey;
            node.items.push_back(std::move(item));
            skipWs();
            if (idx_ < data_.size() && data_[idx_] == ']') {
                ++idx_;
                break;
            }
            if (idx_ >= data_.size() || data_[idx_] != ',') {
                throw StoreError(6, "output_io_error", "Expected ',' or ']' in JSON array");
            }
            ++idx_;
        }
        node.end = idx_;
        return node;
    }
    if (b == '"') {
        JsonNode node;
        node.kind = JsonNode::Kind::String;
        node.start = start;
        node.stringVal = parseString();
        node.end = idx_;
        return node;
    }
    if (b == 't' && data_.compare(start, 4, "true") == 0) {
        idx_ = start + 4;
        JsonNode node;
        node.kind = JsonNode::Kind::Boolean;
        node.start = start;
        node.end = idx_;
        node.boolVal = true;
        return node;
    }
    if (b == 'f' && data_.compare(start, 5, "false") == 0) {
        idx_ = start + 5;
        JsonNode node;
        node.kind = JsonNode::Kind::Boolean;
        node.start = start;
        node.end = idx_;
        node.boolVal = false;
        return node;
    }
    if (b == 'n' && data_.compare(start, 4, "null") == 0) {
        idx_ = start + 4;
        JsonNode node;
        node.kind = JsonNode::Kind::Null;
        node.start = start;
        node.end = idx_;
        return node;
    }
    while (idx_ < data_.size()) {
        const char c = data_[idx_];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') {
            ++idx_;
        } else {
            break;
        }
    }
    const std::string lit = data_.substr(start, idx_ - start);
    auto isValidNumberLiteral = [](const std::string& s) {
        size_t i = 0;
        const size_t n = s.size();
        if (i < n && s[i] == '-') ++i;
        if (i >= n || s[i] < '0' || s[i] > '9') return false;
        if (s[i] == '0') {
            ++i;
            if (i < n && s[i] >= '0' && s[i] <= '9') return false;
        } else {
            while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i < n && s[i] == '.') {
            ++i;
            if (i >= n || s[i] < '0' || s[i] > '9') return false;
            while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i < n && (s[i] == 'e' || s[i] == 'E')) {
            ++i;
            if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
            if (i >= n || s[i] < '0' || s[i] > '9') return false;
            while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
        }
        return i == n;
    };
    if (!isValidNumberLiteral(lit)) {
        throw StoreError(6, "output_io_error", "Invalid JSON token");
    }
    JsonNode node;
    node.kind = JsonNode::Kind::Number;
    node.start = start;
    node.end = idx_;
    node.numberLiteral = lit;
    return node;
}

JsonNode StrictJsonScanner::scanRoot() {
    JsonNode root = parseValue(0);
    skipWs();
    if (idx_ != data_.size()) {
        throw StoreError(6, "output_io_error", "Trailing content in JSON");
    }
    return root;
}

bool timestampsAreIntegers(const JsonNode& node) {
    if (node.kind == JsonNode::Kind::Object) {
        for (const auto& [k, child] : node.members) {
            if (k == "created_at" || k == "updated_at") {
                if (child.kind != JsonNode::Kind::Number || !isIntegerLiteral(child.numberLiteral)) {
                    return false;
                }
            }
            if (!timestampsAreIntegers(child)) return false;
        }
    } else if (node.kind == JsonNode::Kind::Array) {
        for (const auto& item : node.items) {
            if (!timestampsAreIntegers(item)) return false;
        }
    }
    return true;
}

Json parseStrictJsonObject(const std::string& rawBytes, int errorStatus, const std::string& errorCode) {
    try {
        StrictJsonScanner scanner(rawBytes);
        const JsonNode root = scanner.scanRoot();
        if (root.nestedDuplicateKey) {
            throw StoreError(errorStatus, errorCode, "Duplicate JSON keys are forbidden");
        }
        if (root.kind != JsonNode::Kind::Object) {
            throw StoreError(errorStatus, errorCode, "JSON root must be an object");
        }
        return Json::parse(rawBytes.substr(root.start, root.end - root.start));
    } catch (const StoreError& err) {
        throw StoreError(errorStatus, errorCode, err.what());
    } catch (const std::exception& err) {
        throw StoreError(errorStatus, errorCode, err.what());
    }
}

bool isCanonicalUuidLower(const std::string& s) {
    if (s.size() != 36) return false;
    for (size_t i = 0; i < 36; ++i) {
        const char c = s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else {
            const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            if (!hex) return false;
        }
    }
    return true;
}

bool hasControlChars(const std::string& s) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(s.data());
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char b = bytes[i];
        if (b < 0x20 || b == 0x7F) return true;
        if (b == 0xC2 && i + 1 < s.size()) {
            const unsigned char b1 = bytes[i + 1];
            if (b1 >= 0x80 && b1 <= 0x9F) return true;
        }
    }
    return false;
}

bool isFiniteNumberJson(const Json& j) {
    if (!j.is_number() || j.is_boolean()) return false;
    const double v = j.get<double>();
    return std::isfinite(v);
}

bool isStrictIntJson(const Json& j, int64_t& out) {
    if (!j.is_number_integer() || j.is_boolean()) return false;
    if (j.is_number_unsigned()) {
        const uint64_t u = j.get<uint64_t>();
        if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return false;
        out = static_cast<int64_t>(u);
        return true;
    }
    out = j.get<int64_t>();
    return true;
}

double roundDigits(double value, int digits) {
    const double scale = std::pow(10.0, digits);
    const double r = std::round(value * scale) / scale;
    return r == 0.0 ? 0.0 : r;
}

std::string asciiLower(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string dumpCompactJson(const Json& j) {
    return j.dump(-1, ' ', false, Json::error_handler_t::strict);
}

void normalizeNegativeZeroJson(Json& j) {
    if (j.is_number_float()) {
        const double v = j.get<double>();
        if (v == 0.0 && std::signbit(v)) {
            j = 0.0;
        }
    } else if (j.is_array()) {
        for (auto& item : j) normalizeNegativeZeroJson(item);
    } else if (j.is_object()) {
        for (auto& item : j.items()) normalizeNegativeZeroJson(item.value());
    }
}

std::string encodeRawMapSorted(const std::map<std::string, std::string>& slices) {
    std::string out = "{";
    bool first = true;
    for (const auto& [k, raw] : slices) {
        if (!first) out.push_back(',');
        first = false;
        out += dumpCompactJson(Json(k));
        out.push_back(':');
        out += raw;
    }
    out.push_back('}');
    return out;
}

namespace {

using FieldValueType = adjustment_field_spec::ValueType;

struct TransferFieldSpec {
    FieldValueType valueType;
    bool nullable;
    bool hasMin;
    double minVal;
    bool hasMax;
    double maxVal;
    bool exclusiveMin;
    bool exclusiveMax;
    bool nonEmpty;
    bool hdrOnly;
    std::vector<std::string> strEnum;
    std::vector<int> intEnum;
};

const std::unordered_map<std::string, TransferFieldSpec>& transferFieldSpecs() {
    static const std::unordered_map<std::string, TransferFieldSpec> specs = [] {
        std::unordered_map<std::string, TransferFieldSpec> m;
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            m.emplace(f.id, TransferFieldSpec{
                f.valueType, f.nullable, f.hasMin, f.minVal, f.hasMax, f.maxVal,
                f.exclusiveMin, f.exclusiveMax, f.nonEmpty, f.hdrOnly,
                std::vector<std::string>(f.allowedStrings, f.allowedStrings + f.allowedStringCount),
                std::vector<int>(f.allowedInts, f.allowedInts + f.allowedIntCount)});
        }
        return m;
    }();
    return specs;
}

void validateScalarAgainstProto(const std::string& key, const Json& val, const TransferFieldSpec& spec) {
    switch (spec.valueType) {
        case FieldValueType::Boolean:
            if (!val.is_boolean()) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' must be a boolean");
            }
            return;
        case FieldValueType::Integer: {
            int64_t iv = 0;
            if (!isStrictIntJson(val, iv)) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' must be an integer");
            }
            if (spec.hasMin && iv < static_cast<int64_t>(spec.minVal)) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' below minimum");
            }
            if (spec.hasMax && iv > static_cast<int64_t>(spec.maxVal)) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' exceeds maximum");
            }
            if (!spec.intEnum.empty() && std::find(spec.intEnum.begin(), spec.intEnum.end(), static_cast<int>(iv)) == spec.intEnum.end()) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' has invalid integer enum value");
            }
            return;
        }
        case FieldValueType::Number: {
            if (!isFiniteNumberJson(val)) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' must be a finite number");
            }
            const double num = val.get<double>();
            if (spec.hasMin) {
                if (spec.exclusiveMin ? !(num > spec.minVal) : (num < spec.minVal)) {
                    throw StoreError(2, "invalid_argument", "Field '" + key + "' below minimum");
                }
            }
            if (spec.hasMax) {
                if (spec.exclusiveMax ? !(num < spec.maxVal) : (num > spec.maxVal)) {
                    throw StoreError(2, "invalid_argument", "Field '" + key + "' exceeds maximum");
                }
            }
            return;
        }
        case FieldValueType::String: {
            if (!val.is_string()) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' must be a string");
            }
            const std::string s = val.get<std::string>();
            if (spec.nonEmpty && s.empty()) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' must be nonempty");
            }
            if (!spec.strEnum.empty() && std::find(spec.strEnum.begin(), spec.strEnum.end(), s) == spec.strEnum.end()) {
                throw StoreError(2, "invalid_argument", "Field '" + key + "' has invalid enum value");
            }
            return;
        }
        case FieldValueType::Object:
            throw StoreError(2, "invalid_argument", "Unhandled object field '" + key + "'");
    }
}

} // namespace

std::unordered_set<std::string> hdrSupportedFields(int version) {
    std::unordered_set<std::string> out = {
        "light.exposure", "light.contrast", "light.highlights", "light.shadows",
        "color.saturation", "hdr.relative_temperature", "hdr.relative_tint",
        "geometry.crop.x", "geometry.crop.y", "geometry.crop.width", "geometry.crop.height",
        "geometry.quarter_turns", "geometry.flip_horizontal", "geometry.flip_vertical",
        "geometry.straighten_degrees", "geometry.perspective.horizontal", "geometry.perspective.vertical",
        "hdr.camera_development",
    };
    if (version >= 2) {
        out.insert({"tone.black_point", "tone.white_point", "light.s_curve", "light.curve"});
    }
    if (version >= 3) {
        out.insert({"color.vibrance", "color.grading.shadows", "color.grading.midtones", "color.grading.highlights"});
        for (const char* axis : {"hue", "saturation", "lightness"}) {
            for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
                out.insert(std::string("color.hsl.") + axis + "." + ch);
            }
        }
    }
    if (version >= 4) {
        out.insert({"hdr.peak_limit_ev", "hdr.sdr_exposure_ev", "hdr.sdr_contrast", "hdr.sdr_saturation"});
    }
    if (version >= 5) {
        out.insert({
            "effects.vignette.amount", "effects.vignette.midpoint", "effects.vignette.roundness",
            "effects.vignette.feather", "effects.vignette.highlights",
            "effects.grain.amount", "effects.grain.size", "effects.grain.roughness",
        });
    }
    if (version >= 6) {
        out.insert({"detail.sharpening", "effects.clarity", "effects.dehaze", "detail.denoise.post_rgb"});
    }
    if (version >= 7) {
        out.insert("hdr.look");
    }
    if (version >= 9) {
        out.insert({
            "light.curve.apply_to_luminosity", "light.curve.parametric",
            "color.grading.global", "color.grading.blending", "color.grading.balance",
        });
    }
    return out;
}

Json validateToneCurveShape(const Json& obj, const std::string& fieldName) {
    if (!obj.is_object()) {
        throw StoreError(2, "invalid_argument", fieldName + " must contain exactly mode and points");
    }
    if (obj.size() != 2 || !obj.contains("mode") || !obj.contains("points")) {
        throw StoreError(2, "invalid_argument", fieldName + " must contain exactly mode and points");
    }
    if (!obj.at("mode").is_string()) {
        throw StoreError(2, "invalid_argument", fieldName + ".mode must be legacy or custom");
    }
    const std::string mode = obj.at("mode").get<std::string>();
    if (mode != "legacy" && mode != "custom") {
        throw StoreError(2, "invalid_argument", fieldName + ".mode must be legacy or custom");
    }
    const Json& points = obj.at("points");
    if (!points.is_array()) {
        throw StoreError(2, "invalid_argument", fieldName + ".points must be an array");
    }
    if (mode == "legacy") {
        if (!points.empty()) {
            throw StoreError(2, "invalid_argument", fieldName + ".points must be empty when mode is legacy");
        }
        return Json{{"mode", "legacy"}, {"points", Json::array()}};
    }
    if (points.size() < 2 || points.size() > 33) {
        throw StoreError(2, "invalid_argument", fieldName + ".points must contain 2..33 points when mode is custom");
    }
    Json outPoints = Json::array();
    double prevX = -1.0;
    double prevY = -1.0;
    for (size_t i = 0; i < points.size(); ++i) {
        const Json& pt = points[i];
        if (!pt.is_array() || pt.size() != 2 || !isFiniteNumberJson(pt[0]) || !isFiniteNumberJson(pt[1])) {
            throw StoreError(2, "invalid_argument", fieldName + ".points[" + std::to_string(i) + "] must be [x, y]");
        }
        const double x = pt[0].get<double>();
        const double y = pt[1].get<double>();
        if (x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0) {
            throw StoreError(2, "invalid_argument", fieldName + ".points[" + std::to_string(i) + "] coordinates must be in [0, 1]");
        }
        if (i > 0) {
            if (x <= prevX) {
                throw StoreError(2, "invalid_argument", fieldName + ".points x values must be strictly increasing");
            }
            if (y < prevY) {
                throw StoreError(2, "invalid_argument", fieldName + ".points y values must be non-decreasing");
            }
        }
        prevX = x;
        prevY = y;
        outPoints.push_back(Json::array({x, y}));
    }
    return Json{{"mode", "custom"}, {"points", std::move(outPoints)}};
}

void requireHdrCurveEndpoints(const Json& curve, const std::string& fieldName, int hdrProcessingVersion) {
    if (curve.at("mode") != "custom") return;
    const auto& pts = curve.at("points");
    const auto& first = pts[0];
    const auto& last = pts[pts.size() - 1];
    if (hdrProcessingVersion < 9 && (first[1].get<double>() != 0.0 || last[1].get<double>() != 1.0)) {
        throw StoreError(2, "invalid_argument", "Free curve endpoints on " + fieldName + " require hdr_processing_version >= 9");
    }
    if (hdrProcessingVersion < 10 && (first[0].get<double>() != 0.0 || last[0].get<double>() != 1.0)) {
        throw StoreError(2, "invalid_argument", "Free curve endpoint x on " + fieldName + " requires hdr_processing_version >= 10");
    }
}

Json validateParametricCurve(const Json& pIn, const std::string& fieldName) {
    static const std::array<std::pair<const char*, std::pair<double, double>>, 7> kBounds = {{
        {"highlights", {-100.0, 100.0}},
        {"lights", {-100.0, 100.0}},
        {"darks", {-100.0, 100.0}},
        {"shadows", {-100.0, 100.0}},
        {"split_shadow", {0.05, 0.45}},
        {"split_midtone", {0.25, 0.75}},
        {"split_highlight", {0.55, 0.95}},
    }};
    if (!pIn.is_object() || pIn.size() != kBounds.size()) {
        throw StoreError(2, "invalid_argument", fieldName + " must contain exact parametric curve keys");
    }
    Json out = Json::object();
    for (const auto& [k, bounds] : kBounds) {
        if (!pIn.contains(k)) {
            throw StoreError(2, "invalid_argument", fieldName + " missing key " + k);
        }
        const Json& val = pIn.at(k);
        if (!isFiniteNumberJson(val)) {
            throw StoreError(2, "invalid_argument", fieldName + "." + k + " must be finite");
        }
        const double num = val.get<double>();
        if (num < bounds.first || num > bounds.second) {
            throw StoreError(2, "invalid_argument", fieldName + "." + k + " out of range");
        }
        out[k] = num;
    }
    const double sShadow = out.at("split_shadow").get<double>();
    const double sMid = out.at("split_midtone").get<double>();
    const double sHigh = out.at("split_highlight").get<double>();
    if (sShadow + 0.02 > sMid || sMid + 0.02 > sHigh) {
        throw StoreError(2, "invalid_argument", fieldName + " split points must maintain at least 0.02 separation");
    }
    return out;
}

GradingWheelVal validateGradingWheel(const Json& val, const std::string& fieldName) {
    if (!val.is_object() || !val.contains("hue") || !val.contains("saturation")) {
        throw StoreError(2, "invalid_argument", fieldName + " must be a grading wheel object");
    }
    for (const auto& item : val.items()) {
        if (item.key() != "hue" && item.key() != "saturation" && item.key() != "luminance") {
            throw StoreError(2, "invalid_argument", fieldName + " contains unexpected key: " + item.key());
        }
    }
    const Json& hueJ = val.at("hue");
    const Json& satJ = val.at("saturation");
    if (!isFiniteNumberJson(hueJ) || hueJ.get<double>() < 0.0 || hueJ.get<double>() >= 360.0) {
        throw StoreError(2, "invalid_argument", fieldName + ".hue must be in [0, 360)");
    }
    if (!isFiniteNumberJson(satJ) || satJ.get<double>() < 0.0 || satJ.get<double>() > 100.0) {
        throw StoreError(2, "invalid_argument", fieldName + ".saturation must be in [0, 100]");
    }
    double lum = 0.0;
    if (val.contains("luminance")) {
        const Json& lumJ = val.at("luminance");
        if (!isFiniteNumberJson(lumJ) || lumJ.get<double>() < -100.0 || lumJ.get<double>() > 100.0) {
            throw StoreError(2, "invalid_argument", fieldName + ".luminance must be in [-100, 100]");
        }
        lum = lumJ.get<double>();
    }
    return GradingWheelVal{hueJ.get<double>(), satJ.get<double>(), lum};
}

void validateRecipeContext(const Json& rc) {
    if (!rc.is_object() || rc.size() != 3 || !rc.contains("id") || !rc.contains("strength") || !rc.contains("settings_version")) {
        throw StoreError(2, "invalid_argument", "recipe_context must contain id, strength, settings_version");
    }
    if (!rc.at("id").is_string() || rc.at("id").get<std::string>().empty()) {
        throw StoreError(2, "invalid_argument", "recipe_context.id must be a nonempty string");
    }
    if (!isFiniteNumberJson(rc.at("strength")) || rc.at("strength").get<double>() < 0.0 || rc.at("strength").get<double>() > 2.0) {
        throw StoreError(2, "invalid_argument", "recipe_context.strength must be in [0, 2]");
    }
    int64_t sv = 0;
    if (!isStrictIntJson(rc.at("settings_version"), sv) || (sv != 2 && sv != 3 && sv != 4 && sv != 5)) {
        throw StoreError(2, "invalid_argument", "recipe_context.settings_version must be 2, 3, 4, or 5");
    }
}

void validateOpticalDiffusionObject(const Json& val, const std::string& prefix) {
    if (!val.is_object()) {
        throw StoreError(2, "invalid_argument", prefix + " must be an object");
    }
    static const std::unordered_set<std::string> kAllowed = {
        "enabled", "family", "preset", "intensity", "focal_mm",
        "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery",
    };
    for (const auto& kv : val.items()) {
        if (kAllowed.find(kv.key()) == kAllowed.end()) {
            throw StoreError(2, "invalid_argument", prefix + " contains unexpected key: " + kv.key());
        }
    }
    if (!val.contains("enabled") || !val.at("enabled").is_boolean()) {
        throw StoreError(2, "invalid_argument", prefix + ".enabled must be a boolean");
    }
    auto checkOptStr = [&](const char* k) {
        if (!val.contains(k)) return;
        if (!val.at(k).is_string() || val.at(k).get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", prefix + "." + k + " must be a non-empty string");
        }
    };
    auto checkOptNum = [&](const Json& obj, const std::string& pfx, const char* k, double lo, double hi, bool allowNull = false) {
        if (!obj.contains(k)) return;
        const Json& node = obj.at(k);
        if (allowNull && node.is_null()) return;
        if (!isFiniteNumberJson(node)) {
            throw StoreError(2, "invalid_argument", pfx + "." + k + " must be a finite number");
        }
        const double v = node.get<double>();
        if (v < lo || v > hi) {
            throw StoreError(2, "invalid_argument", pfx + "." + k + " out of range");
        }
    };
    checkOptStr("family");
    checkOptStr("preset");
    checkOptNum(val, prefix, "intensity", 0.0, 3.0);
    checkOptNum(val, prefix, "focal_mm", 12.0, 300.0, true);
    if (val.contains("edge_mode")) {
        if (!val.at("edge_mode").is_string()) {
            throw StoreError(2, "invalid_argument", prefix + ".edge_mode must be a string");
        }
        const std::string mode = val.at("edge_mode").get<std::string>();
        if (mode != "mirrored" && mode != "repeated" && mode != "vignette") {
            throw StoreError(2, "invalid_argument", prefix + ".edge_mode is invalid");
        }
    }
    checkOptNum(val, prefix, "edge_gain", 0.0, 3.0);
    checkOptNum(val, prefix, "highlight_boost_ev", 0.0, 4.0);
    if (val.contains("highlight_recovery")) {
        const Json& hr = val.at("highlight_recovery");
        if (!hr.is_object()) {
            throw StoreError(2, "invalid_argument", prefix + ".highlight_recovery must be an object");
        }
        static const std::unordered_set<std::string> kHrKeys = {
            "enabled", "radius", "saturation", "clip_start",
        };
        for (const auto& kv : hr.items()) {
            if (kHrKeys.find(kv.key()) == kHrKeys.end()) {
                throw StoreError(2, "invalid_argument", prefix + ".highlight_recovery unexpected key: " + kv.key());
            }
        }
        if (hr.contains("enabled") && !hr.at("enabled").is_boolean()) {
            throw StoreError(2, "invalid_argument", prefix + ".highlight_recovery.enabled must be boolean");
        }
        const std::string hrPfx = prefix + ".highlight_recovery";
        checkOptNum(hr, hrPfx, "radius", 1.0, 32.0);
        checkOptNum(hr, hrPfx, "saturation", 0.0, 3.0);
        checkOptNum(hr, hrPfx, "clip_start", 0.5, 8.0);
    }
}

void validateFilmEmulsionObject(const Json& val, const std::string& prefix) {
    if (!val.is_object()) {
        throw StoreError(2, "invalid_argument", prefix + " must be an object");
    }
    static const std::unordered_set<std::string> kAllowed = {
        "enabled", "stock", "print_profile", "format", "strength",
        "exposure_ev", "halation", "grain", "lab", "acutance",
        "output_mode", "negative_scan",
    };
    for (const auto& kv : val.items()) {
        if (kAllowed.find(kv.key()) == kAllowed.end()) {
            throw StoreError(2, "invalid_argument", prefix + " contains unexpected key: " + kv.key());
        }
    }
    if (!val.contains("enabled") || !val.at("enabled").is_boolean()) {
        throw StoreError(2, "invalid_argument", prefix + ".enabled must be a boolean");
    }
    auto checkOptStr = [&](const char* k) {
        if (!val.contains(k)) return;
        if (!val.at(k).is_string() || val.at(k).get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", prefix + "." + k + " must be a non-empty string");
        }
    };
    auto checkOptNum = [&](const Json& obj, const std::string& pfx, const char* k, double lo, double hi, bool allowNull = false) {
        if (!obj.contains(k)) return;
        const Json& node = obj.at(k);
        if (allowNull && node.is_null()) return;
        if (!isFiniteNumberJson(node)) {
            throw StoreError(2, "invalid_argument", pfx + "." + k + " must be a finite number");
        }
        const double v = node.get<double>();
        if (v < lo || v > hi) {
            throw StoreError(2, "invalid_argument", pfx + "." + k + " out of range");
        }
    };
    checkOptStr("stock");
    checkOptStr("print_profile");
    if (val.contains("format")) {
        static const std::unordered_set<std::string> kFormats = {
            "8mm", "16mm", "35mm", "135", "120", "645", "65mm", "6x7", "4x5",
        };
        if (!val.at("format").is_string() || kFormats.find(val.at("format").get<std::string>()) == kFormats.end()) {
            throw StoreError(2, "invalid_argument", prefix + ".format is invalid");
        }
    }
    checkOptNum(val, prefix, "strength", 0.0, 1.0);
    checkOptNum(val, prefix, "exposure_ev", -4.0, 4.0);
    if (val.contains("halation")) {
        const Json& hal = val.at("halation");
        if (!hal.is_object()) {
            throw StoreError(2, "invalid_argument", prefix + ".halation must be an object");
        }
        static const std::unordered_set<std::string> kHalKeys = {
            "enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio",
        };
        for (const auto& kv : hal.items()) {
            if (kHalKeys.find(kv.key()) == kHalKeys.end()) {
                throw StoreError(2, "invalid_argument", prefix + ".halation unexpected key: " + kv.key());
            }
        }
        if (hal.contains("enabled") && !hal.at("enabled").is_boolean()) {
            throw StoreError(2, "invalid_argument", prefix + ".halation.enabled must be boolean");
        }
        const std::string pfx = prefix + ".halation";
        checkOptNum(hal, pfx, "amount", 0.0, 2.5);
        checkOptNum(hal, pfx, "threshold_ev", -1.0, 5.0);
        checkOptNum(hal, pfx, "radius_scale", 0.25, 4.0);
        checkOptNum(hal, pfx, "amber_ratio", 0.0, 1.0);
    }
    if (val.contains("grain")) {
        const Json& gr = val.at("grain");
        if (!gr.is_object()) {
            throw StoreError(2, "invalid_argument", prefix + ".grain must be an object");
        }
        static const std::unordered_set<std::string> kGrKeys = {
            "enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed",
        };
        for (const auto& kv : gr.items()) {
            if (kGrKeys.find(kv.key()) == kGrKeys.end()) {
                throw StoreError(2, "invalid_argument", prefix + ".grain unexpected key: " + kv.key());
            }
        }
        if (gr.contains("enabled") && !gr.at("enabled").is_boolean()) {
            throw StoreError(2, "invalid_argument", prefix + ".grain.enabled must be boolean");
        }
        const std::string pfx = prefix + ".grain";
        checkOptNum(gr, pfx, "amount", 0.0, 2.5);
        checkOptNum(gr, pfx, "iso", 0.0, 6400.0, true);
        checkOptNum(gr, pfx, "chroma_coupling", 0.0, 1.0, true);
        checkOptNum(gr, pfx, "exposure_coupling", 0.0, 2.0);
        if (gr.contains("seed") && !gr.at("seed").is_null()) {
            int64_t seedVal = 0;
            if (!isStrictIntJson(gr.at("seed"), seedVal) || seedVal < 0 ||
                seedVal > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
                throw StoreError(2, "invalid_argument", pfx + ".seed must be a uint32 integer");
            }
        }
    }
    if (val.contains("lab")) {
        const Json& lab = val.at("lab");
        if (!lab.is_object()) {
            throw StoreError(2, "invalid_argument", prefix + ".lab must be an object");
        }
        static const std::unordered_set<std::string> kLabKeys = {"vibrance", "density", "separation"};
        for (const auto& kv : lab.items()) {
            if (kLabKeys.find(kv.key()) == kLabKeys.end()) {
                throw StoreError(2, "invalid_argument", prefix + ".lab unexpected key: " + kv.key());
            }
        }
        const std::string pfx = prefix + ".lab";
        checkOptNum(lab, pfx, "vibrance", -1.0, 1.0);
        checkOptNum(lab, pfx, "density", -1.0, 1.0);
        checkOptNum(lab, pfx, "separation", -1.0, 1.0);
    }
    if (val.contains("acutance")) {
        const Json& acu = val.at("acutance");
        if (!acu.is_object()) {
            throw StoreError(2, "invalid_argument", prefix + ".acutance must be an object");
        }
        static const std::unordered_set<std::string> kAcuKeys = {"enabled", "amount", "radius", "ringing"};
        for (const auto& kv : acu.items()) {
            if (kAcuKeys.find(kv.key()) == kAcuKeys.end()) {
                throw StoreError(2, "invalid_argument", prefix + ".acutance unexpected key: " + kv.key());
            }
        }
        if (acu.contains("enabled") && !acu.at("enabled").is_boolean()) {
            throw StoreError(2, "invalid_argument", prefix + ".acutance.enabled must be boolean");
        }
        const std::string pfx = prefix + ".acutance";
        checkOptNum(acu, pfx, "amount", 0.0, 1.5);
        checkOptNum(acu, pfx, "radius", 0.4, 6.0);
        checkOptNum(acu, pfx, "ringing", 0.0, 1.0);
    }
    if (val.contains("output_mode")) {
        if (!val.at("output_mode").is_string()) {
            throw StoreError(2, "invalid_argument", prefix + ".output_mode must be a string");
        }
        const auto om = val.at("output_mode").get<std::string>();
        if (om != "print" && om != "negative_scan") {
            throw StoreError(2, "invalid_argument", prefix + ".output_mode is invalid");
        }
    }
    if (val.contains("negative_scan")) {
        const Json& ns = val.at("negative_scan");
        if (!ns.is_object()) {
            throw StoreError(2, "invalid_argument", prefix + ".negative_scan must be an object");
        }
        static const std::unordered_set<std::string> kNsKeys = {
            "red_nm", "green_nm", "blue_nm", "bandwidth_nm",
            "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow",
        };
        for (const auto& kv : ns.items()) {
            if (kNsKeys.find(kv.key()) == kNsKeys.end()) {
                throw StoreError(2, "invalid_argument", prefix + ".negative_scan unexpected key: " + kv.key());
            }
        }
        const std::string pfx = prefix + ".negative_scan";
        checkOptNum(ns, pfx, "red_nm", 590.0, 700.0);
        checkOptNum(ns, pfx, "green_nm", 500.0, 590.0);
        checkOptNum(ns, pfx, "blue_nm", 410.0, 495.0);
        checkOptNum(ns, pfx, "bandwidth_nm", 10.0, 100.0);
        if (ns.contains("auto_wb")) {
            if (!ns.at("auto_wb").is_string()) {
                throw StoreError(2, "invalid_argument", pfx + ".auto_wb must be a string");
            }
            const auto awb = ns.at("auto_wb").get<std::string>();
            if (awb != "off" && awb != "smaller_cast") {
                throw StoreError(2, "invalid_argument", pfx + ".auto_wb is invalid");
            }
        }
        checkOptNum(ns, pfx, "exposure_ev", -4.0, 4.0);
        checkOptNum(ns, pfx, "contrast", 0.5, 2.0);
        checkOptNum(ns, pfx, "cyan", -1.0, 1.0);
        checkOptNum(ns, pfx, "magenta", -1.0, 1.0);
        checkOptNum(ns, pfx, "yellow", -1.0, 1.0);
    }
}

void validateTransferValues(
    const Json& values,
    bool isHdr,
    std::optional<int> hdrProcessingVersion,
    std::optional<bool> isRaw,
    const Json* recipeContext) {
    if (!values.is_object() || values.empty()) {
        throw StoreError(2, "invalid_argument", "Preset values must be a non-empty dictionary");
    }
    const auto& specs = transferFieldSpecs();

    if (isHdr) {
        if (isRaw.has_value() && *isRaw) {
            throw StoreError(2, "invalid_argument", "HDR presets require is_raw=false");
        }
        if (recipeContext != nullptr && !recipeContext->is_null()) {
            throw StoreError(2, "invalid_argument", "HDR presets cannot include recipe_context");
        }
        if (hdrProcessingVersion.has_value()) {
            const auto allowedHdr = hdrSupportedFields(*hdrProcessingVersion);
            for (const auto& item : values.items()) {
                if (allowedHdr.find(item.key()) == allowedHdr.end()) {
                    if (specs.find(item.key()) == specs.end()) {
                        throw StoreError(2, "invalid_argument", "Unknown adjustment transfer field: " + item.key());
                    }
                    throw StoreError(2, "invalid_argument",
                        "Field '" + item.key() + "' is not supported in hdr_processing_version=" + std::to_string(*hdrProcessingVersion));
                }
            }
        }
    }

    for (const auto& item : values.items()) {
        const std::string& key = item.key();
        const Json& val = item.value();
        const auto it = specs.find(key);
        if (it == specs.end()) {
            throw StoreError(2, "invalid_argument", "Unknown adjustment transfer field: " + key);
        }
        const TransferFieldSpec& spec = it->second;
        if (spec.hdrOnly && !isHdr) {
            throw StoreError(2, "invalid_argument", "HDR field '" + key + "' requires hdr_processing_version");
        }
        if (val.is_null()) {
            if (spec.nullable) continue;
            throw StoreError(2, "invalid_argument", "Field '" + key + "' is not nullable");
        }

        if (key == "color.grading.shadows" || key == "color.grading.midtones" ||
            key == "color.grading.highlights" || key == "color.grading.global") {
            const GradingWheelVal wheel = validateGradingWheel(val, key);
            if (isHdr && hdrProcessingVersion.has_value() && *hdrProcessingVersion < 9 && wheel.luminance != 0.0) {
                throw StoreError(2, "invalid_argument",
                    key + ".luminance is not supported in hdr_processing_version=" + std::to_string(*hdrProcessingVersion));
            }
        } else if (key == "looks.reference") {
            if (!val.is_object() || val.size() != 2 || !val.contains("kind") || !val.contains("id")) {
                throw StoreError(2, "invalid_argument", "looks.reference must contain exactly kind and id");
            }
            if (!val.at("kind").is_string()) {
                throw StoreError(2, "invalid_argument", "Invalid looks.reference.kind");
            }
            const std::string kind = val.at("kind").get<std::string>();
            if (kind != "neutral" && kind != "builtin" && kind != "managed" && kind != "recipe" && kind != "recipe_lut") {
                throw StoreError(2, "invalid_argument", "Invalid looks.reference.kind");
            }
            const Json& refId = val.at("id");
            if (kind == "neutral") {
                if (!refId.is_null()) {
                    throw StoreError(2, "invalid_argument", "looks.reference.id must be null when kind is neutral");
                }
            } else {
                if (!refId.is_string()) {
                    throw StoreError(2, "invalid_argument", "Invalid looks.reference.id");
                }
                const std::string s = refId.get<std::string>();
                if (s.empty() || s == "." || s == ".." || s.find('/') != std::string::npos || s.find('\\') != std::string::npos) {
                    throw StoreError(2, "invalid_argument", "Invalid looks.reference.id");
                }
            }
        } else if (key == "looks.optical_diffusion") {
            validateOpticalDiffusionObject(val, "looks.optical_diffusion");
        } else if (key == "looks.film_emulsion") {
            validateFilmEmulsionObject(val, "looks.film_emulsion");
        } else if (key == "light.curve") {
            if (!val.is_object() || !val.contains("mode") || !val.contains("points")) {
                throw StoreError(2, "invalid_argument", "light.curve must include mode and points");
            }
            for (const auto& kv : val.items()) {
                if (kv.key() != "mode" && kv.key() != "points" && kv.key() != "channels") {
                    throw StoreError(2, "invalid_argument", "light.curve contains unexpected key: " + kv.key());
                }
            }
            const Json masterCurve = validateToneCurveShape(
                Json{{"mode", val.at("mode")}, {"points", val.at("points")}},
                "light.curve");
            if (isHdr && hdrProcessingVersion.has_value()) {
                requireHdrCurveEndpoints(masterCurve, "light.curve", *hdrProcessingVersion);
            }
            if (val.contains("channels")) {
                if (isHdr && hdrProcessingVersion.has_value() && *hdrProcessingVersion < 8) {
                    throw StoreError(2, "invalid_argument",
                        "light.curve.channels is not supported in hdr_processing_version=" + std::to_string(*hdrProcessingVersion));
                }
                const Json& ch = val.at("channels");
                if (!ch.is_object()) {
                    throw StoreError(2, "invalid_argument", "light.curve.channels must be an object");
                }
                for (const auto& cItem : ch.items()) {
                    if (cItem.key() != "red" && cItem.key() != "green" && cItem.key() != "blue") {
                        throw StoreError(2, "invalid_argument", "light.curve.channels keys must be a subset of red, green, blue");
                    }
                    const Json chCurve = validateToneCurveShape(cItem.value(), "light.curve.channels." + cItem.key());
                    if (isHdr && hdrProcessingVersion.has_value()) {
                        requireHdrCurveEndpoints(chCurve, "light.curve.channels." + cItem.key(), *hdrProcessingVersion);
                    }
                }
            }
        } else if (key == "light.curve.parametric") {
            (void)validateParametricCurve(val, "light.curve.parametric");
        } else if (key == "color.point_color") {
            if (!val.is_object() || val.size() != 1 || !val.contains("swatches") || !val.at("swatches").is_array()) {
                throw StoreError(2, "invalid_argument", "color.point_color must contain only swatches array");
            }
            const Json& swatches = val.at("swatches");
            if (swatches.size() > 8) {
                throw StoreError(2, "invalid_argument", "color.point_color.swatches exceeds max 8");
            }
            static const std::unordered_set<std::string> kSwatchKeys = {
                "src_hue", "src_saturation", "src_luminance",
                "hue_shift", "saturation_shift", "luminance_shift", "variance",
                "range", "hue_range", "sat_range", "lum_range", "enabled",
            };
            for (const auto& sw : swatches) {
                if (!sw.is_object() || !sw.contains("src_hue") || !sw.contains("src_saturation") || !sw.contains("src_luminance")) {
                    throw StoreError(2, "invalid_argument", "color.point_color swatch requires src_hue, src_saturation, src_luminance");
                }
                for (const auto& sk : sw.items()) {
                    if (kSwatchKeys.find(sk.key()) == kSwatchKeys.end()) {
                        throw StoreError(2, "invalid_argument", "color.point_color swatch has unexpected key: " + sk.key());
                    }
                }
                auto checkNum = [&](const char* k, double lo, double hi, bool exHi = false) {
                    if (!sw.contains(k)) return;
                    if (!isFiniteNumberJson(sw.at(k))) throw StoreError(2, "invalid_argument", std::string("color.point_color.") + k + " must be finite");
                    const double v = sw.at(k).get<double>();
                    if (v < lo || (exHi ? v >= hi : v > hi)) throw StoreError(2, "invalid_argument", std::string("color.point_color.") + k + " out of range");
                };
                checkNum("src_hue", 0.0, 360.0, true);
                checkNum("src_saturation", 0.0, 1.0);
                checkNum("src_luminance", 0.0, 1.0);
                for (const char* k : {"hue_shift", "saturation_shift", "luminance_shift", "variance"}) checkNum(k, -100.0, 100.0);
                for (const char* k : {"range", "hue_range", "sat_range", "lum_range"}) checkNum(k, 0.0, 100.0);
                if (sw.contains("enabled") && !sw.at("enabled").is_boolean()) {
                    throw StoreError(2, "invalid_argument", "color.point_color.enabled must be boolean");
                }
            }
        } else if (key == "color.selective_color") {
            if (!val.is_object() || !val.contains("method") || !val.contains("bands") || val.size() != 2) {
                throw StoreError(2, "invalid_argument", "color.selective_color must contain method and bands");
            }
            if (!val.at("method").is_string() || (val.at("method").get<std::string>() != "relative" && val.at("method").get<std::string>() != "absolute")) {
                throw StoreError(2, "invalid_argument", "color.selective_color.method must be relative or absolute");
            }
            const Json& bands = val.at("bands");
            static const std::unordered_set<std::string> kBands = {
                "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
            };
            if (!bands.is_object() || bands.size() != kBands.size()) {
                throw StoreError(2, "invalid_argument", "color.selective_color.bands must contain all 9 bands");
            }
            for (const auto& bItem : bands.items()) {
                if (kBands.find(bItem.key()) == kBands.end()) {
                    throw StoreError(2, "invalid_argument", "color.selective_color unexpected band: " + bItem.key());
                }
                const Json& comp = bItem.value();
                if (!comp.is_object() || comp.size() != 4) {
                    throw StoreError(2, "invalid_argument", "color.selective_color band must contain cyan, magenta, yellow, black");
                }
                for (const char* ck : {"cyan", "magenta", "yellow", "black"}) {
                    if (!comp.contains(ck) || !isFiniteNumberJson(comp.at(ck)) ||
                        comp.at(ck).get<double>() < -100.0 || comp.at(ck).get<double>() > 100.0) {
                        throw StoreError(2, "invalid_argument", "color.selective_color component out of range");
                    }
                }
            }
        } else if (key == "color.bw.mixer") {
            static const std::unordered_set<std::string> kChannels = {
                "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
            };
            if (!val.is_object() || val.size() != kChannels.size()) {
                throw StoreError(2, "invalid_argument", "color.bw.mixer must contain all 8 channel keys");
            }
            for (const auto& item2 : val.items()) {
                if (kChannels.find(item2.key()) == kChannels.end() || !isFiniteNumberJson(item2.value()) ||
                    item2.value().get<double>() < -100.0 || item2.value().get<double>() > 100.0) {
                    throw StoreError(2, "invalid_argument", "color.bw.mixer channel out of range");
                }
            }
        } else if (key == "detail.denoise.wavelet") {
            if (!val.is_object() || val.size() != 5 ||
                !val.contains("enabled") || !val.contains("preset") ||
                !val.contains("luma") || !val.contains("chroma") || !val.contains("coarse")) {
                throw StoreError(2, "invalid_argument", "detail.denoise.wavelet has invalid keys");
            }
            if (!val.at("enabled").is_boolean() || !val.at("preset").is_string()) {
                throw StoreError(2, "invalid_argument", "Invalid detail.denoise.wavelet flags");
            }
            const std::string preset = val.at("preset").get<std::string>();
            if (preset != "detail" && preset != "clean" && preset != "custom") {
                throw StoreError(2, "invalid_argument", "Invalid detail.denoise.wavelet flags");
            }
            for (const char* k : {"luma", "chroma", "coarse"}) {
                if (!isFiniteNumberJson(val.at(k)) || val.at(k).get<double>() < 0.0 || val.at(k).get<double>() > 100.0) {
                    throw StoreError(2, "invalid_argument", std::string("detail.denoise.wavelet.") + k + " must be in [0, 100]");
                }
            }
        } else if (key == "hdr.look") {
            if (!val.is_object() || val.size() != 3 ||
                !val.contains("sha256") || !val.contains("name") || !val.contains("strength")) {
                throw StoreError(2, "invalid_argument", "hdr.look must contain sha256, name, strength");
            }
            if (!val.at("sha256").is_string()) {
                throw StoreError(2, "invalid_argument", "hdr.look.sha256 must be 64 lowercase hex characters");
            }
            const std::string sha = val.at("sha256").get<std::string>();
            if (sha.size() != 64 || !std::all_of(sha.begin(), sha.end(), [](unsigned char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                })) {
                throw StoreError(2, "invalid_argument", "hdr.look.sha256 must be 64 lowercase hex characters");
            }
            if (!val.at("name").is_string()) {
                throw StoreError(2, "invalid_argument", "hdr.look.name must be a valid string without control characters");
            }
            const std::string lookName = val.at("name").get<std::string>();
            if (hasControlChars(lookName) || lookName.empty() || lookName.size() > 512) {
                throw StoreError(2, "invalid_argument", "hdr.look.name invalid or UTF-8 byte length out of range");
            }
            if (!isFiniteNumberJson(val.at("strength")) || val.at("strength").get<double>() < 0.0 || val.at("strength").get<double>() > 2.0) {
                throw StoreError(2, "invalid_argument", "hdr.look.strength must be in [0, 2]");
            }
        } else if (key == "hdr.camera_development") {
            if (!val.is_object() || val.size() != 6 ||
                !val.contains("version") || !val.contains("white_balance_mode") ||
                !val.contains("temperature") || !val.contains("tint") ||
                !val.contains("exposure_reference") || !val.contains("fbdd_level")) {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid keys");
            }
            int64_t ver = 0;
            if (!isStrictIntJson(val.at("version"), ver) || ver != 1) {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid version");
            }
            if (!val.at("white_balance_mode").is_string()) {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid white_balance_mode");
            }
            const std::string wbMode = val.at("white_balance_mode").get<std::string>();
            if (wbMode != "as_shot" && wbMode != "temperature") {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid white_balance_mode");
            }
            if (!val.at("exposure_reference").is_string()) {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid exposure_reference");
            }
            const std::string expRef = val.at("exposure_reference").get<std::string>();
            if (expRef != "metadata" && expRef != "sensor") {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid exposure_reference");
            }
            int64_t fbdd = 0;
            if (!isStrictIntJson(val.at("fbdd_level"), fbdd) || fbdd < 0 || fbdd > 2) {
                throw StoreError(2, "invalid_argument", "hdr.camera_development has invalid fbdd_level");
            }
            if (!isFiniteNumberJson(val.at("temperature")) || !isFiniteNumberJson(val.at("tint"))) {
                throw StoreError(2, "invalid_argument", "hdr.camera_development temperature and tint must be finite numbers");
            }
            const double tempVal = val.at("temperature").get<double>();
            const double tintVal = val.at("tint").get<double>();
            if (wbMode == "as_shot") {
                if (tempVal != 0.0 || tintVal != 0.0) {
                    throw StoreError(2, "invalid_argument",
                        "hdr.camera_development temperature and tint must be 0.0 when white_balance_mode is as_shot");
                }
            } else {
                if (tempVal < 2000.0 || tempVal > 50000.0) {
                    throw StoreError(2, "invalid_argument", "hdr.camera_development.temperature out of range");
                }
                if (tintVal < -150.0 || tintVal > 150.0) {
                    throw StoreError(2, "invalid_argument", "hdr.camera_development.tint out of range");
                }
            }
        } else {
            validateScalarAgainstProto(key, val, spec);
        }
    }

    if (recipeContext != nullptr && !recipeContext->is_null()) {
        if (values.contains("looks.strength") &&
            values.at("looks.strength").get<double>() != recipeContext->at("strength").get<double>()) {
            throw StoreError(2, "invalid_argument", "looks.strength must match recipe_context.strength");
        }
        if (values.contains("looks.reference") && values.at("looks.reference").is_object()) {
            const Json& lr = values.at("looks.reference");
            if (lr.value("kind", "") == "recipe" && lr.value("id", "") != recipeContext->at("id").get<std::string>()) {
                throw StoreError(2, "invalid_argument", "looks.reference.id must match recipe_context.id");
            }
        }
    }

    if (isRaw.has_value() && !isHdr) {
        if (!*isRaw) {
            if (values.contains("light.exposure_mode") && values.at("light.exposure_mode") != "sensor") {
                throw StoreError(2, "invalid_argument", "Raster SDR presets require light.exposure_mode == 'sensor'");
            }
            if (values.contains("detail.denoise.raw_level") && values.at("detail.denoise.raw_level") != 0) {
                throw StoreError(2, "invalid_argument", "Raster SDR presets require detail.denoise.raw_level == 0");
            }
            if (values.contains("detail.denoise.post_rgb") && values.at("detail.denoise.post_rgb").get<double>() != 0.0) {
                throw StoreError(2, "invalid_argument", "Raster SDR presets require detail.denoise.post_rgb == 0");
            }
        }

        const bool hasWbMode = values.contains("color.white_balance.mode");
        const std::string wbMode = hasWbMode ? values.at("color.white_balance.mode").get<std::string>() : "";
        const bool hasTempNonNull = values.contains("color.white_balance.temperature_kelvin") &&
                                    !values.at("color.white_balance.temperature_kelvin").is_null();
        const bool hasTintNonNull = values.contains("color.white_balance.tint") &&
                                    !values.at("color.white_balance.tint").is_null();

        if (hasWbMode) {
            if (*isRaw && wbMode == "none") {
                throw StoreError(2, "invalid_argument", "RAW presets cannot use color.white_balance.mode == 'none'");
            }
            if (!*isRaw && (wbMode == "camera" || wbMode == "temperature")) {
                throw StoreError(2, "invalid_argument", "Raster presets cannot use camera or temperature white_balance.mode");
            }
        }
        if (!*isRaw && wbMode != "relative") {
            if (hasTempNonNull || (recipeContext == nullptr && hasTintNonNull)) {
                throw StoreError(2, "invalid_argument", "Raster presets without relative WB cannot specify temperature_kelvin or tint");
            }
        }
        if (recipeContext != nullptr && !recipeContext->is_null() &&
            values.contains("color.white_balance.tint") && values.at("color.white_balance.tint").is_null()) {
            throw StoreError(2, "invalid_argument", "Recipe presets cannot set color.white_balance.tint to null");
        }
        if (wbMode == "camera" && (hasTempNonNull || (recipeContext == nullptr && hasTintNonNull))) {
            throw StoreError(2, "invalid_argument", "Camera white balance conflicts with temperature_kelvin or tint");
        }
        if (wbMode == "temperature" && (!hasTempNonNull || !hasTintNonNull)) {
            throw StoreError(2, "invalid_argument", "Temperature white balance requires non-null temperature_kelvin and tint");
        }
    }
}

bool isCanonicalPresetEntry(const Json& entry) {
    if (!entry.is_object() || entry.size() != 5 ||
        !entry.contains("id") || !entry.contains("name") ||
        !entry.contains("created_at") || !entry.contains("updated_at") || !entry.contains("payload")) {
        return false;
    }
    if (!entry.at("id").is_string() || !isCanonicalUuidLower(entry.at("id").get<std::string>())) return false;
    if (!entry.at("name").is_string()) return false;
    const std::string ename = entry.at("name").get<std::string>();
    if (ename.empty()) return false;
    try {
        if (platform::normalizePresetNameUtf8(ename) != ename) return false;
    } catch (const StoreError&) {
        return false;
    }

    int64_t cat = 0;
    int64_t uat = 0;
    if (!isStrictIntJson(entry.at("created_at"), cat) || !isStrictIntJson(entry.at("updated_at"), uat) ||
        cat < 0 || uat < cat) {
        return false;
    }

    const Json& payload = entry.at("payload");
    if (!payload.is_object() || payload.size() != 4 ||
        !payload.contains("payload_version") || !payload.contains("scope_version") ||
        !payload.contains("source") || !payload.contains("values")) {
        return false;
    }
    int64_t pv = 0;
    int64_t sv = 0;
    if (!isStrictIntJson(payload.at("payload_version"), pv) ||
        !isStrictIntJson(payload.at("scope_version"), sv) ||
        (pv != 1 && pv != 2) || pv != sv) {
        return false;
    }
    const Json& source = payload.at("source");
    if (!source.is_object() ||
        !source.contains("identifier") || !source.contains("is_raw") || !source.contains("processing_version")) {
        return false;
    }
    for (const auto& kv : source.items()) {
        if (kv.key() != "identifier" && kv.key() != "is_raw" &&
            kv.key() != "processing_version" && kv.key() != "recipe" &&
            kv.key() != "hdr_processing_version") {
            return false;
        }
    }
    if (!source.at("identifier").is_string() ||
        source.at("identifier").get<std::string>() != ("preset:" + entry.at("id").get<std::string>())) {
        return false;
    }
    if (!source.at("is_raw").is_boolean()) return false;
    const bool isRaw = source.at("is_raw").get<bool>();
    int64_t procVer = 0;
    if (!isStrictIntJson(source.at("processing_version"), procVer) || procVer < 1 || procVer > 4) return false;

    std::optional<int> hdrVer;
    const bool hasHdrField = source.contains("hdr_processing_version") && !source.at("hdr_processing_version").is_null();
    if ((pv == 2) != hasHdrField) return false;
    if (hasHdrField) {
        int64_t hv = 0;
        if (!isStrictIntJson(source.at("hdr_processing_version"), hv) || hv < 1 || hv > 10) return false;
        hdrVer = static_cast<int>(hv);
    }

    const Json* recipePtr = nullptr;
    if (source.contains("recipe") && !source.at("recipe").is_null()) {
        recipePtr = &source.at("recipe");
        try {
            validateRecipeContext(*recipePtr);
        } catch (const StoreError&) {
            return false;
        }
    }

    try {
        validateTransferValues(payload.at("values"), pv == 2, hdrVer, isRaw, recipePtr);
    } catch (const StoreError&) {
        return false;
    }
    return true;
}


} // namespace store
} // namespace sony2fuji
