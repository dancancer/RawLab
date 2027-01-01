#include "codecs/raster/xmp_import.h"

#include "base/pinned_source_file.h"
#include "base/sha256.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/processing_version.h"
#include "../../../third_party/nlohmann/json.hpp"
#include "pugixml.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace xmp {
namespace {

using Json = nlohmann::json;

constexpr size_t kMaxXmpFileBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxXmlNestingDepth = 64u;
constexpr size_t kMaxXmlNodes = 100000u;
constexpr size_t kMaxXmlAttributes = 4096u;
constexpr size_t kMaxZ85Bytes = 42u * 1024u * 1024u;
constexpr uint32_t kMaxTableUncompressedBytes = 32u * 1024u * 1024u;
constexpr int kOutputCubeSize = 33;

constexpr const char* kCrsNamespaceUri = "http://ns.adobe.com/camera-raw-settings/1.0/";

XmpOutcome makeError(XmpErrorKind kind, const std::string& code, const std::string& message) {
    XmpOutcome out;
    out.ok = false;
    out.errorKind = kind;
    out.errorCode = code;
    out.errorMessage = message;
    return out;
}

std::string asciiLower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string asciiUpper(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::toupper(c)));
    }
    return out;
}

std::string trimCopy(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return std::string(s.substr(b, e - b));
}

bool containsCaseInsensitiveAscii(std::string_view haystack, std::string_view needle) {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            unsigned char a = static_cast<unsigned char>(haystack[i + j]);
            unsigned char b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

bool isValidUtf8(std::string_view bytes) {
    size_t i = 0;
    const size_t n = bytes.size();
    while (i < n) {
        const uint8_t b0 = static_cast<uint8_t>(bytes[i]);
        if (b0 == 0) {
            return false;
        }
        if (b0 < 0x80u) {
            ++i;
            continue;
        }
        size_t len = 0;
        uint32_t cp = 0;
        uint32_t minCp = 0;
        if ((b0 & 0xE0u) == 0xC0u) {
            len = 2;
            cp = b0 & 0x1Fu;
            minCp = 0x80u;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            len = 3;
            cp = b0 & 0x0Fu;
            minCp = 0x800u;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            len = 4;
            cp = b0 & 0x07u;
            minCp = 0x10000u;
        } else {
            return false;
        }
        if (i + len > n) {
            return false;
        }
        for (size_t k = 1; k < len; ++k) {
            const uint8_t bk = static_cast<uint8_t>(bytes[i + k]);
            if ((bk & 0xC0u) != 0x80u) {
                return false;
            }
            cp = (cp << 6u) | (bk & 0x3Fu);
        }
        if (cp < minCp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        i += len;
    }
    return true;
}

bool preScanXmlSecurity(std::string_view raw, std::string& outXml, XmpOutcome& outError) {
    if (raw.empty()) {
        outError = makeError(XmpErrorKind::InvalidArgument, "empty_xmp", "XMP input cannot be empty");
        return false;
    }
    if (raw.size() > kMaxXmpFileBytes) {
        outError = makeError(XmpErrorKind::SecurityLimit, "xmp_too_large", "XMP input exceeds 16 MiB limit");
        return false;
    }
    for (char c : raw) {
        if (c == '\0') {
            outError = makeError(XmpErrorKind::InvalidXml, "nul_byte_in_xmp", "NUL bytes are not allowed in XMP");
            return false;
        }
    }
    if (raw.size() >= 2 &&
        ((static_cast<uint8_t>(raw[0]) == 0xFEu && static_cast<uint8_t>(raw[1]) == 0xFFu) ||
         (static_cast<uint8_t>(raw[0]) == 0xFFu && static_cast<uint8_t>(raw[1]) == 0xFEu))) {
        outError = makeError(XmpErrorKind::InvalidXml, "unsupported_encoding", "Only UTF-8 XMP encoding is supported");
        return false;
    }
    std::string_view text = raw;
    if (text.size() >= 3 &&
        static_cast<uint8_t>(text[0]) == 0xEFu &&
        static_cast<uint8_t>(text[1]) == 0xBBu &&
        static_cast<uint8_t>(text[2]) == 0xBFu) {
        text.remove_prefix(3);
    }
    if (!isValidUtf8(text)) {
        outError = makeError(XmpErrorKind::InvalidXml, "invalid_utf8", "XMP input is not valid UTF-8");
        return false;
    }
    if (containsCaseInsensitiveAscii(text, "<!DOCTYPE") ||
        containsCaseInsensitiveAscii(text, "<!ENTITY")) {
        outError = makeError(
            XmpErrorKind::SecurityLimit,
            "xml_doctype_rejected",
            "DOCTYPE and ENTITY declarations are forbidden in XMP input");
        return false;
    }

    size_t depth = 0;
    const size_t n = text.size();
    for (size_t i = 0; i < n;) {
        if (text[i] != '<') {
            ++i;
            continue;
        }
        if (i + 1 >= n) {
            break;
        }
        if (text.compare(i, 4, "<!--") == 0) {
            const size_t end = text.find("-->", i + 4);
            if (end == std::string_view::npos) {
                outError = makeError(XmpErrorKind::InvalidXml, "unterminated_comment", "Unterminated XML comment");
                return false;
            }
            i = end + 3;
            continue;
        }
        if (text.compare(i, 9, "<![CDATA[") == 0) {
            const size_t end = text.find("]]>", i + 9);
            if (end == std::string_view::npos) {
                outError = makeError(XmpErrorKind::InvalidXml, "unterminated_cdata", "Unterminated XML CDATA section");
                return false;
            }
            i = end + 3;
            continue;
        }
        if (text[i + 1] == '?') {
            const size_t end = text.find("?>", i + 2);
            if (end == std::string_view::npos) {
                outError = makeError(XmpErrorKind::InvalidXml, "unterminated_pi", "Unterminated XML processing instruction");
                return false;
            }
            i = end + 2;
            continue;
        }
        if (text[i + 1] == '!') {
            size_t j = i + 2;
            char quote = 0;
            while (j < n) {
                if (quote != 0) {
                    if (text[j] == quote) quote = 0;
                } else {
                    if (text[j] == '"' || text[j] == '\'') quote = text[j];
                    else if (text[j] == '>') break;
                }
                ++j;
            }
            i = (j < n) ? (j + 1) : n;
            continue;
        }
        if (text[i + 1] == '/') {
            const size_t end = text.find('>', i + 2);
            if (end == std::string_view::npos) {
                outError = makeError(XmpErrorKind::InvalidXml, "unterminated_tag", "Unterminated XML closing tag");
                return false;
            }
            if (depth > 0) {
                --depth;
            }
            i = end + 1;
            continue;
        }
        size_t j = i + 1;
        char quote = 0;
        char prevNonSpace = 0;
        while (j < n) {
            const char ch = text[j];
            if (quote != 0) {
                if (ch == quote) {
                    quote = 0;
                }
            } else {
                if (ch == '"' || ch == '\'') {
                    quote = ch;
                } else if (ch == '>') {
                    break;
                } else if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
                    prevNonSpace = ch;
                }
            }
            ++j;
        }
        if (j >= n || quote != 0) {
            outError = makeError(XmpErrorKind::InvalidXml, "unterminated_tag", "Unterminated XML opening tag");
            return false;
        }
        const bool selfClosing = (prevNonSpace == '/');
        if (!selfClosing) {
            ++depth;
            if (depth > kMaxXmlNestingDepth) {
                outError = makeError(
                    XmpErrorKind::SecurityLimit,
                    "xml_depth_exceeded",
                    "XML element nesting depth exceeds maximum allowed limit (64)");
                return false;
            }
        }
        i = j + 1;
    }

    outXml.assign(text);
    return true;
}

bool validateDomBudgets(const pugi::xml_document& doc, XmpOutcome& outError) {
    struct Frame {
        pugi::xml_node node;
        size_t depth;
    };
    std::vector<Frame> stack;
    for (pugi::xml_node child = doc.first_child(); child; child = child.next_sibling()) {
        stack.push_back({child, 1});
    }
    size_t nodeCount = 0;
    size_t attrCount = 0;
    while (!stack.empty()) {
        const Frame cur = stack.back();
        stack.pop_back();
        ++nodeCount;
        if (nodeCount > kMaxXmlNodes) {
            outError = makeError(
                XmpErrorKind::SecurityLimit,
                "xml_node_limit_exceeded",
                "XML node count exceeds maximum allowed limit (100000)");
            return false;
        }
        if (cur.depth > kMaxXmlNestingDepth) {
            outError = makeError(
                XmpErrorKind::SecurityLimit,
                "xml_depth_exceeded",
                "XML DOM depth exceeds maximum allowed limit (64)");
            return false;
        }
        for (pugi::xml_attribute attr = cur.node.first_attribute(); attr; attr = attr.next_attribute()) {
            ++attrCount;
            if (attrCount > kMaxXmlAttributes) {
                outError = makeError(
                    XmpErrorKind::SecurityLimit,
                    "xml_attribute_limit_exceeded",
                    "XML attribute count exceeds maximum allowed limit (4096)");
                return false;
            }
        }
        for (pugi::xml_node child = cur.node.first_child(); child; child = child.next_sibling()) {
            stack.push_back({child, cur.depth + 1});
        }
    }
    return true;
}

std::string localNameOf(const char* qname) {
    if (!qname) return {};
    const char* colon = std::strchr(qname, ':');
    return colon ? std::string(colon + 1) : std::string(qname);
}

std::string prefixOf(const char* qname) {
    if (!qname) return {};
    const char* colon = std::strchr(qname, ':');
    if (!colon) return {};
    return std::string(qname, static_cast<size_t>(colon - qname));
}

bool isCrsName(const char* qname, const std::unordered_set<std::string>& crsPrefixes) {
    const std::string prefix = prefixOf(qname);
    if (prefix.empty()) return false;
    return crsPrefixes.count(prefix) > 0;
}

void collectCrsPrefixes(const pugi::xml_document& doc, std::unordered_set<std::string>& prefixes) {
    prefixes.insert("crs");
    std::vector<pugi::xml_node> stack;
    for (pugi::xml_node c = doc.first_child(); c; c = c.next_sibling()) stack.push_back(c);
    while (!stack.empty()) {
        pugi::xml_node n = stack.back();
        stack.pop_back();
        for (pugi::xml_attribute a = n.first_attribute(); a; a = a.next_attribute()) {
            const std::string name = a.name();
            if (name.rfind("xmlns:", 0) == 0 && std::string_view(a.value()) == kCrsNamespaceUri) {
                prefixes.insert(name.substr(6));
            }
        }
        for (pugi::xml_node c = n.first_child(); c; c = c.next_sibling()) stack.push_back(c);
    }
}

std::string readAltOrSeqText(pugi::xml_node node) {
    if (!node) return {};
    const std::string direct = trimCopy(node.text().as_string());
    if (!direct.empty()) return direct;
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        const std::string ln = localNameOf(child.name());
        if (ln == "Alt" || ln == "Seq" || ln == "Bag") {
            std::string fallbackText;
            for (pugi::xml_node li = child.first_child(); li; li = li.next_sibling()) {
                if (localNameOf(li.name()) != "li") continue;
                const std::string liText = trimCopy(li.text().as_string());
                if (liText.empty()) continue;
                if (fallbackText.empty()) fallbackText = liText;
                const char* lang = li.attribute("xml:lang").as_string();
                if (lang && asciiLower(lang) == "x-default") {
                    return liText;
                }
            }
            if (!fallbackText.empty()) {
                return fallbackText;
            }
        }
    }
    return {};
}

std::vector<std::string> readSeqItems(pugi::xml_node node) {
    std::vector<std::string> out;
    if (!node) return out;
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        const std::string ln = localNameOf(child.name());
        if (ln == "Seq" || ln == "Bag" || ln == "Alt") {
            for (pugi::xml_node li = child.first_child(); li; li = li.next_sibling()) {
                if (localNameOf(li.name()) == "li") {
                    out.push_back(trimCopy(li.text().as_string()));
                }
            }
        }
    }
    return out;
}

bool isHex32(std::string_view s) {
    if (s.size() != 32) return false;
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) return false;
    }
    return true;
}

bool decodeAdobeZ85(std::string_view encoded, std::vector<uint8_t>& outBytes, std::string& outReason) {
    outBytes.clear();
    if (encoded.empty()) {
        outReason = "Empty Z85 big table payload";
        return false;
    }
    if (encoded.size() > kMaxZ85Bytes) {
        outReason = "Z85 payload exceeds 42 MiB limit";
        return false;
    }
    if ((encoded.size() % 5u) == 1u) {
        outReason = "Invalid Z85 payload length (mod 5 == 1)";
        return false;
    }

    static constexpr uint8_t kDecodeTable[96] = {
        0xFF, 0x44, 0xFF, 0x54, 0x53, 0x52, 0xFF, 0x49,
        0x4B, 0x4C, 0x46, 0x41, 0xFF, 0x3F, 0x3E, 0x45,
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x40, 0xFF, 0xFF, 0x42, 0xFF, 0x47,
        0x51, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A,
        0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32,
        0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
        0x3B, 0x3C, 0x3D, 0x4D, 0xFF, 0x4E, 0x43, 0xFF,
        0x48, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
        0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
        0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20,
        0x21, 0x22, 0x23, 0x4F, 0x4A, 0x50, 0xFF, 0xFF
    };

    const uint64_t maxDecoded = ((static_cast<uint64_t>(encoded.size()) + 4ull) / 5ull) * 4ull;
    if (maxDecoded > kMaxZ85Bytes) {
        outReason = "Decoded Z85 payload exceeds size budget";
        return false;
    }
    outBytes.reserve(static_cast<size_t>(maxDecoded));

    uint32_t phase = 0;
    uint32_t value = 0;
    static constexpr uint32_t kPow85[5] = {1u, 85u, 85u * 85u, 85u * 85u * 85u, 85u * 85u * 85u * 85u};

    for (unsigned char ch : encoded) {
        if (ch < 32u || ch > 127u) {
            outReason = "Invalid non-ASCII character in Z85 payload";
            return false;
        }
        const uint8_t d = kDecodeTable[ch - 32u];
        if (d >= 85u) {
            outReason = "Invalid character outside Adobe Z85 alphabet";
            return false;
        }
        const uint64_t term = static_cast<uint64_t>(d) * static_cast<uint64_t>(kPow85[phase]);
        const uint64_t nextVal = static_cast<uint64_t>(value) + term;
        if (nextVal > std::numeric_limits<uint32_t>::max()) {
            outReason = "Z85 group overflows 32-bit word";
            return false;
        }
        value = static_cast<uint32_t>(nextVal);
        ++phase;
        if (phase == 5u) {
            outBytes.push_back(static_cast<uint8_t>(value));
            outBytes.push_back(static_cast<uint8_t>(value >> 8u));
            outBytes.push_back(static_cast<uint8_t>(value >> 16u));
            outBytes.push_back(static_cast<uint8_t>(value >> 24u));
            phase = 0;
            value = 0;
        }
    }

    if (phase == 1u) {
        outReason = "Invalid trailing Z85 character";
        return false;
    }
    if (phase > 1u) {
        outBytes.push_back(static_cast<uint8_t>(value));
    }
    if (phase > 2u) {
        outBytes.push_back(static_cast<uint8_t>(value >> 8u));
    }
    if (phase > 3u) {
        outBytes.push_back(static_cast<uint8_t>(value >> 16u));
    }
    return true;
}

bool decompressZlibBigTable(const std::vector<uint8_t>& compressedWithHeader,
                            std::vector<uint8_t>& outUncompressed,
                            std::string& outReason) {
    outUncompressed.clear();
    if (compressedWithHeader.size() < 5u) {
        outReason = "Compressed big table header is truncated";
        return false;
    }
    const uint32_t uncompressedSize =
        static_cast<uint32_t>(compressedWithHeader[0]) |
        (static_cast<uint32_t>(compressedWithHeader[1]) << 8u) |
        (static_cast<uint32_t>(compressedWithHeader[2]) << 16u) |
        (static_cast<uint32_t>(compressedWithHeader[3]) << 24u);

    if (uncompressedSize == 0u || uncompressedSize > kMaxTableUncompressedBytes) {
        outReason = "Uncompressed big table size out of allowed bounds (1..32 MiB)";
        return false;
    }

    outUncompressed.resize(uncompressedSize);
    uLongf destLen = static_cast<uLongf>(uncompressedSize);
    const int zrc = ::uncompress(
        outUncompressed.data(),
        &destLen,
        compressedWithHeader.data() + 4,
        static_cast<uLong>(compressedWithHeader.size() - 4));
    if (zrc != Z_OK || destLen != static_cast<uLongf>(uncompressedSize)) {
        outUncompressed.clear();
        outReason = "Zlib decompression of Adobe big table failed";
        return false;
    }
    return true;
}

class LeReader {
public:
    explicit LeReader(const std::vector<uint8_t>& buf) : buf_(buf) {}

    size_t remaining() const { return buf_.size() - pos_; }

    bool readU16(uint16_t& out) {
        if (remaining() < 2u) return false;
        out = static_cast<uint16_t>(buf_[pos_]) |
              static_cast<uint16_t>(static_cast<uint16_t>(buf_[pos_ + 1]) << 8u);
        pos_ += 2u;
        return true;
    }

    bool readU32(uint32_t& out) {
        if (remaining() < 4u) return false;
        out = static_cast<uint32_t>(buf_[pos_]) |
              (static_cast<uint32_t>(buf_[pos_ + 1]) << 8u) |
              (static_cast<uint32_t>(buf_[pos_ + 2]) << 16u) |
              (static_cast<uint32_t>(buf_[pos_ + 3]) << 24u);
        pos_ += 4u;
        return true;
    }

    bool readF32(float& out) {
        uint32_t bits = 0;
        if (!readU32(bits)) return false;
        std::memcpy(&out, &bits, sizeof(float));
        return std::isfinite(out);
    }

    bool readF64(double& out) {
        if (remaining() < 8u) return false;
        uint64_t bits = 0;
        for (size_t i = 0; i < 8u; ++i) {
            bits |= (static_cast<uint64_t>(buf_[pos_ + i]) << (i * 8u));
        }
        pos_ += 8u;
        std::memcpy(&out, &bits, sizeof(double));
        return std::isfinite(out);
    }

private:
    const std::vector<uint8_t>& buf_;
    size_t pos_ = 0;
};

enum class TablePrimaries : uint32_t { Srgb = 0, AdobeRgb = 1, ProPhotoRgb = 2, DisplayP3 = 3, Rec2020 = 4 };
enum class TableGamma : uint32_t { Linear = 0, Srgb = 1, Gamma18 = 2, Gamma22 = 3, Rec2020 = 4 };
enum class TableGamut : uint32_t { Clamped = 0, Unbounded = 1 };
enum class LookTableEncoding : uint32_t { Linear = 0, Srgb = 1 };

struct RgbTableData {
    uint32_t dimensions = 0;
    uint32_t divisions = 0;
    TablePrimaries primaries = TablePrimaries::Srgb;
    TableGamma gamma = TableGamma::Linear;
    TableGamut gamut = TableGamut::Clamped;
    double minAmount = 1.0;
    double maxAmount = 1.0;
    uint32_t flags = 0;
    std::vector<float> samples;
};

struct LookDelta {
    float hueShift = 0.0f;
    float satScale = 1.0f;
    float valScale = 1.0f;
};

struct LookTableData {
    uint32_t hueDivisions = 0;
    uint32_t satDivisions = 0;
    uint32_t valDivisions = 0;
    LookTableEncoding encoding = LookTableEncoding::Linear;
    double minAmount = 1.0;
    double maxAmount = 1.0;
    uint32_t flags = 0;
    std::vector<LookDelta> deltas;
};

bool parseRgbTable(const std::vector<uint8_t>& data, RgbTableData& out, std::string& outReason) {
    LeReader reader(data);
    uint32_t type = 0, version = 0;
    if (!reader.readU32(type) || !reader.readU32(version)) {
        outReason = "Truncated RGBTable header";
        return false;
    }
    if (type != 1u) {
        outReason = "Unexpected table type for RGBTable";
        return false;
    }
    if (version != 1u) {
        outReason = "Unsupported RGBTable version";
        return false;
    }
    if (!reader.readU32(out.dimensions) || !reader.readU32(out.divisions)) {
        outReason = "Truncated RGBTable dimensions";
        return false;
    }
    uint64_t sampleCount = 0;
    if (out.dimensions == 1u) {
        if (out.divisions < 2u || out.divisions > 4096u) {
            outReason = "Invalid 1D RGBTable divisions";
            return false;
        }
        sampleCount = out.divisions;
    } else if (out.dimensions == 3u) {
        if (out.divisions < 2u || out.divisions > 64u) {
            outReason = "Invalid 3D RGBTable divisions";
            return false;
        }
        const uint64_t d = out.divisions;
        sampleCount = d * d * d;
    } else {
        outReason = "Unsupported RGBTable dimensions";
        return false;
    }

    const uint64_t sampleBytes = sampleCount * 3ull * 2ull;
    const uint64_t minTailBytes = 3ull * 4ull + 2ull * 8ull;
    if (sampleBytes > std::numeric_limits<size_t>::max() ||
        reader.remaining() < static_cast<size_t>(sampleBytes + minTailBytes)) {
        outReason = "RGBTable stream is smaller than declared division count";
        return false;
    }

    std::vector<uint16_t> nop(out.divisions);
    for (uint32_t i = 0; i < out.divisions; ++i) {
        nop[i] = static_cast<uint16_t>((static_cast<uint64_t>(i) * 0xFFFFu + (out.divisions >> 1u)) / (out.divisions - 1u));
    }

    out.samples.resize(static_cast<size_t>(sampleCount * 3ull));
    if (out.dimensions == 1u) {
        for (uint32_t i = 0; i < out.divisions; ++i) {
            uint16_t dr = 0, dg = 0, db = 0;
            if (!reader.readU16(dr) || !reader.readU16(dg) || !reader.readU16(db)) {
                outReason = "Truncated 1D RGBTable sample";
                return false;
            }
            const uint16_t r = static_cast<uint16_t>(dr + nop[i]);
            const uint16_t g = static_cast<uint16_t>(dg + nop[i]);
            const uint16_t b = static_cast<uint16_t>(db + nop[i]);
            out.samples[i * 3u + 0u] = static_cast<float>(r) / 65535.0f;
            out.samples[i * 3u + 1u] = static_cast<float>(g) / 65535.0f;
            out.samples[i * 3u + 2u] = static_cast<float>(b) / 65535.0f;
        }
    } else {
        size_t idx = 0;
        for (uint32_t rIdx = 0; rIdx < out.divisions; ++rIdx) {
            for (uint32_t gIdx = 0; gIdx < out.divisions; ++gIdx) {
                for (uint32_t bIdx = 0; bIdx < out.divisions; ++bIdx) {
                    uint16_t dr = 0, dg = 0, db = 0;
                    if (!reader.readU16(dr) || !reader.readU16(dg) || !reader.readU16(db)) {
                        outReason = "Truncated 3D RGBTable sample";
                        return false;
                    }
                    const uint16_t r = static_cast<uint16_t>(dr + nop[rIdx]);
                    const uint16_t g = static_cast<uint16_t>(dg + nop[gIdx]);
                    const uint16_t b = static_cast<uint16_t>(db + nop[bIdx]);
                    out.samples[idx++] = static_cast<float>(r) / 65535.0f;
                    out.samples[idx++] = static_cast<float>(g) / 65535.0f;
                    out.samples[idx++] = static_cast<float>(b) / 65535.0f;
                }
            }
        }
    }

    uint32_t primariesRaw = 0;
    uint32_t gammaRaw = 0;
    uint32_t gamutRaw = 0;
    if (!reader.readU32(primariesRaw) || primariesRaw >= 5u ||
        !reader.readU32(gammaRaw) || gammaRaw >= 5u ||
        !reader.readU32(gamutRaw) || gamutRaw >= 2u ||
        !reader.readF64(out.minAmount) || !reader.readF64(out.maxAmount)) {
        outReason = "Invalid RGBTable color metadata";
        return false;
    }
    out.primaries = static_cast<TablePrimaries>(primariesRaw);
    out.gamma = static_cast<TableGamma>(gammaRaw);
    out.gamut = static_cast<TableGamut>(gamutRaw);
    if (out.minAmount < 0.0 || out.minAmount > 1.0 || out.maxAmount < 1.0) {
        outReason = "Invalid RGBTable amount range";
        return false;
    }
    if (reader.remaining() == 4u) {
        if (!reader.readU32(out.flags)) return false;
    } else if (reader.remaining() != 0u) {
        outReason = "Unexpected trailing bytes in RGBTable stream";
        return false;
    }
    return true;
}

bool parseLookTable(const std::vector<uint8_t>& data, LookTableData& out, std::string& outReason) {
    LeReader reader(data);
    uint32_t type = 0, version = 0;
    if (!reader.readU32(type) || !reader.readU32(version)) {
        outReason = "Truncated LookTable header";
        return false;
    }
    if (type != 0u) {
        outReason = "Unexpected table type for LookTable";
        return false;
    }
    if (version != 1u && version != 2u) {
        outReason = "Unsupported LookTable version";
        return false;
    }
    if (!reader.readU32(out.hueDivisions) ||
        !reader.readU32(out.satDivisions) ||
        !reader.readU32(out.valDivisions)) {
        outReason = "Truncated LookTable divisions";
        return false;
    }
    constexpr uint64_t kMaxTotalSamples = 4000000ull;
    if (out.hueDivisions < 1u || out.hueDivisions > 360u ||
        out.satDivisions < 2u || out.satDivisions > 256u ||
        out.valDivisions < 1u || out.valDivisions > 256u) {
        outReason = "LookTable divisions out of allowed bounds";
        return false;
    }
    const uint64_t count =
        static_cast<uint64_t>(out.hueDivisions) *
        static_cast<uint64_t>(out.satDivisions) *
        static_cast<uint64_t>(out.valDivisions);
    if (count > kMaxTotalSamples) {
        outReason = "LookTable sample count exceeds maximum limit";
        return false;
    }
    const uint64_t sampleBytes = count * 12ull;
    const uint64_t minTailBytes = 4ull + (version >= 2u ? 16ull : 0ull);
    if (sampleBytes > std::numeric_limits<size_t>::max() ||
        reader.remaining() < static_cast<size_t>(sampleBytes + minTailBytes)) {
        outReason = "LookTable stream is smaller than declared division count";
        return false;
    }

    out.deltas.resize(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
        LookDelta d{};
        if (!reader.readF32(d.hueShift) || !reader.readF32(d.satScale) || !reader.readF32(d.valScale)) {
            outReason = "Non-finite or truncated LookTable delta";
            return false;
        }
        out.deltas[static_cast<size_t>(i)] = d;
    }
    uint32_t encodingRaw = 0;
    if (!reader.readU32(encodingRaw) || encodingRaw >= 2u) {
        outReason = "Unsupported LookTable encoding";
        return false;
    }
    out.encoding = static_cast<LookTableEncoding>(encodingRaw);
    if (version >= 2u) {
        if (!reader.readF64(out.minAmount) || !reader.readF64(out.maxAmount)) {
            outReason = "Truncated LookTable amount range";
            return false;
        }
        if (out.minAmount < 0.0 || out.minAmount > 1.0 || out.maxAmount < 1.0) {
            outReason = "Invalid LookTable amount range";
            return false;
        }
    } else {
        out.minAmount = 1.0;
        out.maxAmount = 1.0;
    }
    if (reader.remaining() == 4u) {
        if (!reader.readU32(out.flags)) return false;
    } else if (reader.remaining() != 0u) {
        outReason = "Unexpected trailing bytes in LookTable stream";
        return false;
    }
    return true;
}

using Mat3 = std::array<std::array<double, 3>, 3>;
using Vec3 = std::array<double, 3>;

Vec3 matMul(const Mat3& m, const Vec3& v) {
    return {
        m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
        m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
        m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2],
    };
}

Mat3 matMul(const Mat3& a, const Mat3& b) {
    Mat3 c{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double s = 0.0;
            for (int k = 0; k < 3; ++k) s += a[i][k] * b[k][j];
            c[i][j] = s;
        }
    }
    return c;
}

Mat3 matInv(const Mat3& m) {
    const double a00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
    const double a01 = m[0][2] * m[2][1] - m[0][1] * m[2][2];
    const double a02 = m[0][1] * m[1][2] - m[0][2] * m[1][1];
    const double a10 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
    const double a11 = m[0][0] * m[2][2] - m[0][2] * m[2][0];
    const double a12 = m[0][2] * m[1][0] - m[0][0] * m[1][2];
    const double a20 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const double a21 = m[0][1] * m[2][0] - m[0][0] * m[2][1];
    const double a22 = m[0][0] * m[1][1] - m[0][1] * m[1][0];
    const double det = m[0][0] * a00 + m[0][1] * a10 + m[0][2] * a20;
    const double invDet = 1.0 / det;
    return {{
        {{a00 * invDet, a01 * invDet, a02 * invDet}},
        {{a10 * invDet, a11 * invDet, a12 * invDet}},
        {{a20 * invDet, a21 * invDet, a22 * invDet}},
    }};
}

struct PrimariesSpec {
    double xr, yr, xg, yg, xb, yb, xw, yw;
};

PrimariesSpec primariesSpecFor(TablePrimaries primaries) {
    switch (primaries) {
        case TablePrimaries::AdobeRgb:
            return {0.64, 0.33, 0.21, 0.71, 0.15, 0.06, 0.3127, 0.3290};
        case TablePrimaries::ProPhotoRgb:
            return {0.734699, 0.265301, 0.159597, 0.840403, 0.036598, 0.000105, 0.345704, 0.358540};
        case TablePrimaries::DisplayP3:
            return {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
        case TablePrimaries::Rec2020:
            return {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};
        case TablePrimaries::Srgb:
        default:
            return {0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290};
    }
}

Vec3 whiteXyzFor(const PrimariesSpec& p) {
    return {p.xw / p.yw, 1.0, (1.0 - p.xw - p.yw) / p.yw};
}

Mat3 rgbToXyzMatrix(const PrimariesSpec& p) {
    const Mat3 base = {{
        {{p.xr / p.yr, p.xg / p.yg, p.xb / p.yb}},
        {{1.0, 1.0, 1.0}},
        {{(1.0 - p.xr - p.yr) / p.yr, (1.0 - p.xg - p.yg) / p.yg, (1.0 - p.xb - p.yb) / p.yb}},
    }};
    const Vec3 w = whiteXyzFor(p);
    const Vec3 s = matMul(matInv(base), w);
    return {{
        {{base[0][0] * s[0], base[0][1] * s[1], base[0][2] * s[2]}},
        {{base[1][0] * s[0], base[1][1] * s[1], base[1][2] * s[2]}},
        {{base[2][0] * s[0], base[2][1] * s[1], base[2][2] * s[2]}},
    }};
}

Mat3 bradfordAdaptation(const Vec3& srcWhite, const Vec3& dstWhite) {
    static constexpr Mat3 kBradford = {{
        {{0.8951000, 0.2664000, -0.1614000}},
        {{-0.7502000, 1.7135000, 0.0367000}},
        {{0.0389000, -0.0685000, 1.0296000}},
    }};
    static const Mat3 kBradfordInv = matInv(kBradford);
    const Vec3 srcCone = matMul(kBradford, srcWhite);
    const Vec3 dstCone = matMul(kBradford, dstWhite);
    const Mat3 scale = {{
        {{dstCone[0] / srcCone[0], 0.0, 0.0}},
        {{0.0, dstCone[1] / srcCone[1], 0.0}},
        {{0.0, 0.0, dstCone[2] / srcCone[2]}},
    }};
    return matMul(kBradfordInv, matMul(scale, kBradford));
}

Mat3 buildPrimariesTransform(TablePrimaries srcPrimaries, TablePrimaries dstPrimaries) {
    if (srcPrimaries == dstPrimaries) {
        return {{
            {{1.0, 0.0, 0.0}},
            {{0.0, 1.0, 0.0}},
            {{0.0, 0.0, 1.0}},
        }};
    }
    const PrimariesSpec s = primariesSpecFor(srcPrimaries);
    const PrimariesSpec d = primariesSpecFor(dstPrimaries);
    const Mat3 mSrc = rgbToXyzMatrix(s);
    const Mat3 mDstInv = matInv(rgbToXyzMatrix(d));
    const Vec3 wSrc = whiteXyzFor(s);
    const Vec3 wDst = whiteXyzFor(d);
    if (std::abs(wSrc[0] - wDst[0]) < 1e-12 && std::abs(wSrc[2] - wDst[2]) < 1e-12) {
        return matMul(mDstInv, mSrc);
    }
    return matMul(mDstInv, matMul(bradfordAdaptation(wSrc, wDst), mSrc));
}

double clamp01(double v) {
    if (v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v;
}

double srgbToLinear(double c) {
    c = clamp01(c);
    if (c <= 0.04045) return c / 12.92;
    return std::pow((c + 0.055) / 1.055, 2.4);
}

double linearToSrgb(double c) {
    c = clamp01(c);
    if (c <= 0.0031308) return c * 12.92;
    return 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

double rec2020ToLinear(double c) {
    c = clamp01(c);
    constexpr double alpha = 1.09929682680944;
    constexpr double beta = 0.018053968510807;
    if (c < 4.5 * beta) return c / 4.5;
    return std::pow((c + alpha - 1.0) / alpha, 1.0 / 0.45);
}

double linearToRec2020(double c) {
    c = clamp01(c);
    constexpr double alpha = 1.09929682680944;
    constexpr double beta = 0.018053968510807;
    if (c < beta) return 4.5 * c;
    return alpha * std::pow(c, 0.45) - (alpha - 1.0);
}

double decodeGamma(TableGamma gamma, double c) {
    c = clamp01(c);
    switch (gamma) {
        case TableGamma::Srgb: return srgbToLinear(c);
        case TableGamma::Gamma18: return (c < 16.0 / 512.0) ? (c / 16.0) : std::pow(c, 1.8);
        case TableGamma::Gamma22: return std::pow(c, 2.2);
        case TableGamma::Rec2020: return rec2020ToLinear(c);
        case TableGamma::Linear:
        default: return c;
    }
}

double encodeGamma(TableGamma gamma, double c) {
    c = clamp01(c);
    switch (gamma) {
        case TableGamma::Srgb: return linearToSrgb(c);
        case TableGamma::Gamma18: return (c < 1.0 / 512.0) ? (16.0 * c) : std::pow(c, 1.0 / 1.8);
        case TableGamma::Gamma22: return std::pow(c, 1.0 / 2.2);
        case TableGamma::Rec2020: return linearToRec2020(c);
        case TableGamma::Linear:
        default: return c;
    }
}

void rgbToHsvDng(double r, double g, double b, double& h, double& s, double& v) {
    const double maxVal = std::max({r, g, b});
    const double minVal = std::min({r, g, b});
    v = maxVal;
    const double delta = maxVal - minVal;
    if (maxVal <= 0.0 || delta <= 0.0) {
        s = 0.0;
        h = 0.0;
        return;
    }
    s = delta / maxVal;
    if (r == maxVal) {
        h = (g - b) / delta;
    } else if (g == maxVal) {
        h = 2.0 + (b - r) / delta;
    } else {
        h = 4.0 + (r - g) / delta;
    }
    if (h < 0.0) h += 6.0;
    if (h >= 6.0) h = std::fmod(h, 6.0);
}

void hsvToRgbDng(double h, double s, double v, double& r, double& g, double& b) {
    if (s <= 0.0) {
        r = g = b = v;
        return;
    }
    h = std::fmod(h, 6.0);
    if (h < 0.0) h += 6.0;
    const int sector = static_cast<int>(std::floor(h));
    const double f = h - static_cast<double>(sector);
    const double p = v * (1.0 - s);
    const double q = v * (1.0 - s * f);
    const double t = v * (1.0 - s * (1.0 - f));
    switch (sector) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
}

Vec3 evaluateLookTableSrgb(const LookTableData& table, const Vec3& srgbIn,
                           const Mat3& srgbToProPhoto, const Mat3& proPhotoToSrgb) {
    Vec3 lin = {srgbToLinear(srgbIn[0]), srgbToLinear(srgbIn[1]), srgbToLinear(srgbIn[2])};
    Vec3 pp = matMul(srgbToProPhoto, lin);
    pp[0] = std::max(0.0, pp[0]);
    pp[1] = std::max(0.0, pp[1]);
    pp[2] = std::max(0.0, pp[2]);

    double h = 0.0, s = 0.0, v = 0.0;
    rgbToHsvDng(pp[0], pp[1], pp[2], h, s, v);

    const double vCoord = (table.encoding == LookTableEncoding::Srgb) ? linearToSrgb(clamp01(v)) : clamp01(v);
    const double hScale = (table.hueDivisions < 2u) ? 0.0 : (static_cast<double>(table.hueDivisions) / 6.0);
    const double sScale = static_cast<double>(table.satDivisions - 1u);
    const double vScale = static_cast<double>(table.valDivisions - 1u);

    const double hScaled = h * hScale;
    const double sScaled = clamp01(s) * sScale;
    const double vScaled = clamp01(vCoord) * vScale;

    const uint32_t maxH = table.hueDivisions - 1u;
    const uint32_t maxS = table.satDivisions - 2u;
    uint32_t h0 = static_cast<uint32_t>(std::min<double>(std::max(0.0, std::floor(hScaled)), static_cast<double>(maxH)));
    uint32_t h1 = (h0 + 1u >= table.hueDivisions) ? 0u : (h0 + 1u);
    uint32_t s0 = static_cast<uint32_t>(std::min<double>(std::max(0.0, std::floor(sScaled)), static_cast<double>(maxS)));
    uint32_t s1 = s0 + 1u;

    const double hf1 = (table.hueDivisions < 2u) ? 0.0 : (hScaled - static_cast<double>(h0));
    const double sf1 = sScaled - static_cast<double>(s0);
    const double hf0 = 1.0 - hf1;
    const double sf0 = 1.0 - sf1;

    const size_t hueStep = table.satDivisions;
    const size_t valStep = static_cast<size_t>(table.hueDivisions) * hueStep;

    auto sampleAt = [&](uint32_t vd, uint32_t hd, uint32_t sd) -> const LookDelta& {
        return table.deltas[static_cast<size_t>(vd) * valStep + static_cast<size_t>(hd) * hueStep + sd];
    };

    double hueShift = 0.0, satScale = 1.0, valScale = 1.0;
    if (table.valDivisions < 2u) {
        const auto& d00 = sampleAt(0u, h0, s0);
        const auto& d01 = sampleAt(0u, h1, s0);
        const auto& d10 = sampleAt(0u, h0, s1);
        const auto& d11 = sampleAt(0u, h1, s1);
        hueShift = sf0 * (hf0 * d00.hueShift + hf1 * d01.hueShift) +
                   sf1 * (hf0 * d10.hueShift + hf1 * d11.hueShift);
        satScale = sf0 * (hf0 * d00.satScale + hf1 * d01.satScale) +
                   sf1 * (hf0 * d10.satScale + hf1 * d11.satScale);
        valScale = sf0 * (hf0 * d00.valScale + hf1 * d01.valScale) +
                   sf1 * (hf0 * d10.valScale + hf1 * d11.valScale);
    } else {
        const uint32_t maxV = table.valDivisions - 2u;
        const uint32_t v0 = static_cast<uint32_t>(std::min<double>(std::max(0.0, std::floor(vScaled)), static_cast<double>(maxV)));
        const uint32_t v1 = v0 + 1u;
        const double vf1 = vScaled - static_cast<double>(v0);
        const double vf0 = 1.0 - vf1;

        auto interpSlice = [&](uint32_t sd, double& hs, double& ss, double& vs) {
            const auto& d00 = sampleAt(v0, h0, sd);
            const auto& d01 = sampleAt(v0, h1, sd);
            const auto& d10 = sampleAt(v1, h0, sd);
            const auto& d11 = sampleAt(v1, h1, sd);
            hs = vf0 * (hf0 * d00.hueShift + hf1 * d01.hueShift) +
                 vf1 * (hf0 * d10.hueShift + hf1 * d11.hueShift);
            ss = vf0 * (hf0 * d00.satScale + hf1 * d01.satScale) +
                 vf1 * (hf0 * d10.satScale + hf1 * d11.satScale);
            vs = vf0 * (hf0 * d00.valScale + hf1 * d01.valScale) +
                 vf1 * (hf0 * d10.valScale + hf1 * d11.valScale);
        };
        double hs0, ss0, vs0, hs1, ss1, vs1;
        interpSlice(s0, hs0, ss0, vs0);
        interpSlice(s1, hs1, ss1, vs1);
        hueShift = sf0 * hs0 + sf1 * hs1;
        satScale = sf0 * ss0 + sf1 * ss1;
        valScale = sf0 * vs0 + sf1 * vs1;
    }

    const double hOut = h + hueShift * (6.0 / 360.0);
    const double sOut = std::min(std::max(0.0, s * satScale), 1.0);
    const double vOutEnc = clamp01(vCoord * valScale);
    const double vOut = (table.encoding == LookTableEncoding::Srgb) ? srgbToLinear(vOutEnc) : vOutEnc;

    Vec3 ppOut{};
    hsvToRgbDng(hOut, sOut, vOut, ppOut[0], ppOut[1], ppOut[2]);
    const Vec3 linOut = matMul(proPhotoToSrgb, ppOut);
    return {linearToSrgb(linOut[0]), linearToSrgb(linOut[1]), linearToSrgb(linOut[2])};
}

Vec3 evaluateRgbTableSrgb(const RgbTableData& table, const Vec3& srgbIn,
                          const Mat3& srgbToTable, const Mat3& tableToSrgb) {
    const Vec3 linIn = {srgbToLinear(srgbIn[0]), srgbToLinear(srgbIn[1]), srgbToLinear(srgbIn[2])};
    Vec3 tblLin = matMul(srgbToTable, linIn);
    if (table.gamut == TableGamut::Clamped) {
        tblLin[0] = clamp01(tblLin[0]);
        tblLin[1] = clamp01(tblLin[1]);
        tblLin[2] = clamp01(tblLin[2]);
    }

    const Vec3 enc = {
        encodeGamma(table.gamma, tblLin[0]),
        encodeGamma(table.gamma, tblLin[1]),
        encodeGamma(table.gamma, tblLin[2]),
    };

    Vec3 outEnc{};
    const uint32_t d = table.divisions;
    const double scale = static_cast<double>(d - 1u);
    if (table.dimensions == 1u) {
        for (int ch = 0; ch < 3; ++ch) {
            const double coord = clamp01(enc[static_cast<size_t>(ch)]) * scale;
            const uint32_t i0 = static_cast<uint32_t>(std::min<double>(std::floor(coord), static_cast<double>(d - 2u)));
            const uint32_t i1 = i0 + 1u;
            const double f = coord - static_cast<double>(i0);
            const double v0 = table.samples[i0 * 3u + static_cast<size_t>(ch)];
            const double v1 = table.samples[i1 * 3u + static_cast<size_t>(ch)];
            outEnc[static_cast<size_t>(ch)] = (1.0 - f) * v0 + f * v1;
        }
    } else {
        const double rx = clamp01(enc[0]) * scale;
        const double gx = clamp01(enc[1]) * scale;
        const double bx = clamp01(enc[2]) * scale;
        const uint32_t r0 = static_cast<uint32_t>(std::min<double>(std::floor(rx), static_cast<double>(d - 2u)));
        const uint32_t g0 = static_cast<uint32_t>(std::min<double>(std::floor(gx), static_cast<double>(d - 2u)));
        const uint32_t b0 = static_cast<uint32_t>(std::min<double>(std::floor(bx), static_cast<double>(d - 2u)));
        const uint32_t r1 = r0 + 1u;
        const uint32_t g1 = g0 + 1u;
        const uint32_t b1 = b0 + 1u;
        const double rf = rx - static_cast<double>(r0);
        const double gf = gx - static_cast<double>(g0);
        const double bf = bx - static_cast<double>(b0);

        auto idx = [&](uint32_t ri, uint32_t gi, uint32_t bi) -> size_t {
            return (static_cast<size_t>(ri) * d * d + static_cast<size_t>(gi) * d + bi) * 3u;
        };
        for (size_t ch = 0; ch < 3u; ++ch) {
            const double c000 = table.samples[idx(r0, g0, b0) + ch];
            const double c001 = table.samples[idx(r0, g0, b1) + ch];
            const double c010 = table.samples[idx(r0, g1, b0) + ch];
            const double c011 = table.samples[idx(r0, g1, b1) + ch];
            const double c100 = table.samples[idx(r1, g0, b0) + ch];
            const double c101 = table.samples[idx(r1, g0, b1) + ch];
            const double c110 = table.samples[idx(r1, g1, b0) + ch];
            const double c111 = table.samples[idx(r1, g1, b1) + ch];

            const double c00 = c000 * (1.0 - bf) + c001 * bf;
            const double c01 = c010 * (1.0 - bf) + c011 * bf;
            const double c10 = c100 * (1.0 - bf) + c101 * bf;
            const double c11 = c110 * (1.0 - bf) + c111 * bf;
            const double c0 = c00 * (1.0 - gf) + c01 * gf;
            const double c1 = c10 * (1.0 - gf) + c11 * gf;
            outEnc[ch] = c0 * (1.0 - rf) + c1 * rf;
        }
    }

    const Vec3 outTblLin = {
        decodeGamma(table.gamma, outEnc[0]),
        decodeGamma(table.gamma, outEnc[1]),
        decodeGamma(table.gamma, outEnc[2]),
    };
    const Vec3 outLin = matMul(tableToSrgb, outTblLin);
    return {linearToSrgb(outLin[0]), linearToSrgb(outLin[1]), linearToSrgb(outLin[2])};
}

struct ParsedEnhancedProfile {
    bool hasLookNode = false;
    bool hasLookTable = false;
    bool hasRgbTable = false;
    std::string profileName;
    std::string groupName;
    std::string uuid;
    bool supportsAmount = false;
    bool supportsMonochrome = false;
    double lookAmount = 1.0;
    std::string lookTableFp;
    std::string rgbTableFp;
    LookTableData lookTable;
    RgbTableData rgbTable;
};

struct RawCrsEntry {
    std::string key;
    bool isList = false;
    std::string scalarValue;
    std::vector<std::string> seqValues;
};

void collectTableEntries(
    pugi::xml_node root,
    const std::unordered_set<std::string>& crsPrefixes,
    std::unordered_map<std::string, std::string>& outTables) {
    std::vector<pugi::xml_node> stack{root};
    while (!stack.empty()) {
        pugi::xml_node n = stack.back();
        stack.pop_back();
        for (pugi::xml_attribute a = n.first_attribute(); a; a = a.next_attribute()) {
            if (!isCrsName(a.name(), crsPrefixes)) continue;
            const std::string ln = localNameOf(a.name());
            if (ln.rfind("Table_", 0) == 0 && ln.size() == 38u) {
                const std::string fp = asciiUpper(ln.substr(6));
                if (isHex32(fp)) {
                    outTables[fp] = trimCopy(a.value());
                }
            }
        }
        for (pugi::xml_node c = n.first_child(); c; c = c.next_sibling()) {
            if (isCrsName(c.name(), crsPrefixes)) {
                const std::string ln = localNameOf(c.name());
                if (ln.rfind("Table_", 0) == 0 && ln.size() == 38u) {
                    const std::string fp = asciiUpper(ln.substr(6));
                    if (isHex32(fp)) {
                        outTables[fp] = trimCopy(readAltOrSeqText(c));
                    }
                }
            }
            stack.push_back(c);
        }
    }
}

void collectDescriptionAttributesAndChildren(
    pugi::xml_node node,
    const std::unordered_set<std::string>& crsPrefixes,
    std::vector<RawCrsEntry>& outEntries) {
    for (pugi::xml_attribute a = node.first_attribute(); a; a = a.next_attribute()) {
        if (!isCrsName(a.name(), crsPrefixes)) continue;
        const std::string ln = localNameOf(a.name());
        if (ln.rfind("Table_", 0) == 0) continue;
        RawCrsEntry entry;
        entry.key = ln;
        entry.isList = false;
        entry.scalarValue = trimCopy(a.value());
        outEntries.push_back(std::move(entry));
    }
    for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) {
        if (!isCrsName(c.name(), crsPrefixes)) continue;
        const std::string ln = localNameOf(c.name());
        if (ln.rfind("Table_", 0) == 0) continue;
        RawCrsEntry entry;
        entry.key = ln;
        const auto seq = readSeqItems(c);
        if (!seq.empty()) {
            entry.isList = true;
            entry.seqValues = seq;
        } else {
            entry.isList = false;
            entry.scalarValue = readAltOrSeqText(c);
        }
        outEntries.push_back(std::move(entry));
    }
}

bool parseDoubleStrict(std::string_view text, double& out) {
    const std::string s = trimCopy(text);
    if (s.empty()) return false;
    char* endPtr = nullptr;
    const double val = std::strtod(s.c_str(), &endPtr);
    if (endPtr != s.c_str() + s.size() || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

bool parseBoolStrict(std::string_view text, bool& out) {
    const std::string lower = asciiLower(trimCopy(text));
    if (lower == "true" || lower == "1" || lower == "yes") {
        out = true;
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no") {
        out = false;
        return true;
    }
    return false;
}

bool generateCompatibleCube(
    const ParsedEnhancedProfile& profile,
    std::string& outCubeBytes,
    std::string& outSourceSha256,
    uint64_t& outSourceBytes,
    XmpOutcome& outError) {
    const Mat3 srgbToProPhoto = buildPrimariesTransform(TablePrimaries::Srgb, TablePrimaries::ProPhotoRgb);
    const Mat3 proPhotoToSrgb = buildPrimariesTransform(TablePrimaries::ProPhotoRgb, TablePrimaries::Srgb);
    const Mat3 srgbToRgbTbl = profile.hasRgbTable ? buildPrimariesTransform(TablePrimaries::Srgb, profile.rgbTable.primaries) : Mat3{};
    const Mat3 rgbTblToSrgb = profile.hasRgbTable ? buildPrimariesTransform(profile.rgbTable.primaries, TablePrimaries::Srgb) : Mat3{};

    double amount = profile.lookAmount;
    if (profile.hasRgbTable) {
        amount = std::clamp(amount, profile.rgbTable.minAmount, profile.rgbTable.maxAmount);
    } else if (profile.hasLookTable) {
        amount = std::clamp(amount, profile.lookTable.minAmount, profile.lookTable.maxAmount);
    }

    std::string rawCube;
    rawCube.reserve(static_cast<size_t>(kOutputCubeSize) * kOutputCubeSize * kOutputCubeSize * 28u + 128u);
    if (!profile.profileName.empty()) {
        std::string safeTitle = profile.profileName;
        for (char& ch : safeTitle) {
            if (ch == '\r' || ch == '\n') ch = ' ';
        }
        rawCube += "TITLE \"";
        for (char ch : safeTitle) {
            if (ch == '"') rawCube += '\'';
            else rawCube.push_back(ch);
        }
        rawCube += "\"\n";
    }
    rawCube += "LUT_3D_SIZE " + std::to_string(kOutputCubeSize) + "\n";
    rawCube += "DOMAIN_MIN 0.0 0.0 0.0\n";
    rawCube += "DOMAIN_MAX 1.0 1.0 1.0";

    const double denom = static_cast<double>(kOutputCubeSize - 1);
    char lineBuf[96];
    for (int bi = 0; bi < kOutputCubeSize; ++bi) {
        const double bIn = static_cast<double>(bi) / denom;
        for (int gi = 0; gi < kOutputCubeSize; ++gi) {
            const double gIn = static_cast<double>(gi) / denom;
            for (int ri = 0; ri < kOutputCubeSize; ++ri) {
                const double rIn = static_cast<double>(ri) / denom;
                const Vec3 srgbIdentity = {rIn, gIn, bIn};
                Vec3 cur = srgbIdentity;
                if (profile.hasLookTable) {
                    cur = evaluateLookTableSrgb(profile.lookTable, cur, srgbToProPhoto, proPhotoToSrgb);
                }
                if (profile.hasRgbTable) {
                    cur = evaluateRgbTableSrgb(profile.rgbTable, cur, srgbToRgbTbl, rgbTblToSrgb);
                }
                if (amount != 1.0) {
                    cur[0] = srgbIdentity[0] + (cur[0] - srgbIdentity[0]) * amount;
                    cur[1] = srgbIdentity[1] + (cur[1] - srgbIdentity[1]) * amount;
                    cur[2] = srgbIdentity[2] + (cur[2] - srgbIdentity[2]) * amount;
                }
                const float rf = static_cast<float>(clamp01(cur[0]));
                const float gf = static_cast<float>(clamp01(cur[1]));
                const float bf = static_cast<float>(clamp01(cur[2]));
                const int written = std::snprintf(lineBuf, sizeof(lineBuf), "\n%.6f %.6f %.6f", rf, gf, bf);
                if (written <= 0 || static_cast<size_t>(written) >= sizeof(lineBuf)) {
                    outError = makeError(XmpErrorKind::ProcessingError, "cube_format_error", "Failed formatting .cube sample");
                    return false;
                }
                rawCube.append(lineBuf, static_cast<size_t>(written));
            }
        }
    }

    outSourceBytes = static_cast<uint64_t>(rawCube.size());
    outSourceSha256 = hash::sha256Bytes(rawCube.data(), rawCube.size());

    const Json compatRecord = {
        {"version", 1},
        {"source_bytes", outSourceBytes},
        {"source_sha256", outSourceSha256},
        {"confirmed", true},
        {"contract", {
            {"version", 1},
            {"input", {{"space", "srgb"}, {"reference", "display"}, {"range", "full"}}},
            {"output", {{"space", "srgb"}, {"reference", "display"}, {"range", "full"}}},
            {"interpolation", "tetrahedral"},
            {"base_rendering", "rawlab-neutral-v1"},
        }},
    };

    outCubeBytes = rawCube + "\n#RawLabCompatibility: " + compatRecord.dump() + "\n";

    LUT3D validator;
    if (validator.loadFromData(outCubeBytes, false) != ErrorCode::Success ||
        !validator.isPhotoLUT() ||
        validator.contractState() != LUTContractState::ApproximateBase) {
        outError = makeError(
            XmpErrorKind::ProcessingError,
            "lut_validation_failed",
            "Generated .cube failed LUT3D RawLabNeutral contract validation");
        return false;
    }
    return true;
}

double wrapHue360(double hue) {
    double wrapped = std::fmod(hue, 360.0);
    if (wrapped < 0.0) wrapped += 360.0;
    if (wrapped >= 360.0) wrapped = 0.0;
    return wrapped;
}

bool isIdentityCurveObj(const Json& curveObj) {
    if (!curveObj.is_object() || curveObj.value("mode", "legacy") == "legacy") {
        return true;
    }
    if (!curveObj.contains("points") || !curveObj.at("points").is_array()) {
        return true;
    }
    const auto& pts = curveObj.at("points");
    if (pts.size() < 2u) return true;
    if (std::abs(pts.front()[0].get<double>()) > 1e-6 ||
        std::abs(pts.back()[0].get<double>() - 1.0) > 1e-6) {
        return false;
    }
    for (const auto& p : pts) {
        if (std::abs(p[0].get<double>() - p[1].get<double>()) > 1e-6) {
            return false;
        }
    }
    return true;
}

bool parseCurvePoints(const std::vector<std::string>& seqItems, Json& outCurveObj, bool& outApproximate) {
    outApproximate = false;
    if (seqItems.size() < 2u) {
        return false;
    }
    std::vector<std::pair<double, double>> parsed;
    parsed.reserve(seqItems.size());
    double prevX = -1.0;
    double prevY = 0.0;
    for (const std::string& item : seqItems) {
        const size_t comma = item.find(',');
        if (comma == std::string::npos) return false;
        double xRaw = 0.0, yRaw = 0.0;
        if (!parseDoubleStrict(std::string_view(item).substr(0, comma), xRaw) ||
            !parseDoubleStrict(std::string_view(item).substr(comma + 1), yRaw)) {
            return false;
        }
        const double x = clamp01(xRaw / 255.0);
        if (x <= prevX) {
            return false;
        }
        const double rawYNorm = clamp01(yRaw / 255.0);
        double y = rawYNorm;
        if (rawYNorm < prevY) {
            y = prevY;
            outApproximate = true;
        }
        prevX = x;
        prevY = y;
        parsed.emplace_back(x, y);
    }

    if (parsed.size() > 33u) {
        outApproximate = true;
        std::vector<std::pair<double, double>> decimated;
        decimated.reserve(33u);
        const size_t n = parsed.size();
        size_t lastIdx = 0;
        decimated.push_back(parsed.front());
        for (size_t k = 1; k < 32u; ++k) {
            size_t idx = static_cast<size_t>(std::llround(
                static_cast<double>(k) * static_cast<double>(n - 1u) / 32.0));
            if (idx <= lastIdx) idx = lastIdx + 1u;
            const size_t remainingSlots = 32u - k;
            if (idx + remainingSlots >= n) idx = (n - 1u) - remainingSlots;
            lastIdx = idx;
            decimated.push_back(parsed[idx]);
        }
        decimated.push_back(parsed.back());
        parsed = std::move(decimated);
    }

    Json pts = Json::array();
    for (const auto& pt : parsed) {
        pts.push_back(Json::array({pt.first, pt.second}));
    }
    outCurveObj = {
        {"mode", "custom"},
        {"points", std::move(pts)},
    };
    return true;
}

XmpOutcome runImportPipeline(
    std::string_view rawBytes,
    const std::string& sourceName,
    bool generateCube) {
    XmpOutcome err;
    std::string xmlText;
    if (!preScanXmlSecurity(rawBytes, xmlText, err)) {
        return err;
    }

    pugi::xml_document doc;
    const pugi::xml_parse_result parseRes = doc.load_buffer(
        xmlText.data(),
        xmlText.size(),
        pugi::parse_minimal | pugi::parse_pi | pugi::parse_escapes);
    if (!parseRes) {
        return makeError(
            XmpErrorKind::InvalidXml,
            "xml_parse_error",
            std::string("Failed parsing XMP XML: ") + parseRes.description());
    }
    if (!validateDomBudgets(doc, err)) {
        return err;
    }

    std::unordered_set<std::string> crsPrefixes;
    collectCrsPrefixes(doc, crsPrefixes);

    pugi::xml_node xmpmetaNode;
    for (pugi::xml_node c = doc.first_child(); c; c = c.next_sibling()) {
        if (c.type() != pugi::node_element) continue;
        if (xmpmetaNode || localNameOf(c.name()) != "xmpmeta") {
            return makeError(XmpErrorKind::InvalidXml, "invalid_xmp_root", "XMP root element must be x:xmpmeta");
        }
        xmpmetaNode = c;
    }
    if (!xmpmetaNode) {
        return makeError(XmpErrorKind::InvalidXml, "invalid_xmp_root", "XMP missing x:xmpmeta root element");
    }

    std::vector<pugi::xml_node> descriptions;
    for (pugi::xml_node rdf = xmpmetaNode.first_child(); rdf; rdf = rdf.next_sibling()) {
        if (rdf.type() != pugi::node_element || localNameOf(rdf.name()) != "RDF") continue;
        for (pugi::xml_node desc = rdf.first_child(); desc; desc = desc.next_sibling()) {
            if (desc.type() == pugi::node_element && localNameOf(desc.name()) == "Description") {
                descriptions.push_back(desc);
            }
        }
    }
    if (descriptions.empty()) {
        return makeError(XmpErrorKind::InvalidXml, "missing_rdf_description", "XMP missing xmpmeta/RDF/Description hierarchy");
    }

    std::unordered_map<std::string, std::string> bigTables;
    collectTableEntries(doc, crsPrefixes, bigTables);

    ParsedEnhancedProfile profile;
    std::vector<RawCrsEntry> paramEntries;
    std::string presetName;
    std::string groupName;
    std::string uuid;
    std::string presetType;
    std::string processVersion;
    std::string copyright;
    std::string dcTitle;

    pugi::xml_node lookNode;
    for (pugi::xml_node desc : descriptions) {
        for (pugi::xml_node c = desc.first_child(); c; c = c.next_sibling()) {
            if (isCrsName(c.name(), crsPrefixes) && localNameOf(c.name()) == "Look") {
                lookNode = c;
            }
            if (std::string_view(c.name()) == "dc:rights" && copyright.empty()) {
                copyright = readAltOrSeqText(c);
            }
            if (std::string_view(c.name()) == "dc:title" && dcTitle.empty()) {
                dcTitle = readAltOrSeqText(c);
            }
        }
        collectDescriptionAttributesAndChildren(desc, crsPrefixes, paramEntries);
    }

    auto applyMetadataString = [&](const std::string& key, const std::string& val) {
        if (key == "Name" && presetName.empty()) presetName = val;
        else if (key == "ShortName" && presetName.empty()) presetName = val;
        else if (key == "Group" && groupName.empty()) groupName = val;
        else if (key == "UUID" && uuid.empty()) uuid = val;
        else if (key == "PresetType" && presetType.empty()) presetType = val;
        else if (key == "ProcessVersion" && processVersion.empty()) processVersion = val;
        else if (key == "Copyright" && copyright.empty()) copyright = val;
        else if (key == "SupportsAmount") {
            bool b = false;
            if (parseBoolStrict(val, b)) profile.supportsAmount = b;
        } else if (key == "SupportsMonochrome") {
            bool b = false;
            if (parseBoolStrict(val, b)) profile.supportsMonochrome = b;
        }
    };

    for (const auto& entry : paramEntries) {
        if (!entry.isList) {
            applyMetadataString(entry.key, entry.scalarValue);
        }
    }

    std::vector<RawCrsEntry> lookParamEntries;
    bool lookHasAmountAttr = false;
    bool lookHasNonInlineRef = false;
    if (lookNode) {
        profile.hasLookNode = true;
        std::vector<pugi::xml_node> lookContainers{lookNode};
        for (pugi::xml_node c = lookNode.first_child(); c; c = c.next_sibling()) {
            if (localNameOf(c.name()) == "Description") {
                lookContainers.push_back(c);
            }
        }
        std::vector<pugi::xml_node> paramContainers;
        for (pugi::xml_node lc : lookContainers) {
            for (pugi::xml_attribute a = lc.first_attribute(); a; a = a.next_attribute()) {
                if (!isCrsName(a.name(), crsPrefixes)) continue;
                const std::string ln = localNameOf(a.name());
                if (ln == "Name") profile.profileName = trimCopy(a.value());
                else if (ln == "Group") profile.groupName = trimCopy(a.value());
                else if (ln == "UUID") {
                    if (uuid.empty()) uuid = trimCopy(a.value());
                } else if (ln == "Amount") {
                    double amt = 1.0;
                    if (parseDoubleStrict(a.value(), amt)) {
                        profile.lookAmount = amt;
                        lookHasAmountAttr = true;
                    }
                } else if (ln == "SupportsAmount") {
                    bool b = false;
                    if (parseBoolStrict(a.value(), b)) profile.supportsAmount = b;
                } else if (ln == "SupportsMonochrome") {
                    bool b = false;
                    if (parseBoolStrict(a.value(), b)) profile.supportsMonochrome = b;
                } else if (ln == "LookTable") {
                    profile.lookTableFp = asciiUpper(trimCopy(a.value()));
                } else if (ln == "RGBTable") {
                    profile.rgbTableFp = asciiUpper(trimCopy(a.value()));
                }
            }
            for (pugi::xml_node c = lc.first_child(); c; c = c.next_sibling()) {
                const std::string ln = localNameOf(c.name());
                if (isCrsName(c.name(), crsPrefixes)) {
                    if (ln == "Name" && profile.profileName.empty()) profile.profileName = readAltOrSeqText(c);
                    else if (ln == "Group" && profile.groupName.empty()) profile.groupName = readAltOrSeqText(c);
                    else if (ln == "UUID" && uuid.empty()) uuid = readAltOrSeqText(c);
                    else if (ln == "Amount") {
                        double amt = 1.0;
                        if (parseDoubleStrict(readAltOrSeqText(c), amt)) {
                            profile.lookAmount = amt;
                            lookHasAmountAttr = true;
                        }
                    } else if (ln == "LookTable") {
                        profile.lookTableFp = asciiUpper(readAltOrSeqText(c));
                    } else if (ln == "RGBTable") {
                        profile.rgbTableFp = asciiUpper(readAltOrSeqText(c));
                    } else if (ln == "Parameters") {
                        paramContainers.push_back(c);
                        for (pugi::xml_node pc = c.first_child(); pc; pc = pc.next_sibling()) {
                            if (localNameOf(pc.name()) == "Description") {
                                paramContainers.push_back(pc);
                            }
                        }
                    }
                }
            }
        }
        for (pugi::xml_node pc : paramContainers) {
            collectDescriptionAttributesAndChildren(pc, crsPrefixes, lookParamEntries);
            for (const auto& pe : lookParamEntries) {
                if (!pe.isList && pe.key == "LookTable") {
                    profile.lookTableFp = asciiUpper(pe.scalarValue);
                } else if (!pe.isList && pe.key == "RGBTable") {
                    profile.rgbTableFp = asciiUpper(pe.scalarValue);
                } else if (!pe.isList && pe.key == "ProcessVersion" && processVersion.empty()) {
                    processVersion = pe.scalarValue;
                }
            }
        }
    }

    if (profile.profileName.empty()) profile.profileName = presetName;
    if (profile.groupName.empty()) profile.groupName = groupName;

    if (!profile.lookTableFp.empty()) {
        if (!isHex32(profile.lookTableFp)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_bigtable_fingerprint", "crs:LookTable fingerprint is not 32 hex chars");
        }
        const auto it = bigTables.find(profile.lookTableFp);
        if (it == bigTables.end()) {
            return makeError(XmpErrorKind::InvalidXml, "missing_bigtable_data", "Missing crs:Table_" + profile.lookTableFp + " for LookTable");
        }
        std::vector<uint8_t> compressed, rawTable;
        std::string reason;
        if (!decodeAdobeZ85(it->second, compressed, reason)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_z85", reason);
        }
        if (!decompressZlibBigTable(compressed, rawTable, reason)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_zlib", reason);
        }
        if (!parseLookTable(rawTable, profile.lookTable, reason)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_bigtable", reason);
        }
        profile.hasLookTable = true;
    }

    if (!profile.rgbTableFp.empty()) {
        if (!isHex32(profile.rgbTableFp)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_bigtable_fingerprint", "crs:RGBTable fingerprint is not 32 hex chars");
        }
        const auto it = bigTables.find(profile.rgbTableFp);
        if (it == bigTables.end()) {
            return makeError(XmpErrorKind::InvalidXml, "missing_bigtable_data", "Missing crs:Table_" + profile.rgbTableFp + " for RGBTable");
        }
        std::vector<uint8_t> compressed, rawTable;
        std::string reason;
        if (!decodeAdobeZ85(it->second, compressed, reason)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_z85", reason);
        }
        if (!decompressZlibBigTable(compressed, rawTable, reason)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_zlib", reason);
        }
        if (!parseRgbTable(rawTable, profile.rgbTable, reason)) {
            return makeError(XmpErrorKind::InvalidXml, "invalid_bigtable", reason);
        }
        profile.hasRgbTable = true;
    }

    const bool isEnhancedProfile = profile.hasLookTable || profile.hasRgbTable;
    if (profile.hasLookNode && !isEnhancedProfile && !lookHasAmountAttr) {
        lookHasNonInlineRef = true;
    } else if (profile.hasLookNode && !isEnhancedProfile && !profile.profileName.empty()) {
        lookHasNonInlineRef = true;
    }

    std::vector<RawCrsEntry> allParamCandidates = paramEntries;
    if (!isEnhancedProfile && !lookParamEntries.empty()) {
        allParamCandidates.insert(allParamCandidates.end(), lookParamEntries.begin(), lookParamEntries.end());
    }

    Json values = Json::object();
    Json skippedItems = Json::array();
    Json warnings = Json::array();
    Json warningItems = Json::array();
    std::set<std::string> warningCodeSet;
    auto addWarning = [&](const std::string& code, const std::string& detail) {
        if (warningCodeSet.insert(code).second) {
            warnings.push_back(detail);
            warningItems.push_back({
                {"code", code},
                {"detail", detail},
            });
        }
    };
    std::set<std::string> skippedKeys;
    auto addSkipped = [&](const std::string& key, const std::string& reason, const std::string& detail) {
        const std::string fullKey = "crs:" + key;
        if (skippedKeys.insert(fullKey).second) {
            skippedItems.push_back({
                {"key", fullKey},
                {"reason", reason},
                {"detail", detail},
            });
        }
    };

    if (lookHasNonInlineRef) {
        addSkipped("Look", "unsupported_adaptive_or_proprietary", "External or look-without-table crs:Look reference cannot be resolved without embedded RGBTable/LookTable");
    }

    if (isEnhancedProfile && !lookParamEntries.empty()) {
        bool hasCompanionParams = false;
        for (const auto& pe : lookParamEntries) {
            if (pe.key != "ProcessVersion" && pe.key != "LookTable" && pe.key != "RGBTable" &&
                pe.key != "Name" && pe.key != "Group" && pe.key != "UUID" &&
                pe.key != "Version" && pe.key != "HasSettings") {
                hasCompanionParams = true;
                break;
            }
        }
        if (hasCompanionParams) {
            addWarning(
                "enhanced_profile_companion_parameters",
                "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT");
        }
    }

    std::map<std::string, std::string> scalarMap;
    std::map<std::string, std::vector<std::string>> listMap;
    for (const auto& entry : allParamCandidates) {
        if (entry.key == "Look" || entry.key == "LookTable" || entry.key == "RGBTable") continue;
        if (entry.isList) {
            listMap[entry.key] = entry.seqValues;
        } else {
            scalarMap[entry.key] = entry.scalarValue;
        }
    }

    auto hasNonZeroNumber = [&](const char* key, double& val) -> bool {
        const auto it = scalarMap.find(key);
        if (it == scalarMap.end()) return false;
        if (!parseDoubleStrict(it->second, val)) {
            addSkipped(key, "unsupported_value", "Non-numeric value: " + it->second);
            return false;
        }
        return true;
    };

    double num = 0.0;
    if (hasNonZeroNumber("Exposure2012", num)) {
        values["light.exposure"] = std::clamp(num, -5.0, 5.0);
    }
    if (hasNonZeroNumber("Contrast2012", num)) {
        values["light.contrast"] = 1.0 + std::clamp(num, -100.0, 100.0) / 100.0;
    }
    if (hasNonZeroNumber("Highlights2012", num)) {
        values["light.highlights"] = -std::clamp(num, -100.0, 100.0) / 100.0;
    }
    if (hasNonZeroNumber("Shadows2012", num)) {
        values["light.shadows"] = std::clamp(num, -100.0, 100.0) / 100.0;
    }
    if (hasNonZeroNumber("Whites2012", num)) {
        values["tone.white_point"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("Blacks2012", num)) {
        values["tone.black_point"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("Clarity2012", num)) {
        values["effects.clarity"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("Dehaze", num)) {
        values["effects.dehaze"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("Texture", num)) {
        values["effects.texture"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("Vibrance", num)) {
        values["color.vibrance"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("Saturation", num)) {
        values["color.saturation"] = 1.0 + std::clamp(num, -100.0, 100.0) / 100.0;
    }

    double incTemp = 0.0, incTint = 0.0;
    const bool hasIncTemp = hasNonZeroNumber("IncrementalTemperature", incTemp);
    const bool hasIncTint = hasNonZeroNumber("IncrementalTint", incTint);
    const bool hasNonZeroInc = (hasIncTemp && incTemp != 0.0) || (hasIncTint && incTint != 0.0);
    {
        const auto wbIt = scalarMap.find("WhiteBalance");
        const bool hasTemp = scalarMap.count("Temperature") > 0;
        const bool hasTint = scalarMap.count("Tint") > 0;
        const std::string wbStr = (wbIt != scalarMap.end()) ? asciiLower(wbIt->second) : std::string{};
        if (wbStr == "as shot") {
        } else if (!wbStr.empty() && wbStr != "custom") {
            addSkipped("WhiteBalance", "unsupported_named_white_balance", "Named WhiteBalance '" + wbIt->second + "' is not mapped into Kelvin/Tint");
        } else if (wbStr == "custom" && !hasTemp && !hasNonZeroInc) {
            addSkipped("WhiteBalance", "incomplete_xmp_white_balance", "WhiteBalance='Custom' requires Temperature");
        } else if (hasTemp) {
            double temp = 6500.0, tint = 0.0;
            bool ok = hasNonZeroNumber("Temperature", temp);
            if (hasTint && !hasNonZeroNumber("Tint", tint)) ok = false;
            if (ok) {
                values["color.white_balance.mode"] = "temperature";
                values["color.white_balance.temperature_kelvin"] = std::clamp(temp, 2000.0, 50000.0);
                values["color.white_balance.tint"] = std::clamp(tint, -150.0, 150.0);
            }
        } else if (hasTint) {
            addSkipped("Tint", "incomplete_xmp_white_balance", "Tint without Temperature cannot establish Kelvin white balance");
        }
        if (hasNonZeroInc) {
            if (!hasTemp && (wbStr.empty() || wbStr == "custom")) {
                values["color.white_balance.mode"] = "relative";
                values["color.white_balance.temperature_kelvin"] = static_cast<double>(displayV5RelativeWbKelvinFromSlider(hasIncTemp ? incTemp : 0.0));
                values["color.white_balance.tint"] = static_cast<double>(displayV5RelativeWbTintFromSlider(hasIncTint ? incTint : 0.0));
            } else {
                const std::string msg = "Skipped because XMP also specifies conflicting white balance";
                if (hasIncTemp && incTemp != 0.0) addSkipped("IncrementalTemperature", "conflicting_relative_wb", msg);
                if (hasIncTint && incTint != 0.0) addSkipped("IncrementalTint", "conflicting_relative_wb", msg);
            }
        }
    }

    static constexpr std::array<std::pair<const char*, const char*>, 8> kHslChannels = {{
        {"Red", "red"},
        {"Orange", "orange"},
        {"Yellow", "yellow"},
        {"Green", "green"},
        {"Aqua", "aqua"},
        {"Blue", "blue"},
        {"Purple", "purple"},
        {"Magenta", "magenta"},
    }};
    for (const auto& ch : kHslChannels) {
        if (hasNonZeroNumber((std::string("HueAdjustment") + ch.first).c_str(), num)) {
            values[std::string("color.hsl.hue.") + ch.second] = std::clamp(num, -100.0, 100.0);
        }
        if (hasNonZeroNumber((std::string("SaturationAdjustment") + ch.first).c_str(), num)) {
            values[std::string("color.hsl.saturation.") + ch.second] = std::clamp(num, -100.0, 100.0);
        }
        if (hasNonZeroNumber((std::string("LuminanceAdjustment") + ch.first).c_str(), num)) {
            values[std::string("color.hsl.lightness.") + ch.second] = std::clamp(num, -100.0, 100.0);
        }
    }

    {
        bool bwEnabled = false;
        bool hasBwToggle = false;
        const auto it = scalarMap.find("ConvertToGrayscale");
        if (it != scalarMap.end()) {
            if (!parseBoolStrict(it->second, bwEnabled)) {
                addSkipped("ConvertToGrayscale", "unsupported_value", "Invalid boolean: " + it->second);
            } else {
                hasBwToggle = true;
            }
        }
        Json bwMixer = {
            {"red", 0.0}, {"orange", 0.0}, {"yellow", 0.0}, {"green", 0.0},
            {"aqua", 0.0}, {"blue", 0.0}, {"purple", 0.0}, {"magenta", 0.0},
        };
        bool hasMixer = false;
        for (const auto& ch : kHslChannels) {
            if (hasNonZeroNumber((std::string("GrayMixer") + ch.first).c_str(), num)) {
                bwMixer[ch.second] = std::clamp(num, -100.0, 100.0);
                hasMixer = true;
            }
        }
        if (hasBwToggle && (bwEnabled || hasMixer)) {
            values["color.bw.enabled"] = bwEnabled;
        }
        if (hasMixer) {
            values["color.bw.mixer"] = std::move(bwMixer);
        }
    }

    static constexpr std::array<std::pair<const char*, const char*>, 7> kCalibFields = {{
        {"ShadowTint", "color.calibration.shadow_tint"},
        {"RedHue", "color.calibration.red_hue"},
        {"RedSaturation", "color.calibration.red_saturation"},
        {"GreenHue", "color.calibration.green_hue"},
        {"GreenSaturation", "color.calibration.green_saturation"},
        {"BlueHue", "color.calibration.blue_hue"},
        {"BlueSaturation", "color.calibration.blue_saturation"},
    }};
    for (const auto& cf : kCalibFields) {
        if (hasNonZeroNumber(cf.first, num)) {
            values[cf.second] = std::clamp(num, -100.0, 100.0);
        }
    }

    auto mapWheel = [&](const char* targetId, const char* hueKey, const char* satKey, const char* lumKey,
                        const char* fallbackHueKey, const char* fallbackSatKey) {
        double h = 0.0, s = 0.0, l = 0.0;
        bool touched = false;
        bool hasLum = false;
        if (hasNonZeroNumber(hueKey, num)) { h = wrapHue360(num); touched = true; }
        else if (fallbackHueKey && hasNonZeroNumber(fallbackHueKey, num)) { h = wrapHue360(num); touched = true; }
        if (hasNonZeroNumber(satKey, num)) { s = std::clamp(num, 0.0, 100.0); touched = true; }
        else if (fallbackSatKey && hasNonZeroNumber(fallbackSatKey, num)) { s = std::clamp(num, 0.0, 100.0); touched = true; }
        if (lumKey && hasNonZeroNumber(lumKey, num)) { l = std::clamp(num, -100.0, 100.0); touched = true; hasLum = true; }
        if (touched) {
            Json w = {{"hue", h}, {"saturation", s}};
            if (hasLum) w["luminance"] = l;
            values[targetId] = std::move(w);
        }
    };
    mapWheel("color.grading.shadows", "ColorGradeShadowHue", "ColorGradeShadowSat", "ColorGradeShadowLum",
             "SplitToningShadowHue", "SplitToningShadowSaturation");
    mapWheel("color.grading.midtones", "ColorGradeMidtoneHue", "ColorGradeMidtoneSat", "ColorGradeMidtoneLum",
             nullptr, nullptr);
    mapWheel("color.grading.highlights", "ColorGradeHighlightHue", "ColorGradeHighlightSat", "ColorGradeHighlightLum",
             "SplitToningHighlightHue", "SplitToningHighlightSaturation");
    mapWheel("color.grading.global", "ColorGradeGlobalHue", "ColorGradeGlobalSat", "ColorGradeGlobalLum",
             nullptr, nullptr);
    if (hasNonZeroNumber("ColorGradeBlending", num)) {
        values["color.grading.blending"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("ColorGradeBalance", num)) {
        values["color.grading.balance"] = std::clamp(num, -100.0, 100.0);
    } else if (hasNonZeroNumber("SplitToningBalance", num)) {
        values["color.grading.balance"] = std::clamp(num, -100.0, 100.0);
    }

    {
        Json curveObj;
        bool hasCompositeCurve = false;
        bool curveApprox = false;
        if (const auto it = listMap.find("ToneCurvePV2012"); it != listMap.end()) {
            bool approx = false;
            if (!parseCurvePoints(it->second, curveObj, approx)) {
                addSkipped("ToneCurvePV2012", "unsupported_value", "Invalid ToneCurvePV2012 sequence");
            } else if (!isIdentityCurveObj(curveObj)) {
                hasCompositeCurve = true;
                curveApprox |= approx;
            }
        }
        Json channels = Json::object();
        static constexpr std::array<std::pair<const char*, const char*>, 3> kCurveChannels = {{
            {"ToneCurvePV2012Red", "red"},
            {"ToneCurvePV2012Green", "green"},
            {"ToneCurvePV2012Blue", "blue"},
        }};
        for (const auto& cc : kCurveChannels) {
            if (const auto it = listMap.find(cc.first); it != listMap.end()) {
                Json chObj;
                bool approx = false;
                if (!parseCurvePoints(it->second, chObj, approx)) {
                    addSkipped(cc.first, "unsupported_value", "Invalid channel curve sequence");
                } else if (!isIdentityCurveObj(chObj)) {
                    channels[cc.second] = std::move(chObj);
                    curveApprox |= approx;
                }
            }
        }
        if (!channels.empty()) {
            if (!hasCompositeCurve) {
                curveObj = {{"mode", "legacy"}, {"points", Json::array()}};
            }
            for (const char* cname : {"red", "green", "blue"}) {
                if (!channels.contains(cname)) {
                    channels[cname] = {{"mode", "legacy"}, {"points", Json::array()}};
                }
            }
            curveObj["channels"] = std::move(channels);
            hasCompositeCurve = true;
        }
        if (hasCompositeCurve) {
            values["light.curve"] = std::move(curveObj);
        }
        if (curveApprox) {
            addWarning(
                "tone_curve_adjusted_approximate",
                "ToneCurvePV2012 adjusted (approximate: >33-point decimation or monotone overshoot clamping)");
        }
    }
    {
        double ph = 0.0, pl = 0.0, pd = 0.0, ps = 0.0;
        double sShadow = 0.25, sMid = 0.50, sHigh = 0.75;
        bool hasParam = false;
        if (hasNonZeroNumber("ParametricHighlights", num)) { ph = std::clamp(num, -100.0, 100.0); hasParam = true; }
        if (hasNonZeroNumber("ParametricLights", num)) { pl = std::clamp(num, -100.0, 100.0); hasParam = true; }
        if (hasNonZeroNumber("ParametricDarks", num)) { pd = std::clamp(num, -100.0, 100.0); hasParam = true; }
        if (hasNonZeroNumber("ParametricShadows", num)) { ps = std::clamp(num, -100.0, 100.0); hasParam = true; }
        if (hasNonZeroNumber("ParametricShadowSplit", num)) { sShadow = std::clamp(num / 100.0, 0.05, 0.45); hasParam = true; }
        if (hasNonZeroNumber("ParametricMidtoneSplit", num)) { sMid = std::clamp(num / 100.0, 0.25, 0.75); hasParam = true; }
        if (hasNonZeroNumber("ParametricHighlightSplit", num)) { sHigh = std::clamp(num / 100.0, 0.55, 0.95); hasParam = true; }
        if (hasParam) {
            sMid = std::max(sMid, sShadow + 0.02);
            if (sMid > 0.75) {
                sMid = 0.75;
                sShadow = std::min(sShadow, sMid - 0.02);
            }
            sHigh = std::max(sHigh, sMid + 0.02);
            if (sHigh > 0.95) {
                sHigh = 0.95;
                sMid = std::min(sMid, sHigh - 0.02);
                sShadow = std::min(sShadow, sMid - 0.02);
            }
            values["light.curve.parametric"] = {
                {"highlights", ph},
                {"lights", pl},
                {"darks", pd},
                {"shadows", ps},
                {"split_shadow", sShadow},
                {"split_midtone", sMid},
                {"split_highlight", sHigh},
            };
        }
    }

    if (hasNonZeroNumber("PostCropVignetteAmount", num)) {
        values["effects.vignette.amount"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("PostCropVignetteMidpoint", num)) {
        values["effects.vignette.midpoint"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("PostCropVignetteRoundness", num)) {
        values["effects.vignette.roundness"] = std::clamp(num, -100.0, 100.0);
    }
    if (hasNonZeroNumber("PostCropVignetteFeather", num)) {
        values["effects.vignette.feather"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("PostCropVignetteHighlightContrast", num)) {
        values["effects.vignette.highlights"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("GrainAmount", num)) {
        values["effects.grain.amount"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("GrainSize", num)) {
        values["effects.grain.size"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("GrainFrequency", num)) {
        values["effects.grain.roughness"] = std::clamp(num, 0.0, 100.0);
    }

    if (hasNonZeroNumber("Sharpness", num)) {
        const double sharpnessVal = std::clamp(num, 0.0, 150.0) / 100.0;
        values["detail.sharpening"] = sharpnessVal;
        if (sharpnessVal > 0.0) {
            values["detail.sharpening.luminance_v2"] = true;
        }
    }
    if (hasNonZeroNumber("SharpenRadius", num)) {
        values["detail.sharpening.radius"] = std::clamp(num, 0.5, 3.0);
    }
    if (hasNonZeroNumber("SharpenDetail", num)) {
        values["detail.sharpening.detail"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("SharpenEdgeMasking", num)) {
        values["detail.sharpening.masking"] = std::clamp(num, 0.0, 100.0);
    }
    if (hasNonZeroNumber("LuminanceSmoothing", num) && num != 0.0) {
        addSkipped("LuminanceSmoothing", "unsupported_geometry_or_denoise", "XMP denoise LuminanceSmoothing is not mapped");
    }
    if (hasNonZeroNumber("ColorNoiseReduction", num) && num != 0.0) {
        addSkipped("ColorNoiseReduction", "unsupported_geometry_or_denoise", "XMP denoise ColorNoiseReduction is not mapped");
    }

    if (hasNonZeroNumber("DefringePurpleAmount", num)) {
        values["geometry.lens.defringe_purple_amount"] = std::clamp(num, 0.0, 20.0);
    }
    if (scalarMap.count("DefringePurpleHueLo") || scalarMap.count("DefringePurpleHueHi")) {
        double lo = 30.0, hi = 70.0;
        bool ok = true;
        if (scalarMap.count("DefringePurpleHueLo") && !hasNonZeroNumber("DefringePurpleHueLo", lo)) ok = false;
        if (scalarMap.count("DefringePurpleHueHi") && !hasNonZeroNumber("DefringePurpleHueHi", hi)) ok = false;
        if (ok) values["geometry.lens.defringe_purple_hue"] = std::clamp((lo + hi) * 0.5, 0.0, 100.0);
    }
    if (hasNonZeroNumber("DefringeGreenAmount", num)) {
        values["geometry.lens.defringe_green_amount"] = std::clamp(num, 0.0, 20.0);
    }
    if (scalarMap.count("DefringeGreenHueLo") || scalarMap.count("DefringeGreenHueHi")) {
        double lo = 30.0, hi = 70.0;
        bool ok = true;
        if (scalarMap.count("DefringeGreenHueLo") && !hasNonZeroNumber("DefringeGreenHueLo", lo)) ok = false;
        if (scalarMap.count("DefringeGreenHueHi") && !hasNonZeroNumber("DefringeGreenHueHi", hi)) ok = false;
        if (ok) values["geometry.lens.defringe_green_hue"] = std::clamp((lo + hi) * 0.5, 0.0, 100.0);
    }
    if (hasNonZeroNumber("AutoLateralCA", num) && num != 0.0) {
        addSkipped("AutoLateralCA", "unsupported_geometry_or_denoise", "AutoLateralCA is not mapped into portable presets");
    }
    if (hasNonZeroNumber("LensProfileEnable", num) && num != 0.0) {
        addSkipped("LensProfileEnable", "unsupported_geometry_or_denoise", "LensProfileEnable is not mapped into portable presets");
    }

    if (!processVersion.empty()) {
        double pvNum = 0.0;
        if (parseDoubleStrict(processVersion, pvNum) && pvNum < 6.7) {
            addSkipped("ProcessVersion", "unsupported_legacy_process_version", "Legacy ProcessVersion < 6.7 is unsupported");
        }
    }

    static const std::unordered_set<std::string> kMetadataOnlyKeys = {
        "Version", "ProcessVersion", "HasSettings", "PresetType", "Cluster",
        "UUID", "SupportsAmount", "SupportsColor", "SupportsMonochrome",
        "SupportsHighDynamicRange", "SupportsNormalDynamicRange",
        "SupportsOutputReferred", "SupportsSceneReferred",
        "CameraModelRestriction", "Copyright", "Name", "ShortName", "SortName",
        "Group", "Description", "CompatibleVersion", "AlreadyApplied",
        "ToneCurveName2012",
        "WhiteBalance", "Temperature", "Tint",
        "IncrementalTemperature", "IncrementalTint",
        "Exposure2012", "Contrast2012", "Highlights2012", "Shadows2012",
        "Whites2012", "Blacks2012", "Clarity2012", "Dehaze", "Texture",
        "Vibrance", "Saturation",
        "ConvertToGrayscale",
        "ShadowTint", "RedHue", "RedSaturation", "GreenHue", "GreenSaturation",
        "BlueHue", "BlueSaturation",
        "ColorGradeShadowHue", "ColorGradeShadowSat", "ColorGradeShadowLum",
        "ColorGradeMidtoneHue", "ColorGradeMidtoneSat", "ColorGradeMidtoneLum",
        "ColorGradeHighlightHue", "ColorGradeHighlightSat", "ColorGradeHighlightLum",
        "ColorGradeGlobalHue", "ColorGradeGlobalSat", "ColorGradeGlobalLum",
        "ColorGradeBlending", "ColorGradeBalance",
        "SplitToningShadowHue", "SplitToningShadowSaturation",
        "SplitToningHighlightHue", "SplitToningHighlightSaturation", "SplitToningBalance",
        "ToneCurvePV2012", "ToneCurvePV2012Red", "ToneCurvePV2012Green", "ToneCurvePV2012Blue",
        "ParametricHighlights", "ParametricLights", "ParametricDarks", "ParametricShadows",
        "ParametricShadowSplit", "ParametricMidtoneSplit", "ParametricHighlightSplit",
        "PostCropVignetteAmount", "PostCropVignetteMidpoint", "PostCropVignetteRoundness",
        "PostCropVignetteFeather", "PostCropVignetteHighlightContrast",
        "GrainAmount", "GrainSize", "GrainFrequency",
        "Sharpness", "SharpenRadius", "SharpenDetail", "SharpenEdgeMasking",
        "LuminanceSmoothing", "ColorNoiseReduction",
        "DefringePurpleAmount", "DefringePurpleHueLo", "DefringePurpleHueHi",
        "DefringeGreenAmount", "DefringeGreenHueLo", "DefringeGreenHueHi",
        "AutoLateralCA", "LensProfileEnable",
    };
    static const std::unordered_set<std::string> kGeometrySkippedKeys = {
        "HasCrop", "CropTop", "CropLeft", "CropBottom", "CropRight", "CropAngle",
        "PerspectiveUpright", "PerspectiveVertical", "PerspectiveHorizontal",
        "PerspectiveRotate", "PerspectiveScale", "PerspectiveAspect",
        "PerspectiveX", "PerspectiveY",
    };
    static const std::unordered_set<std::string> kLegacyPvKeys = {
        "Exposure", "Recovery", "FillLight", "Blacks", "Brightness", "Contrast",
        "Clarity", "ToneCurve", "ToneCurveName",
    };
    static const std::unordered_set<std::string> kCameraProfileKeys = {
        "CameraProfile", "CameraProfileDigest", "RawFileName",
    };
    static const std::unordered_set<std::string> kLocalOrMaskKeys = {
        "MaskGroupBasedCorrections", "PaintBasedCorrections",
        "GradientBasedCorrections", "CircularGradientBasedCorrections",
        "RetouchAreas",
    };
    static const std::unordered_set<std::string> kAdaptiveOrProprietaryKeys = {
        "LensBlur", "HDREditMode", "HDRMaxValue", "ToneMapStrength",
        "OverrideLookVignette",
    };

    for (const auto& entry : allParamCandidates) {
        if (entry.key == "Look" || entry.key == "LookTable" || entry.key == "RGBTable") continue;
        if (entry.key.rfind("HueAdjustment", 0) == 0 ||
            entry.key.rfind("SaturationAdjustment", 0) == 0 ||
            entry.key.rfind("LuminanceAdjustment", 0) == 0 ||
            entry.key.rfind("GrayMixer", 0) == 0) {
            continue;
        }
        if (entry.key == "PostCropVignetteStyle") {
            if (entry.scalarValue != "1") {
                addSkipped(entry.key, "unsupported_vignette_style", "Only PostCropVignetteStyle='1' is supported");
            }
            continue;
        }
        if (kMetadataOnlyKeys.count(entry.key) > 0) continue;
        if (kCameraProfileKeys.count(entry.key) > 0) {
            addSkipped(entry.key, "unsupported_adobe_camera_profile", "Adobe CameraProfile metadata is not mapped");
            continue;
        }
        if (entry.key == "PointColors") {
            addSkipped(entry.key, "unsupported_point_color_encoding", "Adobe PointColors encoding is not mapped");
            continue;
        }
        if (kLocalOrMaskKeys.count(entry.key) > 0 || entry.key.rfind("Mask", 0) == 0) {
            addSkipped(entry.key, "unsupported_local_or_ai_mask", "Local masks, AI masks, and retouch corrections are not mapped");
            continue;
        }
        if (kAdaptiveOrProprietaryKeys.count(entry.key) > 0 ||
            entry.key.rfind("EnableHDR", 0) == 0 ||
            entry.key.rfind("Adaptive", 0) == 0) {
            addSkipped(entry.key, "unsupported_adaptive_or_proprietary", "Adaptive or proprietary Adobe feature is not mapped");
            continue;
        }
        if (kLegacyPvKeys.count(entry.key) > 0) {
            addSkipped(entry.key, "unsupported_legacy_process_version", "Legacy PV2003/PV2010 tone/curve setting is not mapped");
            continue;
        }
        if (entry.key.rfind("LensProfile", 0) == 0 ||
            entry.key.rfind("LensManualDistortion", 0) == 0 ||
            entry.key == "Defringe" ||
            entry.key == "ChromaticAberrationB" ||
            entry.key == "ChromaticAberrationR" ||
            entry.key == "VignetteAmount" ||
            entry.key == "VignetteMidpoint") {
            addSkipped(entry.key, "unsupported_geometry_or_denoise", "Adobe lens/geometry/denoise setting is not mapped");
            continue;
        }
        if (kGeometrySkippedKeys.count(entry.key) > 0) {
            if (entry.key == "HasCrop") {
                bool hc = false;
                if (parseBoolStrict(entry.scalarValue, hc) && !hc) continue;
            }
            addSkipped(entry.key, "non_transferable_geometry", "Geometry/crop XMP setting is not mapped into portable presets");
            continue;
        }
        addSkipped(entry.key, "unsupported_xmp_tag", "Unsupported or unmapped Adobe Camera Raw XMP tag");
    }

    XmpKind kind = XmpKind::Unknown;
    if (isEnhancedProfile) {
        kind = XmpKind::EnhancedProfile;
    } else if (!values.empty() || !skippedItems.empty() || !presetType.empty() || !processVersion.empty()) {
        kind = XmpKind::ParametricPreset;
    }

    if (generateCube && kind != XmpKind::EnhancedProfile) {
        return makeError(
            XmpErrorKind::Unsupported,
            "not_enhanced_profile",
            "XMP input does not contain an Enhanced Profile with RGBTable or LookTable");
    }

    std::string cubeBytes;
    std::string sourceSha256;
    uint64_t sourceBytes = 0;
    if (isEnhancedProfile) {
        if (!generateCompatibleCube(profile, cubeBytes, sourceSha256, sourceBytes, err)) {
            return err;
        }
    }

    Json mappedFields = Json::array();
    for (const auto& kv : values.items()) {
        mappedFields.push_back(kv.key());
    }

    Json presetPayload = nullptr;
    if (!values.empty()) {
        const bool payloadIsRaw = values.contains("color.white_balance.mode") &&
                                  values.at("color.white_balance.mode") == "temperature";
        if (payloadIsRaw) {
            addWarning(
                "raw_only_white_balance",
                "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target");
        }
        const std::string ident = !sourceName.empty()
            ? sourceName
            : (!uuid.empty() ? ("xmp:" + uuid) : "xmp-import");
        presetPayload = {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {
                {"identifier", ident},
                {"is_raw", payloadIsRaw},
                {"processing_version", static_cast<int>(ProcessingVersion::BasicV5)},
            }},
            {"values", values},
        };
    }

    const char* kindStr = "unknown";
    if (kind == XmpKind::EnhancedProfile) kindStr = "enhanced_profile";
    else if (kind == XmpKind::ParametricPreset) kindStr = "parametric_preset";

    Json report = {
        {"schema", "rawlab.xmp_import.v1"},
        {"kind", kindStr},
        {"kind_code", static_cast<int>(kind)},
        {"profile_name", profile.profileName.empty() ? Json(nullptr) : Json(profile.profileName)},
        {"dc_title", dcTitle.empty() ? Json(nullptr) : Json(dcTitle)},
        {"group", profile.groupName.empty() ? Json(nullptr) : Json(profile.groupName)},
        {"uuid", uuid.empty() ? Json(nullptr) : Json(uuid)},
        {"copyright", copyright.empty() ? Json(nullptr) : Json(copyright)},
        {"preset_type", presetType.empty() ? Json(nullptr) : Json(presetType)},
        {"process_version", processVersion.empty() ? Json(nullptr) : Json(processVersion)},
        {"supports_amount", profile.supportsAmount},
        {"supports_monochrome", profile.supportsMonochrome},
        {"default_amount", profile.lookAmount},
        {"has_look_table", profile.hasLookTable},
        {"has_rgb_table", profile.hasRgbTable},
        {"look_table", profile.hasLookTable ? Json{
            {"hue_divisions", profile.lookTable.hueDivisions},
            {"sat_divisions", profile.lookTable.satDivisions},
            {"val_divisions", profile.lookTable.valDivisions},
            {"encoding", profile.lookTable.encoding == LookTableEncoding::Srgb ? "srgb" : "linear"},
            {"min_amount", profile.lookTable.minAmount},
            {"max_amount", profile.lookTable.maxAmount},
        } : Json(nullptr)},
        {"rgb_table", profile.hasRgbTable ? Json{
            {"dimensions", profile.rgbTable.dimensions},
            {"divisions", profile.rgbTable.divisions},
            {"primaries", static_cast<uint32_t>(profile.rgbTable.primaries)},
            {"gamma", static_cast<uint32_t>(profile.rgbTable.gamma)},
            {"gamut", static_cast<uint32_t>(profile.rgbTable.gamut)},
            {"min_amount", profile.rgbTable.minAmount},
            {"max_amount", profile.rgbTable.maxAmount},
        } : Json(nullptr)},
        {"cube_contract_state", isEnhancedProfile ? Json(static_cast<int>(LUTContractState::ApproximateBase)) : Json(nullptr)},
        {"source_bytes", isEnhancedProfile ? Json(sourceBytes) : Json(nullptr)},
        {"source_sha256", isEnhancedProfile ? Json(sourceSha256) : Json(nullptr)},
        {"preset_payload", std::move(presetPayload)},
        {"mapped_fields", std::move(mappedFields)},
        {"skipped_items", std::move(skippedItems)},
        {"warnings", std::move(warnings)},
        {"warning_items", std::move(warningItems)},
        {"sidecar_written", false},
    };

    XmpOutcome out;
    out.ok = true;
    out.value.kind = kind;
    out.value.reportJson = report.dump();
    out.value.cubeBytes = std::move(cubeBytes);
    out.value.sourceSha256 = std::move(sourceSha256);
    out.value.sourceBytes = sourceBytes;
    out.value.profileName = profile.profileName;
    out.value.dcTitle = dcTitle;
    return out;
}

XmpOutcome readXmpFileBounded(const std::string& path, std::string& outBytes) {
    outBytes.clear();
    if (path.empty()) {
        return makeError(XmpErrorKind::InvalidArgument, "invalid_argument", "XMP path cannot be empty");
    }
    PinnedSourceOptions opts;
    opts.rejectSymlink = true;
    opts.allowEmpty = true;
    opts.computeSha256 = false;
    opts.maxBytes = kMaxXmpFileBytes;
    PinnedSourceFile pinned;
    std::vector<uint8_t> buf;
    std::string msg;
    const SourcePinStatus status = PinnedSourceFile::pinAndRead(
        std::filesystem::u8path(path),
        opts,
        pinned,
        buf,
        &msg);
    if (status == SourcePinStatus::TooLarge) {
        return makeError(XmpErrorKind::SecurityLimit, "xmp_too_large", msg.empty() ? "XMP file exceeds 16 MiB limit" : msg);
    }
    if (status == SourcePinStatus::InvalidPath) {
        return makeError(XmpErrorKind::InvalidArgument, "invalid_path", msg.empty() ? "Invalid or symlink XMP path" : msg);
    }
    if (status != SourcePinStatus::Ok) {
        return makeError(XmpErrorKind::IoError, "io_error", msg.empty() ? "Failed reading XMP file" : msg);
    }
    outBytes.assign(reinterpret_cast<const char*>(buf.data()), buf.size());
    XmpOutcome ok;
    ok.ok = true;
    return ok;
}

}

XmpOutcome inspectXmpBytes(const void* data, size_t sizeBytes, const std::string& sourceName) {
    if (!data && sizeBytes > 0) {
        return makeError(XmpErrorKind::InvalidArgument, "invalid_argument", "XMP data pointer is null");
    }
    if (sizeBytes == 0) {
        return makeError(XmpErrorKind::InvalidArgument, "empty_xmp", "XMP input cannot be empty");
    }
    if (sizeBytes > kMaxXmpFileBytes) {
        return makeError(XmpErrorKind::SecurityLimit, "xmp_too_large", "XMP input exceeds 16 MiB limit");
    }
    const std::string_view view(static_cast<const char*>(data), sizeBytes);
    return runImportPipeline(view, sourceName, false);
}

XmpOutcome inspectXmpFile(const std::string& path) {
    std::string raw;
    XmpOutcome readOut = readXmpFileBounded(path, raw);
    if (!readOut.ok) {
        return readOut;
    }
    const std::string name = std::filesystem::u8path(path).filename().u8string();
    return runImportPipeline(raw, name, false);
}

XmpOutcome convertEnhancedProfileBytes(const void* data, size_t sizeBytes, const std::string& sourceName) {
    if (!data && sizeBytes > 0) {
        return makeError(XmpErrorKind::InvalidArgument, "invalid_argument", "XMP data pointer is null");
    }
    if (sizeBytes == 0) {
        return makeError(XmpErrorKind::InvalidArgument, "empty_xmp", "XMP input cannot be empty");
    }
    if (sizeBytes > kMaxXmpFileBytes) {
        return makeError(XmpErrorKind::SecurityLimit, "xmp_too_large", "XMP input exceeds 16 MiB limit");
    }
    const std::string_view view(static_cast<const char*>(data), sizeBytes);
    return runImportPipeline(view, sourceName, true);
}

XmpOutcome convertEnhancedProfileFile(const std::string& path) {
    std::string raw;
    XmpOutcome readOut = readXmpFileBounded(path, raw);
    if (!readOut.ok) {
        return readOut;
    }
    const std::string name = std::filesystem::u8path(path).filename().u8string();
    return runImportPipeline(raw, name, true);
}

}
}
