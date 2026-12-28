#include "domain/store/diagnostics.h"

#include "domain/store/edit_store_sqlite.h"
#include "platform/file_lock.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <unordered_set>

namespace sony2fuji::diagnostics {
namespace {

bool isAsciiAlpha(unsigned char c) noexcept { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
bool isAsciiDigit(unsigned char c) noexcept { return c >= '0' && c <= '9'; }
bool isAsciiAlnum(unsigned char c) noexcept { return isAsciiAlpha(c) || isAsciiDigit(c); }
bool isUpperHexDigit(unsigned char c) noexcept { return isAsciiDigit(c) || (c >= 'A' && c <= 'F'); }
char toLowerAscii(unsigned char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c); }

bool iequalsAscii(const std::string& a, size_t pos, const char* lit, size_t litLen) noexcept {
    if (pos + litLen > a.size()) return false;
    for (size_t i = 0; i < litLen; ++i) {
        if (toLowerAscii(static_cast<unsigned char>(a[pos + i])) != toLowerAscii(static_cast<unsigned char>(lit[i]))) return false;
    }
    return true;
}

bool isWsOrControl(unsigned char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
bool isUriStopChar(unsigned char c) noexcept {
    return isWsOrControl(c) || c == '"' || c == '\'' || c == '<' || c == '>' || c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}';
}
bool isPathStopStrict(unsigned char c) noexcept {
    return isWsOrControl(c) || c == '\\' || c == '/' || c == '"' || c == '\'' || c == '<' || c == '>' || c == ':' || c == '*' || c == '?' || c == '|';
}
bool isPathLeafStop(unsigned char c) noexcept { return isPathStopStrict(c) || c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}'; }
bool isPathLeafStopNoSpace(unsigned char c) noexcept { return (c != ' ' && isPathLeafStop(c)) || c == ',' || c == ';'; }
bool isSlash(unsigned char c) noexcept { return c == '/' || c == '\\'; }

size_t scanPathTail(const std::string& s, size_t pos) noexcept {
    constexpr size_t kMaxSegBytes = 768;
    size_t cur = pos;
    while (cur < s.size() && isSlash(static_cast<unsigned char>(s[cur]))) {
        const size_t segStart = cur + 1;
        if (segStart >= s.size() || isSlash(static_cast<unsigned char>(s[segStart]))) break;
        size_t i = segStart, nextSlash = std::string::npos, lastSpace = std::string::npos;
        bool hitHardStop = false;
        int parenDepth = 0;
        while (i < s.size() && i - segStart <= kMaxSegBytes) {
            const unsigned char ch = static_cast<unsigned char>(s[i]);
            if (isSlash(ch)) {
                if (i > segStart && s[i - 1] == ' ') { hitHardStop = true; i = lastSpace; }
                else nextSlash = i;
                break;
            }
            if (ch == ' ') { lastSpace = i++; continue; }
            if (ch == '=' && lastSpace != std::string::npos && lastSpace + 1 < i) { hitHardStop = true; i = lastSpace; break; }
            if (ch == '(') ++parenDepth;
            else if (ch == ')') {
                if (parenDepth == 0) { hitHardStop = true; break; }
                --parenDepth;
            }
            if (ch < 0x20u || ch == '"' || ch == '\'' || ch == '<' || ch == '>' ||
                ch == ':' || ch == '*' || ch == '?' || ch == '|' || ch == ';') {
                if (ch == ':' && lastSpace != std::string::npos &&
                    ((i + 2 < s.size() && s[i + 1] == '/' && s[i + 2] == '/') ||
                     (i == lastSpace + 2 && isAsciiAlpha(static_cast<unsigned char>(s[lastSpace + 1])) &&
                      i + 1 < s.size() && isSlash(static_cast<unsigned char>(s[i + 1]))))) {
                    i = lastSpace;
                }
                hitHardStop = true;
                break;
            }
            ++i;
        }
        if (nextSlash != std::string::npos) {
            if (nextSlash > segStart && !isWsOrControl(static_cast<unsigned char>(s[segStart]))) { cur = nextSlash; continue; }
            return cur;
        }
        const size_t limit = hitHardStop ? i : std::min(s.size(), segStart + kMaxSegBytes);
        size_t extLeafEnd = std::string::npos;
        if (!isWsOrControl(static_cast<unsigned char>(s[segStart]))) {
            for (size_t j = segStart + 1; j < limit; ++j) {
                if (extLeafEnd != std::string::npos && isWsOrControl(static_cast<unsigned char>(s[j]))) break;
                if (s[j] == '.') {
                    size_t extStart = j + 1, extEnd = extStart;
                    while (extEnd < limit && extEnd - extStart < 10 && isAsciiAlnum(static_cast<unsigned char>(s[extEnd]))) ++extEnd;
                    if (extEnd > extStart &&
                        (extEnd == s.size() || (!isAsciiAlnum(static_cast<unsigned char>(s[extEnd])) && s[extEnd] != '_'))) {
                        extLeafEnd = extEnd;
                    }
                }
            }
        }
        if (extLeafEnd != std::string::npos) return extLeafEnd;
        size_t leafEnd = segStart;
        int leafParen = 0;
        while (leafEnd < limit) {
            const unsigned char ch = static_cast<unsigned char>(s[leafEnd]);
            if (ch == '(') { ++leafParen; ++leafEnd; continue; }
            if (ch == ')') {
                if (leafParen == 0) break;
                --leafParen; ++leafEnd; continue;
            }
            if (isPathLeafStopNoSpace(ch)) break;
            ++leafEnd;
        }
        while (leafEnd > segStart && s[leafEnd - 1] == ' ') --leafEnd;
        return leafEnd > segStart ? leafEnd : cur;
    }
    return cur;
}

const std::unordered_set<std::string>& mediaTextExtensions() {
    static const std::unordered_set<std::string> kExts = {
        "3fr", "arq", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "fff",
        "heic", "heif", "hif", "iiq", "jpeg", "jpg", "kdc", "mos", "mrw", "nef", "nrw",
        "orf", "pef", "png", "raf", "raw", "rw2", "rwl", "sr2", "srf", "srw",
        "tif", "tiff", "x3f", "cube", "dcp"
    };
    return kExts;
}

const std::unordered_set<std::string>& allowedPhotoExtensions() {
    static const std::unordered_set<std::string> kExts = {
        "3fr", "arq", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "fff",
        "heic", "heif", "hif", "iiq", "jpeg", "jpg", "kdc", "mos", "mrw", "nef", "nrw",
        "orf", "pef", "png", "raf", "raw", "rw2", "rwl", "sr2", "srf", "srw",
        "tif", "tiff", "x3f"
    };
    return kExts;
}

std::string replaceUris(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        if ((iequalsAscii(input, i, "file://", 7) || iequalsAscii(input, i, "content://", 10))) {
            const size_t schemeLen = iequalsAscii(input, i, "file://", 7) ? 7 : 10;
            size_t j = i + schemeLen;
            while (j < input.size() && !isUriStopChar(static_cast<unsigned char>(input[j]))) {
                ++j;
            }
            if (j > i + schemeLen) {
                out += "<uri>";
                i = j;
                continue;
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

std::string replacePrefix(const std::string& input, const std::string& rawPrefix, const std::string& token) {
    size_t b = 0;
    while (b < rawPrefix.size() && isSlash(static_cast<unsigned char>(rawPrefix[b]))) ++b;
    size_t e = rawPrefix.size();
    while (e > b && isSlash(static_cast<unsigned char>(rawPrefix[e - 1]))) --e;
    if (e - b <= 1) return input;
    const std::string trimmed = rawPrefix.substr(b, e - b);
    const bool hasLeadingSlash = !rawPrefix.empty() && isSlash(static_cast<unsigned char>(rawPrefix[0]));

    std::vector<std::string> parts;
    size_t cur = 0;
    while (cur < trimmed.size()) {
        while (cur < trimmed.size() && isSlash(static_cast<unsigned char>(trimmed[cur]))) ++cur;
        if (cur >= trimmed.size()) break;
        size_t next = cur;
        while (next < trimmed.size() && !isSlash(static_cast<unsigned char>(trimmed[next]))) ++next;
        parts.push_back(trimmed.substr(cur, next - cur));
        cur = next;
    }
    if (parts.empty()) return input;

    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        size_t p = i;
        bool matched = true;
        if (hasLeadingSlash) {
            if (p >= input.size() || !isSlash(static_cast<unsigned char>(input[p]))) {
                matched = false;
            } else {
                ++p;
            }
        }
        if (matched) {
            for (size_t idx = 0; idx < parts.size(); ++idx) {
                if (idx > 0) {
                    if (p >= input.size() || !isSlash(static_cast<unsigned char>(input[p]))) {
                        matched = false;
                        break;
                    }
                    ++p;
                }
                const std::string& seg = parts[idx];
                if (!iequalsAscii(input, p, seg.c_str(), seg.size())) {
                    matched = false;
                    break;
                }
                p += seg.size();
            }
        }
        if (matched) {
            if (p < input.size() && isSlash(static_cast<unsigned char>(input[p]))) {
                p = scanPathTail(input, p);
            } else if (p < input.size() && !isWsOrControl(static_cast<unsigned char>(input[p])) &&
                       !isPathLeafStop(static_cast<unsigned char>(input[p]))) {
                matched = false;
            }
        }
        if (matched) {
            out += token;
            i = p;
        } else {
            out.push_back(input[i]);
            ++i;
        }
    }
    return out;
}

std::string replaceWindowsPaths(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        if (i + 2 < input.size() && (i == 0 || !isAsciiAlnum(static_cast<unsigned char>(input[i - 1]))) &&
            isAsciiAlpha(static_cast<unsigned char>(input[i])) &&
            input[i + 1] == ':' && isSlash(static_cast<unsigned char>(input[i + 2]))) {
            const size_t endPos = scanPathTail(input, i + 2);
            if (endPos > i + 2) { out += "<path>"; i = endPos; continue; }
        }
        const bool validUncStart = (i == 0) ||
            (input[i - 1] != ':' && !isSlash(static_cast<unsigned char>(input[i - 1])) &&
             !isAsciiAlnum(static_cast<unsigned char>(input[i - 1])));
        if (validUncStart && i + 3 < input.size() &&
            isSlash(static_cast<unsigned char>(input[i])) && isSlash(static_cast<unsigned char>(input[i + 1])) &&
            (input[i + 2] == '?' || input[i + 2] == '.') && isSlash(static_cast<unsigned char>(input[i + 3]))) {
            size_t tailPos = i + 3;
            if (iequalsAscii(input, i + 4, "UNC", 3) && i + 7 < input.size() && isSlash(static_cast<unsigned char>(input[i + 7]))) {
                size_t j = i + 8;
                while (j < input.size() && !isPathStopStrict(static_cast<unsigned char>(input[j]))) ++j;
                tailPos = (j > i + 8 && j < input.size() && isSlash(static_cast<unsigned char>(input[j]))) ? j : input.size();
            } else if (i + 6 < input.size() && isAsciiAlpha(static_cast<unsigned char>(input[i + 4])) &&
                       input[i + 5] == ':' && isSlash(static_cast<unsigned char>(input[i + 6]))) {
                tailPos = i + 6;
            }
            if (tailPos < input.size()) {
                const size_t endPos = scanPathTail(input, tailPos);
                if (endPos > tailPos + 1) { out += "<path>"; i = endPos; continue; }
            }
        }
        if (validUncStart && i + 3 < input.size() &&
            ((input[i] == '\\' && input[i + 1] == '\\') || (input[i] == '/' && input[i + 1] == '/')) &&
            !isPathStopStrict(static_cast<unsigned char>(input[i + 2]))) {
            size_t j = i + 2;
            while (j < input.size() && !isPathStopStrict(static_cast<unsigned char>(input[j]))) ++j;
            if (j > i + 2 && j < input.size() && isSlash(static_cast<unsigned char>(input[j]))) {
                const size_t endPos = scanPathTail(input, j);
                if (endPos > j + 1) { out += "<path>"; i = endPos; continue; }
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

std::string replacePosixSensitivePaths(const std::string& input) {
    static constexpr const char* kPrefixes[] = {
        "/private/var", "/var/mobile", "/var/folders",
        "/data/user", "/data/data", "/Volumes",
        "/storage", "/sdcard", "/users", "/Users",
        "/home", "/tmp", "/mnt"
    };
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        bool matched = false;
        const bool boundary = (i == 0) ||
            (!isAsciiAlnum(static_cast<unsigned char>(input[i - 1])) && input[i - 1] != '.' &&
             !isSlash(static_cast<unsigned char>(input[i - 1])));
        if (boundary && input[i] == '/') {
            for (const char* pref : kPrefixes) {
                const size_t len = std::strlen(pref);
                bool ok = false;
                if (std::strcmp(pref, "/users") == 0 || std::strcmp(pref, "/Users") == 0) {
                    ok = iequalsAscii(input, i, "/users", 6);
                } else {
                    ok = (i + len <= input.size() && input.compare(i, len, pref) == 0);
                }
                if (ok && i + len < input.size() && isSlash(static_cast<unsigned char>(input[i + len]))) {
                    const size_t endPos = scanPathTail(input, i + len);
                    if (endPos > i + len) {
                        out += "<path>";
                        i = endPos;
                        matched = true;
                        break;
                    }
                }
            }
        }
        if (!matched) {
            out.push_back(input[i]);
            ++i;
        }
    }
    return out;
}

bool isMediaBareStartByte(const std::string& s, size_t idx) noexcept {
    const unsigned char c = static_cast<unsigned char>(s[idx]);
    return isAsciiAlnum(c) || c == '_' || c >= 0x80u;
}

bool isMediaBareBoundaryBefore(const std::string& s, size_t idx) noexcept {
    if (idx == 0) return true;
    const unsigned char prev = static_cast<unsigned char>(s[idx - 1]);
    return !(isAsciiAlnum(prev) || prev == '_' || prev == '<' || prev == '>');
}

std::string replaceBareMediaFilenames(const std::string& input) {
    const auto& exts = mediaTextExtensions();
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        if (isMediaBareStartByte(input, i) && isMediaBareBoundaryBefore(input, i)) {
            size_t j = i;
            size_t lastDot = std::string::npos;
            while (j < input.size() && !isPathLeafStop(static_cast<unsigned char>(input[j]))) {
                if (input[j] == '.') lastDot = j;
                ++j;
            }
            if (lastDot != std::string::npos && lastDot > i && lastDot + 1 < j) {
                const std::string rawExt = input.substr(lastDot + 1, j - (lastDot + 1));
                const std::string lowerExt = store::asciiLower(rawExt);
                if (exts.count(lowerExt) > 0) {
                    out += "<file>.";
                    out += rawExt;
                    i = j;
                    continue;
                }
            }
            out.push_back(input[i]);
            ++i;
            continue;
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

std::string truncateUtf8CodePoints(const std::string& text, size_t maxCodePoints) {
    size_t count = 0;
    size_t i = 0;
    while (i < text.size()) {
        if (count == maxCodePoints) {
            return text.substr(0, i) + " [truncated]";
        }
        const unsigned char b = static_cast<unsigned char>(text[i]);
        size_t adv = 1;
        if ((b & 0x80u) == 0) adv = 1;
        else if ((b & 0xE0u) == 0xC0u) adv = 2;
        else if ((b & 0xF0u) == 0xE0u) adv = 3;
        else if ((b & 0xF8u) == 0xF0u) adv = 4;
        i = std::min(text.size(), i + adv);
        ++count;
    }
    return text;
}

std::string trimWhitespace(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && isWsOrControl(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && isWsOrControl(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string currentIso8601Utc() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    const std::time_t secs = static_cast<std::time_t>(ms / 1000);
    const int remMs = static_cast<int>(ms % 1000);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &secs);
#else
    gmtime_r(&secs, &utc);
#endif
    char buf[40]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                  utc.tm_hour, utc.tm_min, utc.tm_sec, remMs < 0 ? 0 : remMs);
    return std::string(buf);
}

std::string sanitizeErrorDomain(const std::string& domain) {
    if (domain.empty() || domain.size() > 120) return "unknown";
    for (unsigned char c : domain) {
        if (!(isAsciiAlnum(c) || c == '.' || c == '-' || c == '_')) return "unknown";
    }
    return domain;
}

}

Json DiagnosticEnvironment::toJson() const {
    return {
        {"platform", platform},
        {"appVersion", appVersion},
        {"build", build},
        {"osVersion", osVersion},
        {"deviceModel", deviceModel},
    };
}

DiagnosticEnvironment DiagnosticEnvironment::fromJson(const Json& j) {
    DiagnosticEnvironment e;
    if (!j.is_object()) return e;
    e.platform = j.value("platform", std::string("unknown"));
    e.appVersion = j.value("appVersion", std::string("unknown"));
    e.build = j.value("build", std::string("unknown"));
    e.osVersion = j.value("osVersion", std::string("unknown"));
    e.deviceModel = j.value("deviceModel", std::string("unknown"));
    return e;
}

Json DiagnosticBreadcrumb::toJson() const {
    return {
        {"timestamp", timestamp},
        {"seq", seq},
        {"level", level},
        {"category", category},
        {"stage", stage},
        {"message", message},
        {"context", context},
    };
}

DiagnosticBreadcrumb DiagnosticBreadcrumb::fromJson(const Json& j) {
    DiagnosticBreadcrumb b;
    b.timestamp = j.value("timestamp", std::string(""));
    b.seq = j.value("seq", 0);
    b.level = j.value("level", std::string("info"));
    b.category = j.value("category", std::string(""));
    b.stage = j.value("stage", std::string(""));
    b.message = j.value("message", std::string(""));
    if (j.contains("context") && j.at("context").is_object()) {
        for (const auto& [k, v] : j.at("context").items()) {
            if (v.is_string()) b.context[k] = v.get<std::string>();
        }
    }
    return b;
}

Json DiagnosticErrorEvent::toJson() const {
    Json ev = {
        {"timestamp", timestamp},
        {"environment", environment.toJson()},
        {"operation", operation},
        {"stage", stage},
        {"outcome", outcome},
        {"context", DiagnosticRedactor::redactedContext(context)},
    };
    if (attemptId.has_value()) ev["attemptID"] = *attemptId;
    if (hasError) {
        Json uArr = Json::array();
        for (const auto& u : underlying) {
            uArr.push_back({{"domain", u.domain}, {"code", u.code}});
        }
        Json errObj = {
            {"domain", error.domain},
            {"code", error.code},
            {"underlying", std::move(uArr)},
        };
        if (nativeStatus.has_value()) {
            Json nat = {{"status", *nativeStatus}};
            if (nativeReason.has_value()) nat["reason"] = *nativeReason;
            if (nativeField.has_value()) nat["field"] = *nativeField;
            errObj["native"] = std::move(nat);
        }
        ev["error"] = std::move(errObj);
    }
    return ev;
}

std::string generateReportId(int64_t epochSeconds) {
    const std::time_t t = epochSeconds >= 0
        ? static_cast<std::time_t>(epochSeconds)
        : std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    const std::string uuid = platform::generateUuidV4Lowercase();
    std::string hex8;
    for (char c : uuid) {
        if (c == '-') continue;
        hex8.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        if (hex8.size() == 8) break;
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "RL-%04d%02d%02d-%s",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, hex8.c_str());
    return std::string(buf);
}

bool isValidReportId(const std::string& value) noexcept {
    if (value.size() != 20) return false;
    if (value[0] != 'R' || value[1] != 'L' || value[2] != '-' || value[11] != '-') return false;
    for (size_t i = 3; i < 11; ++i) {
        if (!isAsciiDigit(static_cast<unsigned char>(value[i]))) return false;
    }
    for (size_t i = 12; i < 20; ++i) {
        if (!isUpperHexDigit(static_cast<unsigned char>(value[i]))) return false;
    }
    return true;
}

std::string DiagnosticRedactor::cleanText(
    const std::string& input,
    size_t maxLength,
    const std::vector<std::pair<std::string, std::string>>& extraPaths) {
    if (input.empty()) return "";
    std::string text = replaceUris(input);

    std::vector<std::pair<std::string, std::string>> replacements = extraPaths;
    std::sort(replacements.begin(), replacements.end(),
              [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    for (const auto& [prefix, token] : replacements) {
        text = replacePrefix(text, prefix, token);
    }

    text = replaceWindowsPaths(text);
    text = replacePosixSensitivePaths(text);
    text = replaceBareMediaFilenames(text);
    return truncateUtf8CodePoints(text, maxLength);
}

std::optional<std::string> DiagnosticRedactor::cleanUserNote(
    const std::optional<std::string>& note,
    const std::vector<std::pair<std::string, std::string>>& extraPaths) {
    if (!note.has_value()) return std::nullopt;
    const std::string trimmed = trimWhitespace(*note);
    if (trimmed.empty()) return std::nullopt;
    return cleanText(trimmed, 200, extraPaths);
}

std::string DiagnosticRedactor::cleanIdentifier(const std::string& value, const std::string& fallback) {
    const std::string trimmed = trimWhitespace(value);
    if (trimmed.empty()) return fallback;
    std::string out;
    size_t count = 0;
    size_t i = 0;
    while (i < trimmed.size() && count < 64) {
        const unsigned char b = static_cast<unsigned char>(trimmed[i]);
        if (b < 0x80u) {
            const bool ok = isAsciiAlnum(b) || b == '.' || b == '_' || b == '-';
            out.push_back(ok ? static_cast<char>(b) : '_');
            ++i;
            ++count;
        } else {
            size_t adv = 1;
            if ((b & 0xE0u) == 0xC0u) adv = 2;
            else if ((b & 0xF0u) == 0xE0u) adv = 3;
            else if ((b & 0xF8u) == 0xF0u) adv = 4;
            i = std::min(trimmed.size(), i + adv);
            out.push_back('_');
            ++count;
        }
    }
    return out.empty() ? fallback : out;
}

std::string DiagnosticRedactor::allowedExtension(const std::string& suffix) {
    const std::string lower = store::asciiLower(suffix);
    return allowedPhotoExtensions().count(lower) > 0 ? lower : "unknown";
}

std::map<std::string, std::string> DiagnosticRedactor::redactedContext(
    const std::map<std::string, std::string>& values) {
    auto ctx = values;
    auto extIt = ctx.find("extension");
    if (extIt != ctx.end()) {
        const std::string allowed = allowedExtension(extIt->second);
        extIt->second = allowed;
        if (allowed == "unknown") {
            ctx.erase("declaredType");
        }
    }
    for (const char* k : {"declaredType", "providerType", "detectedType"}) {
        auto it = ctx.find(k);
        if (it != ctx.end() && it->second.rfind("dyn.", 0) == 0) {
            ctx.erase(it);
        }
    }
    return ctx;
}

std::map<std::string, std::string> DiagnosticRedactor::cleanContext(
    const std::map<std::string, std::string>& raw,
    const std::vector<std::pair<std::string, std::string>>& extraPaths) {
    const auto base = redactedContext(raw);
    std::map<std::string, std::string> out;
    size_t n = 0;
    for (const auto& [k, v] : base) {
        if (n >= 24) break;
        out[cleanIdentifier(k, "key")] = cleanText(v, 256, extraPaths);
        ++n;
    }
    return out;
}

DiagnosticSessionStore::DiagnosticSessionStore(
    DiagnosticEnvironment env,
    size_t maxBreadcrumbs,
    size_t maxBreadcrumbBytes,
    size_t errorCapacity)
    : env_(std::move(env)),
      maxBreadcrumbs_(maxBreadcrumbs),
      maxBreadcrumbBytes_(maxBreadcrumbBytes),
      errorCapacity_(std::max<size_t>(2, errorCapacity)) {}

void DiagnosticSessionStore::setSessionMeta(std::string sessionId, std::string startedAtIso, bool recordingActive) {
    sessionId_ = std::move(sessionId);
    sessionStartedAt_ = std::move(startedAtIso);
    recordingActive_ = recordingActive;
}

void DiagnosticSessionStore::addBreadcrumb(
    const std::string& level,
    const std::string& category,
    const std::string& stage,
    const std::string& message,
    const std::map<std::string, std::string>& context,
    const std::string& timestampIso) {
    DiagnosticBreadcrumb b;
    b.timestamp = timestampIso.empty() ? currentIso8601Utc() : timestampIso;
    b.seq = nextSeq_++;
    b.level = (level == "warn" || level == "error") ? level : "info";
    b.category = DiagnosticRedactor::cleanIdentifier(category, "general");
    b.stage = DiagnosticRedactor::cleanIdentifier(stage, "step");
    b.message = DiagnosticRedactor::cleanText(message, 512, extraPaths_);
    b.context = DiagnosticRedactor::cleanContext(context, extraPaths_);
    breadcrumbs_.push_back(std::move(b));
    trimBreadcrumbsLocked();
}

void DiagnosticSessionStore::recordError(
    const std::string& operation,
    const std::string& stage,
    const std::string& domain,
    int64_t code,
    const std::map<std::string, std::string>& context,
    std::optional<int> nativeStatus,
    std::optional<int> nativeReason,
    std::optional<int> nativeField,
    const std::vector<DiagnosticErrorCode>& underlying,
    const std::string& timestampIso) {
    DiagnosticErrorEvent ev;
    ev.timestamp = timestampIso.empty() ? currentIso8601Utc() : timestampIso;
    ev.environment = env_;
    ev.operation = DiagnosticRedactor::cleanIdentifier(operation, "unknown");
    ev.stage = DiagnosticRedactor::cleanIdentifier(stage, "step");
    ev.outcome = "failed";
    ev.context = DiagnosticRedactor::cleanContext(context, extraPaths_);
    ev.hasError = true;
    ev.error = DiagnosticErrorCode{sanitizeErrorDomain(domain), code};
    ev.nativeStatus = nativeStatus;
    ev.nativeReason = nativeReason;
    ev.nativeField = nativeField;
    for (size_t i = 0; i < underlying.size() && i < 4; ++i) {
        ev.underlying.push_back(DiagnosticErrorCode{
            sanitizeErrorDomain(underlying[i].domain), underlying[i].code});
    }
    errors_.push_back(std::move(ev));
    if (errors_.size() > errorCapacity_) {
        errors_.erase(errors_.begin(), errors_.begin() + (errors_.size() - errorCapacity_));
    }
}

void DiagnosticSessionStore::clear() {
    breadcrumbs_.clear();
    errors_.clear();
    nextSeq_ = 1;
    droppedBreadcrumbs_ = 0;
}

size_t DiagnosticSessionStore::errorCount() const noexcept {
    size_t count = 0;
    for (const auto& e : errors_) {
        if (e.hasError) ++count;
    }
    return count;
}

void DiagnosticSessionStore::trimBreadcrumbsLocked() {
    int dropped = 0;
    const size_t preservedHead =
        (maxBreadcrumbs_ > kPreservedHeadCount) ? kPreservedHeadCount : 0;

    if (breadcrumbs_.size() > maxBreadcrumbs_) {
        const size_t overflow = breadcrumbs_.size() - maxBreadcrumbs_;
        const size_t removeStart = std::min(preservedHead, breadcrumbs_.size());
        const size_t removable = breadcrumbs_.size() - removeStart;
        const size_t actualRemove = std::min(overflow, removable);
        if (actualRemove > 0) {
            breadcrumbs_.erase(
                breadcrumbs_.begin() + static_cast<std::ptrdiff_t>(removeStart),
                breadcrumbs_.begin() + static_cast<std::ptrdiff_t>(removeStart + actualRemove));
            dropped += static_cast<int>(actualRemove);
        }
    }
    while (breadcrumbs_.size() > preservedHead) {
        const std::string encoded = encodeBreadcrumbsJsonl();
        if (encoded.size() <= maxBreadcrumbBytes_) break;
        breadcrumbs_.erase(breadcrumbs_.begin() + static_cast<std::ptrdiff_t>(preservedHead));
        ++dropped;
    }
    while (!breadcrumbs_.empty()) {
        const std::string encoded = encodeBreadcrumbsJsonl();
        if (encoded.size() <= maxBreadcrumbBytes_) break;
        breadcrumbs_.erase(breadcrumbs_.begin());
        ++dropped;
    }
    droppedBreadcrumbs_ += dropped;
}

std::string DiagnosticSessionStore::encodeBreadcrumbsJsonl() const {
    if (breadcrumbs_.empty()) return "";
    std::string out;
    for (const auto& b : breadcrumbs_) {
        out += store::dumpCompactJson(b.toJson());
        out.push_back('\n');
    }
    return out;
}

DiagnosticReportBundle DiagnosticSessionStore::buildBundle(
    const std::optional<std::string>& userNote,
    const std::string& reportIdOverride,
    const std::string& createdAtIso) const {
    const size_t errCount = errorCount();
    if (breadcrumbs_.empty() && errCount == 0) {
        throw DiagnosticError(DiagnosticErrorKind::EmptyDiagnostics, "No diagnostics to export");
    }

    const std::string reportId = isValidReportId(reportIdOverride)
        ? reportIdOverride
        : generateReportId();
    const std::string createdAt = createdAtIso.empty() ? currentIso8601Utc() : createdAtIso;
    const auto cleanedNote = DiagnosticRedactor::cleanUserNote(userNote, extraPaths_);

    Json manifest = {
        {"schemaVersion", 1},
        {"reportID", reportId},
        {"createdAt", createdAt},
        {"environment", env_.toJson()},
        {"recordingActive", recordingActive_},
        {"breadcrumbCount", breadcrumbs_.size()},
        {"droppedBreadcrumbs", droppedBreadcrumbs_},
        {"recentErrorCount", errCount},
    };
    if (!sessionId_.empty()) manifest["sessionID"] = sessionId_;
    if (!sessionStartedAt_.empty()) manifest["sessionStartedAt"] = sessionStartedAt_;
    if (cleanedNote.has_value()) manifest["userNote"] = *cleanedNote;

    Json eventsArr = Json::array();
    for (const auto& ev : errors_) eventsArr.push_back(ev.toJson());
    Json recentErrors = {
        {"schemaVersion", 1},
        {"events", std::move(eventsArr)},
    };

    const std::string readme =
        "RawLab Diagnostic Package (" + reportId + ")\n"
        "========================================\n"
        "Contents:\n"
        "- manifest.json: App/OS/device environment summary and report metadata.\n"
        "- breadcrumbs.jsonl: Redacted step-by-step runtime events recorded while diagnostic logging was enabled.\n"
        "- recent-errors.json: Bounded recent error codes and stages.\n\n"
        "Privacy Notice:\n"
        "Photo pixels, thumbnails, original file names, personal folder paths, EXIF GPS/serials, and AI prompts/keys are excluded.\n";

    DiagnosticReportBundle bundle;
    bundle.reportId = reportId;
    bundle.manifest = manifest;
    bundle.manifestJson = manifest.dump(2);
    bundle.breadcrumbsJsonl = encodeBreadcrumbsJsonl();
    bundle.recentErrorsJson = recentErrors.dump(2);
    bundle.readmeText = readme;
    return bundle;
}

bool isValidSlsEndpoint(const std::string& url, bool allowLoopback) noexcept {
    if (url.find('?') != std::string::npos || url.find('#') != std::string::npos) return false;
    auto schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return false;
    const std::string scheme = store::asciiLower(url.substr(0, schemeEnd));
    const size_t authStart = schemeEnd + 3;
    size_t pathStart = url.find('/', authStart);
    if (pathStart == std::string::npos) return false;
    const std::string authority = url.substr(authStart, pathStart - authStart);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;

    std::string host = authority;
    std::string portStr;
    auto colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        host = authority.substr(0, colon);
        portStr = authority.substr(colon + 1);
        if (portStr.empty()) return false;
        for (unsigned char c : portStr) {
            if (!isAsciiDigit(c)) return false;
        }
    }
    const std::string lowerHost = store::asciiLower(host);
    if (lowerHost.empty()) return false;

    const std::string path = url.substr(pathStart);
    std::vector<std::string> parts;
    size_t p = 0;
    while (p < path.size()) {
        while (p < path.size() && path[p] == '/') ++p;
        if (p >= path.size()) break;
        size_t next = path.find('/', p);
        if (next == std::string::npos) next = path.size();
        parts.push_back(path.substr(p, next - p));
        p = next;
    }
    if (parts.size() != 3 || parts[0] != "logstores" || parts[2] != "track") return false;
    const std::string& storeName = parts[1];
    if (storeName.size() < 2 || storeName.size() > 63) return false;
    if (!(isAsciiDigit(static_cast<unsigned char>(storeName[0])) ||
          (storeName[0] >= 'a' && storeName[0] <= 'z'))) {
        return false;
    }
    for (size_t i = 1; i < storeName.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(storeName[i]);
        if (!((c >= 'a' && c <= 'z') || isAsciiDigit(c) || c == '_' || c == '-')) return false;
    }

    if (allowLoopback && scheme == "http" && (lowerHost == "127.0.0.1" || lowerHost == "localhost")) {
        return true;
    }
    if (scheme != "https") return false;
    if (!portStr.empty() && portStr != "443") return false;
    static constexpr const char* kSuffix = ".log.aliyuncs.com";
    const size_t suffixLen = std::strlen(kSuffix);
    if (lowerHost.size() <= suffixLen) return false;
    return lowerHost.compare(lowerHost.size() - suffixLen, suffixLen, kSuffix) == 0;
}

std::string validateSlsEndpoint(const std::string& url, bool allowLoopback) {
    if (!isValidSlsEndpoint(url, allowLoopback)) {
        throw DiagnosticError(DiagnosticErrorKind::InvalidEndpoint, "Invalid SLS diagnostic endpoint");
    }
    return url;
}

Json buildSlsPayload(const DiagnosticReportBundle& bundle) {
    std::vector<std::string> chunks;
    if (!bundle.breadcrumbsJsonl.empty()) {
        std::vector<std::string> currentLines;
        size_t currentBytes = 0;
        size_t pos = 0;
        while (pos <= bundle.breadcrumbsJsonl.size()) {
            size_t nl = bundle.breadcrumbsJsonl.find('\n', pos);
            const std::string line = (nl == std::string::npos)
                ? bundle.breadcrumbsJsonl.substr(pos)
                : bundle.breadcrumbsJsonl.substr(pos, nl - pos);
            const size_t lineBytes = line.size() + 1;
            if (!currentLines.empty() && currentBytes + lineBytes > kSlsMaxChunkBytes) {
                std::string joined;
                for (size_t i = 0; i < currentLines.size(); ++i) {
                    if (i > 0) joined.push_back('\n');
                    joined += currentLines[i];
                }
                chunks.push_back(std::move(joined));
                currentLines.clear();
                currentBytes = 0;
                if (chunks.size() >= kSlsMaxChunks) break;
            }
            if (lineBytes <= kSlsMaxChunkBytes) {
                currentLines.push_back(line);
                currentBytes += lineBytes;
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        if (!currentLines.empty() && chunks.size() < kSlsMaxChunks) {
            std::string joined;
            for (size_t i = 0; i < currentLines.size(); ++i) {
                if (i > 0) joined.push_back('\n');
                joined += currentLines[i];
            }
            if (!joined.empty()) chunks.push_back(std::move(joined));
        }
    }
    if (chunks.empty()) chunks.push_back("");

    const DiagnosticEnvironment env = DiagnosticEnvironment::fromJson(
        bundle.manifest.value("environment", Json::object()));
    const int schemaVer = bundle.manifest.value("schemaVersion", 1);
    const std::string userNote = bundle.manifest.value("userNote", std::string(""));

    Json logs = Json::array();
    for (size_t i = 0; i < chunks.size(); ++i) {
        Json item = {
            {"report_id", bundle.reportId},
            {"schema_version", std::to_string(schemaVer)},
            {"platform", env.platform},
            {"app_version", env.appVersion},
            {"build", env.build},
            {"os_version", env.osVersion},
            {"device_model", env.deviceModel},
            {"chunk_index", std::to_string(i)},
            {"chunk_count", std::to_string(chunks.size())},
            {"breadcrumbs_jsonl", chunks[i]},
        };
        if (i == 0) {
            item["manifest_json"] = bundle.manifestJson;
            item["recent_errors_json"] = bundle.recentErrorsJson;
            if (!userNote.empty()) {
                item["user_note"] = userNote;
            }
        }
        logs.push_back(std::move(item));
    }

    Json envelope = {
        {"__topic__", "rawlab-diagnostic-v1"},
        {"__source__", env.platform},
        {"__tags__", {
            {"platform", env.platform},
            {"app_version", env.appVersion},
        }},
        {"__logs__", std::move(logs)},
    };

    const std::string body = store::dumpCompactJson(envelope);
    if (body.size() > kSlsMaxTotalBodyBytes) {
        throw DiagnosticError(DiagnosticErrorKind::PayloadTooLarge, "SLS diagnostic payload exceeds 950,000 bytes");
    }
    return envelope;
}

}
