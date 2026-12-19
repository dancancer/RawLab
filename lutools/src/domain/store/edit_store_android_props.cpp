#include "domain/store/edit_store_internal.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace sony2fuji {
namespace store {

using platform::StoreError;

// ---------------------------------------------------------------------------
// Base64URL & ISO-8859-1 Java .properties helpers (Android edits.properties)
// ---------------------------------------------------------------------------

int base64UrlDecodeChar(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

bool decodeBase64UrlNoPad(const std::string& input, std::string& outBytes) {
    if (input.empty()) return false;
    if (input.find('=') != std::string::npos) return false;
    const size_t rem = input.size() % 4;
    if (rem == 1) return false;

    outBytes.clear();
    outBytes.reserve((input.size() * 3) / 4);

    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : input) {
        const int v = base64UrlDecodeChar(c);
        if (v < 0) return false;
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            outBytes.push_back(static_cast<char>((buf >> bits) & 0xFFu));
        }
    }
    // Verify unused padding bits are zero (canonical encoding)
    if (bits > 0 && ((buf & ((1u << bits) - 1u)) != 0)) {
        return false;
    }
    return true;
}

std::string encodeBase64UrlNoPad(const std::string& bytes) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i < bytes.size()) {
        const uint32_t b0 = static_cast<unsigned char>(bytes[i++]);
        const bool hasB1 = i < bytes.size();
        const uint32_t b1 = hasB1 ? static_cast<unsigned char>(bytes[i++]) : 0u;
        const bool hasB2 = i < bytes.size();
        const uint32_t b2 = hasB2 ? static_cast<unsigned char>(bytes[i++]) : 0u;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlphabet[(triple >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12) & 0x3Fu]);
        if (hasB1) out.push_back(kAlphabet[(triple >> 6) & 0x3Fu]);
        if (hasB2) out.push_back(kAlphabet[triple & 0x3Fu]);
    }
    return out;
}

bool isValidUtf8Strict(const std::string& s) {
    const auto* b = reinterpret_cast<const unsigned char*>(s.data());
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char b0 = b[i];
        if (b0 < 0x80) {
            ++i;
        } else if ((b0 & 0xE0) == 0xC0) {
            if (i + 1 >= s.size() || (b[i + 1] & 0xC0) != 0x80) return false;
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1F) << 6) | (b[i + 1] & 0x3F);
            if (cp < 0x80) return false;
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 >= s.size() || (b[i + 1] & 0xC0) != 0x80 || (b[i + 2] & 0xC0) != 0x80) return false;
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0F) << 12) |
                                (static_cast<uint32_t>(b[i + 1] & 0x3F) << 6) | (b[i + 2] & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0) {
            if (i + 3 >= s.size() || (b[i + 1] & 0xC0) != 0x80 || (b[i + 2] & 0xC0) != 0x80 || (b[i + 3] & 0xC0) != 0x80) return false;
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07) << 18) |
                                (static_cast<uint32_t>(b[i + 1] & 0x3F) << 12) |
                                (static_cast<uint32_t>(b[i + 2] & 0x3F) << 6) | (b[i + 3] & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

void appendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

void requireValidUtf8(const std::string& s, const char* fieldName) {
    if (!isValidUtf8Strict(s) || s.find('\0') != std::string::npos) {
        throw StoreError(2, "invalid_argument", std::string(fieldName) + " contains invalid UTF-8");
    }
}

void requireValidPhotoKey(const std::string& photoKey) {
    if (photoKey.empty()) {
        throw StoreError(2, "invalid_argument", "photo_key cannot be empty");
    }
    requireValidUtf8(photoKey, "photo_key");
}

std::vector<std::string> splitPreserveEmpty(const std::string& s, char delim) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t pos = s.find(delim, start);
        if (pos == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

double parseStrictFiniteDouble(const std::string& tok, const char* errMsg) {
    if (tok.empty() || std::isspace(static_cast<unsigned char>(tok[0])) ||
        tok.find('x') != std::string::npos || tok.find('X') != std::string::npos) {
        throw StoreError(6, "output_io_error", errMsg);
    }
    char* endPtr = nullptr;
    const double v = std::strtod(tok.c_str(), &endPtr);
    if (endPtr != tok.c_str() + tok.size() || !std::isfinite(v)) {
        throw StoreError(6, "output_io_error", errMsg);
    }
    return v == 0.0 ? 0.0 : v;
}

int64_t parseStrictInt64(const std::string& tok, const char* errMsg) {
    if (tok.empty() || std::isspace(static_cast<unsigned char>(tok[0]))) {
        throw StoreError(6, "output_io_error", errMsg);
    }
    char* endPtr = nullptr;
    errno = 0;
    const long long v = std::strtoll(tok.c_str(), &endPtr, 10);
    if (errno == ERANGE || endPtr != tok.c_str() + tok.size()) {
        throw StoreError(6, "output_io_error", errMsg);
    }
    return static_cast<int64_t>(v);
}

std::string decodeLatin1ToUtf8(const std::string& latin1) {
    std::string out;
    out.reserve(latin1.size());
    for (unsigned char b : latin1) {
        appendUtf8Codepoint(out, static_cast<uint32_t>(b));
    }
    return out;
}

std::string decodeJavaPropertiesToken(const std::string& rawLatin1, size_t start, size_t end, bool isKey, size_t& outAfterKey) {
    std::string out;
    std::vector<uint16_t> utf16Units;
    auto flushCodeUnit = [&](uint32_t unit) {
        if (unit >= 0xD800 && unit <= 0xDBFF) {
            utf16Units.push_back(static_cast<uint16_t>(unit));
        } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
            if (!utf16Units.empty()) {
                const uint32_t hi = utf16Units.back();
                utf16Units.pop_back();
                const uint32_t cp = 0x10000u + (((hi - 0xD800u) << 10) | (unit - 0xDC00u));
                appendUtf8Codepoint(out, cp);
            } else {
                // Replacement or raw; Java Properties passes surrogate code unit if unpaired
                throw StoreError(6, "output_io_error", "Invalid surrogate escape in edits.properties");
            }
        } else {
            if (!utf16Units.empty()) {
                throw StoreError(6, "output_io_error", "Unpaired high surrogate in edits.properties");
            }
            appendUtf8Codepoint(out, unit);
        }
    };
    auto hexDigit = [](char c, uint32_t& val) -> bool {
        if (c >= '0' && c <= '9') { val = static_cast<uint32_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { val = static_cast<uint32_t>(10 + c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { val = static_cast<uint32_t>(10 + c - 'A'); return true; }
        return false;
    };

    size_t i = start;
    while (i < end) {
        const unsigned char b = static_cast<unsigned char>(rawLatin1[i]);
        if (isKey && (b == '=' || b == ':' || b == ' ' || b == '\t' || b == '\f')) {
            break;
        }
        if (b == '\\') {
            ++i;
            if (i >= end) {
                break;
            }
            const char esc = rawLatin1[i++];
            if (esc == '\n') {
                while (i < end && (rawLatin1[i] == ' ' || rawLatin1[i] == '\t' || rawLatin1[i] == '\f')) {
                    ++i;
                }
                continue;
            }
            if (esc == 'u') {
                if (i + 4 > end) {
                    throw StoreError(6, "output_io_error", "Truncated \\uXXXX escape in edits.properties");
                }
                uint32_t u = 0;
                for (int k = 0; k < 4; ++k) {
                    uint32_t d = 0;
                    if (!hexDigit(rawLatin1[i + static_cast<size_t>(k)], d)) {
                        throw StoreError(6, "output_io_error", "Malformed \\uXXXX escape in edits.properties");
                    }
                    u = (u << 4) | d;
                }
                i += 4;
                flushCodeUnit(u);
            } else {
                if (!utf16Units.empty()) {
                    throw StoreError(6, "output_io_error", "Unpaired high surrogate in edits.properties");
                }
                switch (esc) {
                    case 't': out.push_back('\t'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 'f': out.push_back('\f'); break;
                    default: out.push_back(esc); break;
                }
            }
        } else {
            if (!utf16Units.empty()) {
                throw StoreError(6, "output_io_error", "Unpaired high surrogate in edits.properties");
            }
            // ISO-8859-1 byte maps 1:1 to Unicode codepoint U+0000..U+00FF
            appendUtf8Codepoint(out, static_cast<uint32_t>(b));
            ++i;
        }
    }
    if (!utf16Units.empty()) {
        throw StoreError(6, "output_io_error", "Unpaired high surrogate in edits.properties");
    }
    outAfterKey = i;
    return out;
}

ParsedProperties parseJavaPropertiesLatin1(const std::string& bytes) {
    if (bytes.empty()) {
        throw StoreError(6, "output_io_error", "Empty edits.properties");
    }
    // Split physical lines (\r\n, \n, \r)
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= bytes.size()) {
        size_t nl = pos;
        while (nl < bytes.size() && bytes[nl] != '\n' && bytes[nl] != '\r') {
            ++nl;
        }
        lines.emplace_back(bytes.substr(pos, nl - pos));
        if (nl >= bytes.size()) break;
        if (bytes[nl] == '\r' && nl + 1 < bytes.size() && bytes[nl + 1] == '\n') {
            pos = nl + 2;
        } else {
            pos = nl + 1;
        }
    }

    auto hasTrailingContinuation = [](const std::string& line) {
        size_t backslashes = 0;
        size_t p = line.size();
        while (p > 0 && line[p - 1] == '\\') {
            ++backslashes;
            --p;
        }
        return (backslashes % 2) == 1;
    };

    ParsedProperties result;
    size_t idx = 0;
    while (idx < lines.size()) {
        const std::string& first = lines[idx];
        size_t leading = 0;
        while (leading < first.size() && (first[leading] == ' ' || first[leading] == '\t' || first[leading] == '\f')) {
            ++leading;
        }
        if (leading >= first.size() || first[leading] == '#' || first[leading] == '!') {
            ++idx;
            continue;
        }
        std::string logical = first.substr(leading);
        while (hasTrailingContinuation(logical) && idx + 1 < lines.size()) {
            logical.pop_back(); // strip continuation backslash
            ++idx;
            const std::string& nextLine = lines[idx];
            size_t nextLead = 0;
            while (nextLead < nextLine.size() &&
                   (nextLine[nextLead] == ' ' || nextLine[nextLead] == '\t' || nextLine[nextLead] == '\f')) {
                ++nextLead;
            }
            logical += nextLine.substr(nextLead);
        }
        if (hasTrailingContinuation(logical)) {
            logical.pop_back();
        }

        size_t afterKey = 0;
        std::string key;
        try {
            key = decodeJavaPropertiesToken(logical, 0, logical.size(), true, afterKey);
        } catch (const StoreError&) {
            // Isolate a corrupt \uXXXX escape in a record.<id>.<suffix> key rather than aborting the whole file.
            if (logical.rfind("record.", 0) == 0) {
                size_t rawEnd = 0;
                while (rawEnd < logical.size() && logical[rawEnd] != '=' && logical[rawEnd] != ':' &&
                       logical[rawEnd] != ' ' && logical[rawEnd] != '\t' && logical[rawEnd] != '\f') {
                    ++rawEnd;
                }
                const std::string rawKey = logical.substr(0, rawEnd);
                const size_t dot2 = rawKey.find('.', std::strlen("record."));
                if (dot2 != std::string::npos && dot2 > std::strlen("record.")) {
                    const std::string isoKey = rawKey.substr(0, dot2 + 1) + "__corrupt_key__";
                    result.malformedEntries[isoKey] = decodeLatin1ToUtf8(logical);
                    ++idx;
                    continue;
                }
            }
            throw;
        }
        if (key.empty() || key[0] == '{' || key[0] == '[') {
            throw StoreError(6, "output_io_error", "Malformed edit store property key");
        }
        size_t valStart = afterKey;
        while (valStart < logical.size() &&
               (logical[valStart] == ' ' || logical[valStart] == '\t' || logical[valStart] == '\f')) {
            ++valStart;
        }
        bool hasExplicitSep = false;
        if (valStart < logical.size() && (logical[valStart] == '=' || logical[valStart] == ':')) {
            hasExplicitSep = true;
            ++valStart;
            while (valStart < logical.size() &&
                   (logical[valStart] == ' ' || logical[valStart] == '\t' || logical[valStart] == '\f')) {
                ++valStart;
            }
        }
        if (!hasExplicitSep && valStart == afterKey && afterKey == logical.size()) {
            throw StoreError(6, "output_io_error", "Malformed edit store property without separator");
        }
        size_t dummyAfter = 0;
        try {
            const std::string val = decodeJavaPropertiesToken(logical, valStart, logical.size(), false, dummyAfter);
            if (result.malformedEntries.count(key) || !result.entries.emplace(key, val).second) {
                throw StoreError(6, "output_io_error", "Duplicate edit store property key: " + key);
            }
        } catch (const StoreError&) {
            if (key == "format.version") {
                throw;
            }
            if (result.entries.count(key) || !result.malformedEntries.emplace(key, decodeLatin1ToUtf8(logical.substr(valStart))).second) {
                throw StoreError(6, "output_io_error", "Duplicate edit store property key: " + key);
            }
        }
        ++idx;
    }
    return result;
}


} // namespace store
} // namespace sony2fuji
