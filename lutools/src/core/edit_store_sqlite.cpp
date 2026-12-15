#include "core/edit_store_sqlite.h"

#include "core/adjustment_field_spec.generated.h"
#include "core/sha256.h"
#include "sqlite3.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace sony2fuji {
namespace store {

using platform::MacFileIdentity;
using platform::ScopedFileLock;
using platform::StoreError;
using platform::WindowsFileIdentity;

namespace {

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

struct ParsedProperties {
    std::map<std::string, std::string> entries;
    std::map<std::string, std::string> malformedEntries;
};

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

// ---------------------------------------------------------------------------
// SQLite RAII & Helpers
// ---------------------------------------------------------------------------

struct SqliteCorruptError : public StoreError {
    explicit SqliteCorruptError(const std::string& msg)
        : StoreError(6, "output_io_error", msg) {}
};

bool isSqliteCorruptRc(int rc) {
    const int base = rc & 0xFF;
    return base == SQLITE_CORRUPT || base == SQLITE_NOTADB;
}

void throwSqliteError(int rc, const std::string& msg) {
    if (isSqliteCorruptRc(rc)) {
        throw SqliteCorruptError(msg);
    }
    throw StoreError(6, "output_io_error", msg);
}

class SqliteStmt {
public:
    SqliteStmt(sqlite3* db, const char* sql) {
        const int rc = sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr);
        if (rc != SQLITE_OK) {
            const char* msg = sqlite3_errmsg(db);
            throwSqliteError(rc, std::string("SQLite prepare failed: ") + (msg ? msg : "unknown"));
        }
    }
    ~SqliteStmt() {
        if (stmt_) {
            sqlite3_finalize(stmt_);
            stmt_ = nullptr;
        }
    }
    SqliteStmt(const SqliteStmt&) = delete;
    SqliteStmt& operator=(const SqliteStmt&) = delete;

    sqlite3_stmt* get() const noexcept { return stmt_; }

    void reset() {
        sqlite3_reset(stmt_);
        sqlite3_clear_bindings(stmt_);
    }

    void bindText(int idx, const std::string& val) {
        if (sqlite3_bind_text(stmt_, idx, val.data(), static_cast<int>(val.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
            throw StoreError(6, "output_io_error", "SQLite bind text failed");
        }
    }
    void bindNull(int idx) {
        if (sqlite3_bind_null(stmt_, idx) != SQLITE_OK) {
            throw StoreError(6, "output_io_error", "SQLite bind null failed");
        }
    }
    void bindInt64(int idx, int64_t val) {
        if (sqlite3_bind_int64(stmt_, idx, val) != SQLITE_OK) {
            throw StoreError(6, "output_io_error", "SQLite bind int64 failed");
        }
    }
    void bindInt(int idx, int val) {
        if (sqlite3_bind_int(stmt_, idx, val) != SQLITE_OK) {
            throw StoreError(6, "output_io_error", "SQLite bind int failed");
        }
    }
    bool stepRow(sqlite3* db) {
        const int rc = sqlite3_step(stmt_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        const char* msg = sqlite3_errmsg(db);
        throwSqliteError(rc, std::string("SQLite step failed: ") + (msg ? msg : "unknown"));
        return false;
    }
    void stepDone(sqlite3* db) {
        const int rc = sqlite3_step(stmt_);
        if (rc != SQLITE_DONE) {
            const char* msg = sqlite3_errmsg(db);
            throwSqliteError(rc, std::string("SQLite execute failed: ") + (msg ? msg : "unknown"));
        }
    }
    std::string colText(int col) const {
        const unsigned char* p = sqlite3_column_text(stmt_, col);
        const int bytes = sqlite3_column_bytes(stmt_, col);
        if (!p || bytes <= 0) return "";
        return std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(bytes));
    }
    bool colIsNull(int col) const {
        return sqlite3_column_type(stmt_, col) == SQLITE_NULL;
    }
    int64_t colInt64(int col) const {
        return sqlite3_column_int64(stmt_, col);
    }
    int colInt(int col) const {
        return sqlite3_column_int(stmt_, col);
    }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

void execSql(sqlite3* db, const char* sql) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        const std::string msg = err ? std::string(err) : std::string("SQLite error ") + std::to_string(rc);
        if (err) sqlite3_free(err);
        throwSqliteError(rc, msg);
    }
}

class SqliteTx {
public:
    explicit SqliteTx(sqlite3* db) : db_(db) {
        execSql(db_, "BEGIN IMMEDIATE;");
        active_ = true;
    }
    ~SqliteTx() {
        if (active_ && db_) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            active_ = false;
        }
    }
    SqliteTx(const SqliteTx&) = delete;
    SqliteTx& operator=(const SqliteTx&) = delete;

    void commit() {
        if (active_) {
            execSql(db_, "COMMIT;");
            active_ = false;
        }
    }

private:
    sqlite3* db_ = nullptr;
    bool active_ = false;
};

std::string getMetaValue(sqlite3* db, const char* key, const std::string& fallback = "") {
    SqliteStmt stmt(db, "SELECT value FROM store_meta WHERE key = ?1;");
    stmt.bindText(1, key);
    if (stmt.stepRow(db)) {
        return stmt.colText(0);
    }
    return fallback;
}

void setMetaValue(sqlite3* db, const char* key, const std::string& value) {
    SqliteStmt stmt(db,
        "INSERT INTO store_meta(key, value) VALUES(?1, ?2) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;");
    stmt.bindText(1, key);
    stmt.bindText(2, value);
    stmt.stepDone(db);
}

std::string utcTimestampCompact() {
    const std::time_t now = std::time(nullptr);
    std::tm tmUtc{};
#if defined(_WIN32)
    gmtime_s(&tmUtc, &now);
#else
    gmtime_r(&now, &tmUtc);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
                  tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
                  tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    return std::string(buf);
}

bool isSymlinkCheck(const std::filesystem::path& p) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    return !ec && std::filesystem::is_symlink(st);
}

void writeBackupBytesOnce(const std::string& rawBytes, const std::filesystem::path& backupFile) {
    std::error_code ec;
    if (std::filesystem::exists(backupFile, ec) || isSymlinkCheck(backupFile)) {
        return;
    }
    platform::atomicWriteBytes(backupFile, rawBytes);
}

bool hasSqliteHeader100(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    char hdr[100]{};
    in.read(hdr, sizeof(hdr));
    if (in.gcount() < 100) return false;
    static constexpr char kMagic[16] = {'S','Q','L','i','t','e',' ','f','o','r','m','a','t',' ','3','\0'};
    return std::memcmp(hdr, kMagic, 16) == 0;
}

std::string readFileStatSignature(const std::filesystem::path& p, uint64_t& outSize) {
    outSize = 0;
#if !defined(_WIN32)
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) {
        return "";
    }
    outSize = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
    const int64_t mSec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
    const int64_t mNsec = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
    const int64_t cSec = static_cast<int64_t>(st.st_ctimespec.tv_sec);
    const int64_t cNsec = static_cast<int64_t>(st.st_ctimespec.tv_nsec);
#else
    const int64_t mSec = static_cast<int64_t>(st.st_mtim.tv_sec);
    const int64_t mNsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
    const int64_t cSec = static_cast<int64_t>(st.st_ctim.tv_sec);
    const int64_t cNsec = static_cast<int64_t>(st.st_ctim.tv_nsec);
#endif
    return std::to_string(outSize) + ":" +
           std::to_string(static_cast<uint64_t>(st.st_ino)) + ":" +
           std::to_string(mSec) + "." + std::to_string(mNsec) + ":" +
           std::to_string(cSec) + "." + std::to_string(cNsec);
#else
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec) return "";
    const auto mtime = std::filesystem::last_write_time(p, ec);
    if (ec) return "";
    outSize = static_cast<uint64_t>(sz);
    return std::to_string(outSize) + ":" +
           std::to_string(static_cast<int64_t>(mtime.time_since_epoch().count()));
#endif
}

constexpr uint64_t kAlwaysHashBridgeThresholdBytes = 64u * 1024u;
constexpr int kJsonBridgeMirrorMaxRecords = 128;

// ---------------------------------------------------------------------------
// Canonicalization helpers for 4 legacy edit formats
// ---------------------------------------------------------------------------

double normalizeScalarZero(double v) {
    return v == 0.0 ? 0.0 : v;
}

std::string canonicalExposureMode(const Json& val, const std::string& fallback = "scene") {
    if (val.is_string()) {
        const std::string s = val.get<std::string>();
        if (s == "匹配内嵌预览" || s == "preview") return "preview";
        if (s == "标准显影" || s == "scene") return "scene";
        if (s == "传感器基准" || s == "sensor") return "sensor";
    } else if (val.is_number_integer()) {
        const int64_t iv = val.get<int64_t>();
        if (iv == 0) return "scene";
        if (iv == 1) return "preview";
        if (iv == 2) return "sensor";
    }
    return fallback;
}

std::string canonicalWbMode(const Json& val, const std::string& fallback = "camera") {
    if (val.is_string()) {
        const std::string s = val.get<std::string>();
        if (s == "拍摄时设置" || s == "camera") return "camera";
        if (s == "自定义" || s == "custom") return "custom";
        if (s == "auto") return "auto";
        if (s == "temperature") return "temperature";
        if (s == "relative") return "relative";
        if (s == "none") return "none";
    } else if (val.is_boolean()) {
        return val.get<bool>() ? "camera" : "custom";
    }
    return fallback;
}

std::optional<int64_t> parseUpdatedAtMs(const Json& stateObj) {
    if (!stateObj.is_object() || !stateObj.contains("updatedAt")) return std::nullopt;
    const Json& u = stateObj.at("updatedAt");
    if (!isFiniteNumberJson(u)) return std::nullopt;
    const double d = u.get<double>();
    // CFAbsoluteTime (seconds since 2001-01-01) is typically < 1e10; Unix ms is > 1e12.
    if (std::abs(d) < 1e11) {
        return static_cast<int64_t>(std::llround((d + 978307200.0) * 1000.0));
    }
    return static_cast<int64_t>(std::llround(d));
}

bool isSupportedMacOrIosSettings(const Json& settings) {
    if (!settings.is_object()) return false;
    if (settings.contains("settingsVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("settingsVersion"), sv) || (sv != 1 && sv != 2)) {
            return false;
        }
    }
    if (settings.contains("processing")) {
        const Json& proc = settings.at("processing");
        if (!proc.is_object()) return false;
        if (proc.contains("family") && (!proc.at("family").is_string() || proc.at("family").get<std::string>() != "rawlab")) {
            return false;
        }
        int64_t pv = 0;
        if (!proc.contains("version") || !isStrictIntJson(proc.at("version"), pv) || pv < 1 || pv > 4) {
            return false;
        }
    }
    // rawDetail 只在关闭时写成 false，必须是布尔值（与 Swift 解码一致，非布尔视为不可读）。
    // 非 v4 的 false 由规范化按开启读取（见 canonicalizeAppleState），记录仍可用。
    if (settings.contains("rawDetail") && !settings.at("rawDetail").is_boolean()) return false;
    if (settings.contains("inputProfile") && !settings.at("inputProfile").is_null() && !settings.at("inputProfile").is_object()) {
        return false;
    }
    return true;
}

bool isSupportedWindowsSettings(const Json& settings) {
    if (!settings.is_object()) return false;
    if (settings.contains("SettingsVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("SettingsVersion"), sv) || sv < 0 || sv > 2) {
            return false;
        }
    }
    if (settings.contains("Processing")) {
        const Json& proc = settings.at("Processing");
        if (!proc.is_object()) return false;
        if (proc.contains("family") && (!proc.at("family").is_string() || proc.at("family").get<std::string>() != "rawlab")) {
            return false;
        }
        int64_t pv = 0;
        if (!proc.contains("version") || !isStrictIntJson(proc.at("version"), pv) || pv < 1 || pv > 4) {
            return false;
        }
    }
    if (settings.contains("RawDetail") && !settings.at("RawDetail").is_boolean()) {
        return false;
    }
    if (settings.contains("InputProfile") && !settings.at("InputProfile").is_null() && !settings.at("InputProfile").is_object()) {
        return false;
    }
    if (settings.contains("Values")) {
        const Json& vals = settings.at("Values");
        if (!vals.is_array() || vals.size() != 10) return false;
        for (const auto& v : vals) {
            if (!isFiniteNumberJson(v)) return false;
        }
    }
    return true;
}

// Convert Mac/iOS PhotoEditState into canonical V2 representation + unknown slices map.
std::pair<Json, Json> canonicalizeAppleState(const Json& stateObj, bool isIos, Json* outUnknownSettings = nullptr) {
    Json canonical = Json::object();
    Json unknownRecord = Json::object();
    Json unknownSettings = Json::object();

    if (stateObj.contains("filmID") && !stateObj.at("filmID").is_null()) {
        canonical["filmID"] = stateObj.at("filmID");
    } else {
        canonical["filmID"] = "";
    }
    canonical["masterRecipeID"] = stateObj.contains("masterRecipeID") ? stateObj.at("masterRecipeID") : Json(nullptr);
    if (stateObj.contains("updatedAt")) {
        canonical["updatedAt"] = stateObj.at("updatedAt");
    }
    for (const auto& kv : stateObj.items()) {
        if (kv.key() != "filmID" && kv.key() != "masterRecipeID" && kv.key() != "updatedAt" && kv.key() != "settings") {
            unknownRecord[kv.key()] = kv.value();
        }
    }

    const Json inSettings = stateObj.contains("settings") && stateObj.at("settings").is_object()
        ? stateObj.at("settings")
        : Json::object();

    enum class AppleWireFormat { CanonicalV2, LegacyIOSV1, LegacyMacV1 };
    AppleWireFormat wireFormat = AppleWireFormat::LegacyMacV1;
    std::optional<int64_t> explicitSettingsVer;
    if (inSettings.contains("settingsVersion")) {
        int64_t sv = 0;
        if (isStrictIntJson(inSettings.at("settingsVersion"), sv)) {
            explicitSettingsVer = sv;
        }
    }
    if (explicitSettingsVer.has_value() && *explicitSettingsVer == 2) {
        wireFormat = AppleWireFormat::CanonicalV2;
    } else if (inSettings.contains("lutID") || inSettings.contains("lutStrength") ||
               inSettings.contains("denoise") || inSettings.contains("displayChromaDenoise") ||
               (inSettings.contains("exposureMode") && inSettings.at("exposureMode").is_number_integer())) {
        wireFormat = AppleWireFormat::LegacyIOSV1;
    } else {
        const std::string emStr = (inSettings.contains("exposureMode") && inSettings.at("exposureMode").is_string())
            ? inSettings.at("exposureMode").get<std::string>() : "";
        const std::string wbStr = (inSettings.contains("whiteBalanceMode") && inSettings.at("whiteBalanceMode").is_string())
            ? inSettings.at("whiteBalanceMode").get<std::string>() : "";
        const bool hasMacChinese =
            (emStr == "标准显影" || emStr == "匹配内嵌预览" || emStr == "传感器基准" ||
             wbStr == "拍摄时设置" || wbStr == "自定义");
        const bool hasMacKeys =
            inSettings.contains("chromaNoiseReduction") ||
            inSettings.contains("waveletNoiseReduction") ||
            inSettings.contains("strength") ||
            inSettings.contains("asShotWhiteBalance") ||
            inSettings.contains("supportsRawNoiseReduction");
        if (hasMacChinese || hasMacKeys) {
            wireFormat = AppleWireFormat::LegacyMacV1;
        } else if (!isIos && explicitSettingsVer.has_value() && *explicitSettingsVer == 1) {
            wireFormat = AppleWireFormat::LegacyMacV1;
        } else if (wbStr == "camera" || wbStr == "custom") {
            wireFormat = AppleWireFormat::LegacyIOSV1;
        } else if (inSettings.contains("aiDenoiseEnabled")) {
            wireFormat = AppleWireFormat::LegacyMacV1;
        } else {
            wireFormat = isIos ? AppleWireFormat::LegacyIOSV1 : AppleWireFormat::LegacyMacV1;
        }
    }
    const bool isLegacyMacV1 = (wireFormat == AppleWireFormat::LegacyMacV1);

    Json s = inSettings;
    s["settingsVersion"] = 2;

    if (isLegacyMacV1) {
        if (s.contains("contrast") && isFiniteNumberJson(s.at("contrast"))) {
            s["contrast"] = normalizeScalarZero(1.0 + s.at("contrast").get<double>() / 100.0);
        }
        if (s.contains("highlights") && isFiniteNumberJson(s.at("highlights"))) {
            s["highlights"] = normalizeScalarZero(-s.at("highlights").get<double>() / 100.0);
        }
        if (s.contains("shadows") && isFiniteNumberJson(s.at("shadows"))) {
            s["shadows"] = normalizeScalarZero(s.at("shadows").get<double>() / 100.0);
        }
        if (s.contains("toneCurve") && isFiniteNumberJson(s.at("toneCurve"))) {
            s["toneCurve"] = normalizeScalarZero(s.at("toneCurve").get<double>() / 100.0);
        }
        if (s.contains("saturation") && isFiniteNumberJson(s.at("saturation"))) {
            s["saturation"] = normalizeScalarZero(1.0 + s.at("saturation").get<double>() / 100.0);
        }
        if (s.contains("sharpening") && isFiniteNumberJson(s.at("sharpening"))) {
            s["sharpening"] = normalizeScalarZero(s.at("sharpening").get<double>() / 100.0);
        }
    } else if (s.contains("lutStrength") && !s.contains("strength") && isFiniteNumberJson(s.at("lutStrength"))) {
        s["strength"] = normalizeScalarZero(s.at("lutStrength").get<double>());
    }

    if (s.contains("exposureMode")) {
        s["exposureMode"] = canonicalExposureMode(s.at("exposureMode"));
    }
    if (s.contains("whiteBalanceMode")) {
        s["whiteBalanceMode"] = canonicalWbMode(s.at("whiteBalanceMode"));
    }
    if (isLegacyMacV1 && !s.contains("masterRecipeSettingsVersion")) {
        const bool hasMasterRecipe = (canonical.contains("masterRecipeID") && canonical.at("masterRecipeID").is_string() &&
                                      !canonical.at("masterRecipeID").get<std::string>().empty()) ||
                                     (s.contains("masterRecipeID") && s.at("masterRecipeID").is_string() &&
                                      !s.at("masterRecipeID").get<std::string>().empty());
        s["masterRecipeSettingsVersion"] = hasMasterRecipe ? 2 : 3;
    }

    if (s.contains("localMasks") && s.at("localMasks").is_null()) {
        s.erase("localMasks");
    }
    if (s.contains("spotHeal") && s.at("spotHeal").is_null()) {
        s.erase("spotHeal");
    }
    if (s.contains("schemaVersion") && s.at("schemaVersion").is_null()) {
        s.erase("schemaVersion");
    }
    // 与 Swift 读取一致：rawDetail:false 只对处理 v4 有效，其他版本（含没有处理块的旧记录）按开启读取。
    // 规范状态去掉过期键，之后由规范状态写回时不会再带出；原始字节保留在 raw_bridge_slice。
    if (s.contains("rawDetail") && s.at("rawDetail").is_boolean()) {
        int64_t pv = 0;
        const bool v4 = s.contains("processing") && s.at("processing").is_object() &&
            s.at("processing").contains("version") && isStrictIntJson(s.at("processing").at("version"), pv) && pv == 4;
        if (s.at("rawDetail").get<bool>() || !v4) s.erase("rawDetail");
    }
    if (s.contains("inputProfile")) {
        int64_t pv = 0;
        const bool v4 = s.contains("processing") && s.at("processing").is_object() &&
            s.at("processing").contains("version") && isStrictIntJson(s.at("processing").at("version"), pv) && pv == 4;
        if (s.at("inputProfile").is_null() || !s.at("inputProfile").is_object() || !v4) {
            s.erase("inputProfile");
        }
    }

    static const std::unordered_set<std::string> kKnownAppleSettings = {
        "settingsVersion", "processing", "x3fMode", "rawDetail", "inputProfile", "exposureMode", "exposure",
        "temperature", "tint", "whiteBalanceMode", "asShotWhiteBalance", "strength",
        "contrast", "highlights", "shadows", "toneCurve", "saturation", "sharpening",
        "rawNoiseReduction", "chromaNoiseReduction", "displayChromaDenoise",
        "waveletNoiseReduction", "denoise", "aiDenoiseEnabled", "aiDenoiseBlend", "aiDenoiseMode",
        "hdrCameraAI", "hdr", "proRAWDecodeVersion", "toneControls", "atmosphere",
        "toneCurveConfig", "colorGrading", "hsl", "photoEffects", "lensCorrection",
        "geometry", "cameraCalibration", "pointColor", "selectiveColor", "bwMixer",
        "sharpenV2", "filmOptics", "opticalDiffusion", "filmEmulsion", "localMasks", "spotHeal", "schemaVersion",
        "supportsRawNoiseReduction", "masterRecipeID",
        "masterRecipeSettingsVersion", "lutID", "lutStrength",
    };
    for (const auto& kv : inSettings.items()) {
        if (kKnownAppleSettings.find(kv.key()) == kKnownAppleSettings.end()) {
            unknownSettings[kv.key()] = kv.value();
        }
    }

    normalizeNegativeZeroJson(s);
    canonical["settings"] = std::move(s);
    normalizeNegativeZeroJson(canonical);

    Json unknownMeta = Json::object();
    if (!unknownRecord.empty()) unknownMeta["record"] = unknownRecord;
    if (!unknownSettings.empty()) unknownMeta["settings"] = unknownSettings;
    normalizeNegativeZeroJson(unknownMeta);
    if (outUnknownSettings) {
        normalizeNegativeZeroJson(unknownSettings);
        *outUnknownSettings = unknownSettings;
    }
    return {std::move(canonical), std::move(unknownMeta)};
}

// Convert Windows PascalCase record into canonical state + unknown slices map.
std::pair<Json, Json> canonicalizeWindowsRecord(const Json& recObj) {
    Json canonical = Json::object();
    Json unknownRecord = Json::object();
    Json unknownSettings = Json::object();

    std::string filmId;
    if (recObj.contains("Look") && recObj.at("Look").is_string()) {
        filmId = recObj.at("Look").get<std::string>();
    }
    canonical["filmID"] = filmId;

    for (const auto& kv : recObj.items()) {
        if (kv.key() != "Identity" && kv.key() != "Settings" && kv.key() != "Look") {
            unknownRecord[kv.key()] = kv.value();
        }
    }

    const Json inSettings = recObj.contains("Settings") && recObj.at("Settings").is_object()
        ? recObj.at("Settings")
        : Json::object();

    canonical["masterRecipeID"] = inSettings.contains("MasterRecipeID") ? inSettings.at("MasterRecipeID") : Json(nullptr);

    std::array<double, 10> vals = {1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
    if (inSettings.contains("Values") && inSettings.at("Values").is_array() && inSettings.at("Values").size() == 10) {
        for (size_t i = 0; i < 10; ++i) {
            vals[i] = inSettings.at("Values")[i].get<double>();
        }
        const int sv = inSettings.value("SettingsVersion", 0);
        if (sv < 2) {
            vals[0] = vals[0] / 100.0;
            vals[4] = 1.0 + vals[4] / 100.0;
            vals[5] = -vals[5] / 100.0;
            vals[6] = vals[6] / 100.0;
            vals[7] = vals[7] / 100.0;
            vals[8] = 1.0 + vals[8] / 100.0;
            vals[9] = vals[9] / 100.0;
        }
    }

    Json s = {
        {"settingsVersion", 2},
        {"strength", normalizeScalarZero(vals[0])},
        {"exposure", normalizeScalarZero(vals[1])},
        {"temperature", normalizeScalarZero(vals[2])},
        {"tint", normalizeScalarZero(vals[3])},
        {"contrast", normalizeScalarZero(vals[4])},
        {"highlights", normalizeScalarZero(vals[5])},
        {"shadows", normalizeScalarZero(vals[6])},
        {"toneCurve", normalizeScalarZero(vals[7])},
        {"saturation", normalizeScalarZero(vals[8])},
        {"sharpening", normalizeScalarZero(vals[9])},
        {"exposureMode", canonicalExposureMode(inSettings.value("ExposureMode", Json(0)))},
        {"whiteBalanceMode", canonicalWbMode(inSettings.value("CameraWhiteBalance", Json(true)))},
    };
    if (inSettings.contains("Processing")) s["processing"] = inSettings.at("Processing");
    if (inSettings.contains("RawDetail") && inSettings.at("RawDetail").is_boolean()) {
        const bool isV4 = inSettings.contains("Processing") && inSettings.at("Processing").is_object() &&
            inSettings.at("Processing").contains("version") &&
            inSettings.at("Processing").at("version").is_number_integer() &&
            inSettings.at("Processing").at("version").get<int>() == 4;
        if (isV4 && !inSettings.at("RawDetail").get<bool>()) {
            s["rawDetail"] = false;
        }
    }
    if (inSettings.contains("InputProfile") && inSettings.at("InputProfile").is_object()) {
        const bool isV4 = inSettings.contains("Processing") && inSettings.at("Processing").is_object() &&
            inSettings.at("Processing").contains("version") &&
            inSettings.at("Processing").at("version").is_number_integer() &&
            inSettings.at("Processing").at("version").get<int>() == 4;
        if (isV4) {
            s["inputProfile"] = inSettings.at("InputProfile");
        }
    }
    if (inSettings.contains("X3fMode")) s["x3fMode"] = inSettings.at("X3fMode");
    if (inSettings.contains("AIDenoiseEnabled")) s["aiDenoiseEnabled"] = inSettings.at("AIDenoiseEnabled");
    if (inSettings.contains("AIDenoiseBlend")) s["aiDenoiseBlend"] = inSettings.at("AIDenoiseBlend");
    if (inSettings.contains("AIDenoiseMode")) s["aiDenoiseMode"] = inSettings.at("AIDenoiseMode");
    if (inSettings.contains("hdrCameraAI")) s["hdrCameraAI"] = inSettings.at("hdrCameraAI");
    if (inSettings.contains("DisplayChromaDenoise")) s["chromaNoiseReduction"] = inSettings.at("DisplayChromaDenoise");
    if (inSettings.contains("ProRAWDecodeVersion")) s["proRAWDecodeVersion"] = inSettings.at("ProRAWDecodeVersion");
    if (inSettings.contains("MasterRecipeID")) s["masterRecipeID"] = inSettings.at("MasterRecipeID");
    if (inSettings.contains("MasterRecipeSettingsVersion")) {
        s["masterRecipeSettingsVersion"] = inSettings.at("MasterRecipeSettingsVersion");
    }
    if (inSettings.contains("AsShotTemperature") && !inSettings.at("AsShotTemperature").is_null() &&
        inSettings.contains("AsShotTint") && !inSettings.at("AsShotTint").is_null()) {
        s["asShotWhiteBalance"] = {
            {"temperature", inSettings.at("AsShotTemperature")},
            {"tint", inSettings.at("AsShotTint")},
        };
    }
    if (inSettings.contains("Denoise") && inSettings.at("Denoise").is_object()) {
        const Json& d = inSettings.at("Denoise");
        s["waveletNoiseReduction"] = {
            {"enabled", d.value("Enabled", false)},
            {"luma", d.value("Luma", 0.0)},
            {"chroma", d.value("Chroma", 46.0)},
            {"coarse", d.value("Coarse", 50.0)},
        };
    }
    if (inSettings.contains("ToneControls") && inSettings.at("ToneControls").is_object()) {
        const Json& tc = inSettings.at("ToneControls");
        s["toneControls"] = {
            {"blackPoint", tc.value("BlackPoint", 0.0)},
            {"whitePoint", tc.value("WhitePoint", 0.0)},
            {"vibrance", tc.value("Vibrance", 0.0)},
        };
    }
    if (inSettings.contains("Atmosphere") && inSettings.at("Atmosphere").is_object()) {
        const Json& a = inSettings.at("Atmosphere");
        Json atm = {{"clarity", a.value("Clarity", 0.0)}, {"dehaze", a.value("Dehaze", 0.0)}};
        if (a.contains("Texture")) atm["texture"] = a.at("Texture");
        s["atmosphere"] = std::move(atm);
    }
    if (inSettings.contains("Effects") && inSettings.at("Effects").is_object()) {
        const Json& e = inSettings.at("Effects");
        Json fx = {
            {"vignetteAmount", e.value("VignetteAmount", 0.0)},
            {"vignetteMidpoint", e.value("VignetteMidpoint", 50.0)},
            {"vignetteRoundness", e.value("VignetteRoundness", 0.0)},
            {"vignetteFeather", e.value("VignetteFeather", 50.0)},
            {"vignetteHighlights", e.value("VignetteHighlights", 0.0)},
            {"grainAmount", e.value("GrainAmount", 0.0)},
            {"grainSize", e.value("GrainSize", 25.0)},
            {"grainRoughness", e.value("GrainRoughness", 50.0)},
        };
        if (e.contains("GrainToneCurve")) fx["grainToneCurve"] = e.at("GrainToneCurve");
        if (e.contains("GrainFormatPreset")) fx["grainFormatPreset"] = e.at("GrainFormatPreset");
        s["photoEffects"] = std::move(fx);
    }
    if (inSettings.contains("Lens") && inSettings.at("Lens").is_object()) {
        const Json& l = inSettings.at("Lens");
        Json lc = {
            {"distortion", l.value("Distortion", false)},
            {"tca", l.value("Tca", false)},
            {"vignetting", l.value("Vignetting", false)},
            {"autoCrop", l.value("AutoCrop", true)},
            {"mode", l.value("Manual", false) ? "manual" : "automatic"},
            {"profileID", l.contains("ProfileId") ? l.at("ProfileId") : Json(nullptr)},
        };
        for (const char* k : {"DefringePurpleAmount", "DefringePurpleHue", "DefringeGreenAmount", "DefringeGreenHue"}) {
            if (l.contains(k)) {
                std::string ck = k;
                ck[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(ck[0])));
                lc[ck] = l.at(k);
            }
        }
        s["lensCorrection"] = std::move(lc);
    }
    if (inSettings.contains("Geometry") && inSettings.at("Geometry").is_object()) {
        const Json& g = inSettings.at("Geometry");
        s["geometry"] = {
            {"cropX", g.value("CropX", 0.0)},
            {"cropY", g.value("CropY", 0.0)},
            {"cropWidth", g.value("CropWidth", 1.0)},
            {"cropHeight", g.value("CropHeight", 1.0)},
            {"quarterTurns", g.value("QuarterTurns", 0)},
            {"flipHorizontal", g.value("FlipHorizontal", false)},
            {"flipVertical", g.value("FlipVertical", false)},
            {"straightenDegrees", g.value("StraightenDegrees", 0.0)},
            {"perspectiveHorizontal", g.value("PerspectiveHorizontal", 0.0)},
            {"perspectiveVertical", g.value("PerspectiveVertical", 0.0)},
        };
    }
    if (inSettings.contains("Hsl") && inSettings.at("Hsl").is_object() &&
        inSettings.at("Hsl").contains("Values") && inSettings.at("Hsl").at("Values").is_array() &&
        inSettings.at("Hsl").at("Values").size() == 24) {
        const Json& arr = inSettings.at("Hsl").at("Values");
        Json hue = Json::array(), sat = Json::array(), lum = Json::array();
        for (size_t i = 0; i < 8; ++i) hue.push_back(arr[i]);
        for (size_t i = 8; i < 16; ++i) sat.push_back(arr[i]);
        for (size_t i = 16; i < 24; ++i) lum.push_back(arr[i]);
        s["hsl"] = {{"hue", std::move(hue)}, {"saturation", std::move(sat)}, {"lightness", std::move(lum)}};
    }
    if (inSettings.contains("Curve")) s["toneCurveConfig"] = inSettings.at("Curve");
    if (inSettings.contains("ColorGrading") && inSettings.at("ColorGrading").is_object()) {
        const Json& cg = inSettings.at("ColorGrading");
        auto convertWheel = [](const Json& w) {
            Json out = {{"hue", w.value("Hue", 0.0)}, {"saturation", w.value("Saturation", 0.0)}};
            out["luminance"] = w.value("Luminance", 0.0);
            return out;
        };
        Json cgOut = Json::object();
        if (cg.contains("Shadows")) cgOut["shadows"] = convertWheel(cg.at("Shadows"));
        if (cg.contains("Midtones")) cgOut["midtones"] = convertWheel(cg.at("Midtones"));
        if (cg.contains("Highlights")) cgOut["highlights"] = convertWheel(cg.at("Highlights"));
        if (cg.contains("Global")) cgOut["global"] = convertWheel(cg.at("Global"));
        if (cg.contains("Blending")) cgOut["blending"] = cg.at("Blending");
        if (cg.contains("Balance")) cgOut["balance"] = cg.at("Balance");
        s["colorGrading"] = std::move(cgOut);
    }
    if (inSettings.contains("CameraCalibration")) s["cameraCalibration"] = inSettings.at("CameraCalibration");
    if (inSettings.contains("PointColor")) s["pointColor"] = inSettings.at("PointColor");
    if (inSettings.contains("SelectiveColor")) s["selectiveColor"] = inSettings.at("SelectiveColor");
    if (inSettings.contains("BwMixer")) s["bwMixer"] = inSettings.at("BwMixer");
    if (inSettings.contains("SharpenV2")) s["sharpenV2"] = inSettings.at("SharpenV2");
    if (inSettings.contains("FilmOptics")) s["filmOptics"] = inSettings.at("FilmOptics");
    if (inSettings.contains("OpticalDiffusion")) s["opticalDiffusion"] = inSettings.at("OpticalDiffusion");
    if (inSettings.contains("FilmEmulsion")) s["filmEmulsion"] = inSettings.at("FilmEmulsion");
    if (inSettings.contains("LocalMasks") && !inSettings.at("LocalMasks").is_null()) {
        s["localMasks"] = inSettings.at("LocalMasks");
    }
    if (inSettings.contains("SpotHeal") && !inSettings.at("SpotHeal").is_null()) {
        s["spotHeal"] = inSettings.at("SpotHeal");
    }
    if (inSettings.contains("SchemaVersion") && !inSettings.at("SchemaVersion").is_null()) {
        s["schemaVersion"] = inSettings.at("SchemaVersion");
    }
    if (inSettings.contains("HDR")) s["hdr"] = inSettings.at("HDR");

    static const std::unordered_set<std::string> kKnownWinSettings = {
        "Values", "ExposureMode", "CameraWhiteBalance", "AsShotTemperature", "AsShotTint",
        "Denoise", "Effects", "DisplayChromaDenoise", "Hsl", "MasterRecipeID",
        "MasterRecipeSettingsVersion", "Lens", "Geometry", "HDR", "SettingsVersion",
        "Processing", "RawDetail", "InputProfile", "X3fMode", "AIDenoiseEnabled", "AIDenoiseBlend", "AIDenoiseMode", "hdrCameraAI",
        "ToneControls", "Atmosphere", "ColorGrading", "Curve", "CameraCalibration",
        "PointColor", "SelectiveColor", "BwMixer", "SharpenV2", "FilmOptics",
        "OpticalDiffusion", "FilmEmulsion", "LocalMasks", "SpotHeal", "SchemaVersion",
        "ProRAWDecodeVersion",
    };
    for (const auto& kv : inSettings.items()) {
        if (kKnownWinSettings.find(kv.key()) == kKnownWinSettings.end()) {
            unknownSettings[kv.key()] = kv.value();
        }
    }

    normalizeNegativeZeroJson(s);
    canonical["settings"] = std::move(s);
    normalizeNegativeZeroJson(canonical);

    Json unknownMeta = Json::object();
    if (!unknownRecord.empty()) unknownMeta["record"] = unknownRecord;
    if (!unknownSettings.empty()) unknownMeta["settings"] = unknownSettings;
    normalizeNegativeZeroJson(unknownMeta);
    return {std::move(canonical), std::move(unknownMeta)};
}

// Convert Android structured v2:/v3: or legacy CSV (11/15/24/49 floats) + legacy suffixes
std::pair<Json, Json> canonicalizeAndroidPropertiesRecord(const std::unordered_map<std::string, std::string>& fields) {
    auto valIt = fields.find("values");
    if (valIt == fields.end()) {
        throw StoreError(6, "output_io_error", "Missing edit record values");
    }
    const std::string& encoded = valIt->second;

    if (encoded.rfind("v2:", 0) == 0 || encoded.rfind("v3:", 0) == 0) {
        for (const auto& kv : fields) {
            if (kv.first != "values") {
                throw StoreError(6, "output_io_error", "Conflicting structured edit fields");
            }
        }
        const int version = (encoded[1] == '3') ? 3 : 2;
        const std::string jsonBody = encoded.substr(3);
        const Json root = parseStrictJsonObject(jsonBody, 6, "output_io_error");
        if (!root.contains("format") || !root.at("format").is_string() ||
            root.at("format").get<std::string>() != "photo_edit" ||
            !root.contains("version") || !root.at("version").is_number_integer() ||
            root.at("version").get<int>() != version ||
            !root.contains("settings") || !root.at("settings").is_object()) {
            throw StoreError(6, "output_io_error", "Invalid structured Android settings envelope");
        }
        const Json& sIn = root.at("settings");
        for (const char* req : {"film", "strength", "exposure", "exposureMode", "highlights",
                                "shadows", "contrast", "toneCurve", "saturation", "sharpening",
                                "customWb", "temperature", "tint", "recipeID",
                                "displayChromaDenoise", "hsl", "tone", "denoise",
                                "effects", "lens", "geometry", "processing"}) {
            if (!sIn.contains(req)) {
                throw StoreError(6, "output_io_error", std::string("Missing Android structured setting: ") + req);
            }
        }
        if (!sIn.at("film").is_string() || !sIn.at("customWb").is_boolean() ||
            !sIn.at("hsl").is_array() || sIn.at("hsl").size() != 24 ||
            !sIn.at("tone").is_object() || !sIn.at("denoise").is_object() ||
            !sIn.at("effects").is_object() || !sIn.at("lens").is_object() ||
            !sIn.at("geometry").is_object() || !sIn.at("processing").is_object()) {
            throw StoreError(6, "output_io_error", "Invalid Android structured setting types");
        }
        const Json& proc = sIn.at("processing");
        int64_t procVer = 0;
        if (!proc.contains("version") || !isStrictIntJson(proc.at("version"), procVer) || procVer < 1 || procVer > 4) {
            throw StoreError(6, "output_io_error", "Unsupported Android processing version");
        }

        double highlights = sIn.at("highlights").get<double>();
        double contrast = sIn.at("contrast").get<double>();
        double saturation = sIn.at("saturation").get<double>();
        if (version == 2) {
            highlights = normalizeScalarZero(-highlights);
            contrast = normalizeScalarZero(1.0 + contrast);
            saturation = normalizeScalarZero(1.0 + saturation);
        }

        const Json& hslArr = sIn.at("hsl");
        Json hue = Json::array(), sat = Json::array(), lum = Json::array();
        for (size_t i = 0; i < 8; ++i) hue.push_back(hslArr[i]);
        for (size_t i = 8; i < 16; ++i) sat.push_back(hslArr[i]);
        for (size_t i = 16; i < 24; ++i) lum.push_back(hslArr[i]);

        Json s = {
            {"settingsVersion", 2},
            {"strength", sIn.at("strength")},
            {"exposure", sIn.at("exposure")},
            {"exposureMode", canonicalExposureMode(sIn.at("exposureMode"))},
            {"highlights", highlights},
            {"shadows", sIn.at("shadows")},
            {"contrast", contrast},
            {"toneCurve", sIn.at("toneCurve")},
            {"saturation", saturation},
            {"sharpening", sIn.at("sharpening")},
            {"whiteBalanceMode", sIn.at("customWb").get<bool>() ? "custom" : "camera"},
            {"temperature", sIn.at("temperature")},
            {"tint", sIn.at("tint")},
            {"chromaNoiseReduction", sIn.at("displayChromaDenoise")},
            {"masterRecipeID", sIn.at("recipeID")},
            {"masterRecipeSettingsVersion", sIn.value("masterRecipeSettingsVersion", 3)},
            {"hsl", {{"hue", std::move(hue)}, {"saturation", std::move(sat)}, {"lightness", std::move(lum)}}},
            {"toneControls", sIn.at("tone")},
            {"waveletNoiseReduction", sIn.at("denoise")},
            {"photoEffects", sIn.at("effects")},
            {"lensCorrection", sIn.at("lens")},
            {"geometry", sIn.at("geometry")},
            {"processing", proc},
            {"x3fMode", sIn.value("x3fMode", "legacy")},
        };
        if (sIn.contains("curve")) s["toneCurveConfig"] = sIn.at("curve");
        if (sIn.contains("colorGrading")) s["colorGrading"] = sIn.at("colorGrading");
        if (sIn.contains("atmosphere")) s["atmosphere"] = sIn.at("atmosphere");
        if (sIn.contains("cameraCalibration")) s["cameraCalibration"] = sIn.at("cameraCalibration");
        if (sIn.contains("pointColor")) s["pointColor"] = sIn.at("pointColor");
        if (sIn.contains("selectiveColor")) s["selectiveColor"] = sIn.at("selectiveColor");
        if (sIn.contains("bwMixer")) s["bwMixer"] = sIn.at("bwMixer");
        if (sIn.contains("sharpenV2")) s["sharpenV2"] = sIn.at("sharpenV2");
        if (sIn.contains("filmOptics")) s["filmOptics"] = sIn.at("filmOptics");
        if (sIn.contains("opticalDiffusion")) s["opticalDiffusion"] = sIn.at("opticalDiffusion");
        if (sIn.contains("filmEmulsion")) s["filmEmulsion"] = sIn.at("filmEmulsion");
        if (sIn.contains("localMasks") && !sIn.at("localMasks").is_null()) s["localMasks"] = sIn.at("localMasks");
        if (sIn.contains("spotHeal") && !sIn.at("spotHeal").is_null()) s["spotHeal"] = sIn.at("spotHeal");
        if (sIn.contains("schemaVersion") && !sIn.at("schemaVersion").is_null()) s["schemaVersion"] = sIn.at("schemaVersion");
        if (sIn.contains("hdr")) s["hdr"] = sIn.at("hdr");
        if (sIn.contains("proRAWDecodeVersion")) s["proRAWDecodeVersion"] = sIn.at("proRAWDecodeVersion");
        if (sIn.contains("sdrSnapshot")) s["sdrSnapshot"] = sIn.at("sdrSnapshot");
        if (sIn.contains("rawDetail")) {
            if (!sIn.at("rawDetail").is_boolean()) {
                throw StoreError(6, "output_io_error", "Invalid rawDetail in Android structured settings");
            }
            if (procVer == 4 && !sIn.at("rawDetail").get<bool>()) {
                s["rawDetail"] = false;
            }
        }
        if (sIn.contains("inputProfile") && !sIn.at("inputProfile").is_null()) {
            if (!sIn.at("inputProfile").is_object()) {
                throw StoreError(6, "output_io_error", "Invalid inputProfile in Android structured settings");
            }
            if (procVer == 4) {
                s["inputProfile"] = sIn.at("inputProfile");
            }
        }

        Json unknownSettings = Json::object();
        static const std::unordered_set<std::string> kKnownAndroid = {
            "film", "strength", "x3fMode", "rawDetail", "inputProfile", "exposure", "exposureMode", "highlights", "shadows",
            "contrast", "toneCurve", "saturation", "sharpening", "curve", "customWb", "temperature",
            "tint", "recipeID", "displayChromaDenoise", "masterRecipeSettingsVersion", "hsl",
            "colorGrading", "tone", "denoise", "effects", "lens", "geometry", "processing",
            "hdr", "sdrSnapshot", "proRAWDecodeVersion", "atmosphere", "cameraCalibration",
            "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics",
            "opticalDiffusion", "filmEmulsion", "localMasks", "spotHeal", "schemaVersion",
        };
        for (const auto& kv : sIn.items()) {
            if (kKnownAndroid.find(kv.key()) == kKnownAndroid.end()) {
                unknownSettings[kv.key()] = kv.value();
                s[kv.key()] = kv.value();
            }
        }
        normalizeNegativeZeroJson(s);

        Json canonical = {
            {"filmID", sIn.at("film").get<std::string>()},
            {"masterRecipeID", sIn.at("recipeID")},
            {"settings", std::move(s)},
        };
        normalizeNegativeZeroJson(canonical);

        Json unknownMeta = Json::object();
        if (!unknownSettings.empty()) unknownMeta["settings"] = std::move(unknownSettings);
        return {std::move(canonical), std::move(unknownMeta)};
    }

    // Legacy CSV (11, 15, 24, or 49 floats) + optional record.<id>.{film,recipe,lens,geometry,processing}
    std::vector<double> floats;
    {
        const auto items = splitPreserveEmpty(encoded, ',');
        floats.reserve(items.size());
        for (const auto& item : items) {
            if (item.empty()) throw StoreError(6, "output_io_error", "Empty float in Android CSV");
            floats.push_back(parseStrictFiniteDouble(item, "Invalid float in Android CSV"));
        }
    }
    if (floats.size() != 11 && floats.size() != 15 && floats.size() != 24 && floats.size() != 49) {
        throw StoreError(6, "output_io_error", "Invalid Android CSV field count");
    }
    auto parseBoolFloat = [](double v) -> bool {
        if (v != 0.0 && v != 1.0) throw StoreError(6, "output_io_error", "Invalid boolean float in Android CSV");
        return v == 1.0;
    };
    auto parseIntFloat = [](double v) -> int {
        if (!std::isfinite(v) || std::floor(v) != v) {
            throw StoreError(6, "output_io_error", "Invalid integer float in Android CSV");
        }
        return static_cast<int>(v);
    };

    std::string film = "neutral";
    if (auto it = fields.find("film"); it != fields.end()) {
        std::string decodedFilm;
        if (decodeBase64UrlNoPad(it->second, decodedFilm) && isValidUtf8Strict(decodedFilm)) {
            film = std::move(decodedFilm);
        } else {
            film = it->second;
        }
    }

    Json recipeVal = Json(nullptr);
    if (auto it = fields.find("recipe"); it != fields.end()) {
        recipeVal = it->second;
    }

    const bool customWb = parseBoolFloat(floats[7]);
    const int displayChroma = (floats.size() >= 24) ? parseIntFloat(floats[15]) : 0;
    const int exposureModeInt = (floats.size() == 49) ? parseIntFloat(floats[24]) : 0;

    Json wavelet = {{"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}};
    if (floats.size() >= 15) {
        wavelet = {
            {"enabled", parseBoolFloat(floats[11])},
            {"luma", floats[12]},
            {"chroma", floats[13]},
            {"coarse", floats[14]},
        };
    }

    Json effects = Json::object();
    if (floats.size() >= 24) {
        effects = {
            {"vignetteAmount", floats[16]},
            {"vignetteMidpoint", floats[17]},
            {"vignetteRoundness", floats[18]},
            {"vignetteFeather", floats[19]},
            {"vignetteHighlights", floats[20]},
            {"grainAmount", floats[21]},
            {"grainSize", floats[22]},
            {"grainRoughness", floats[23]},
        };
    }

    Json hslObj = Json::object();
    if (floats.size() == 49) {
        Json hue = Json::array(), sat = Json::array(), lum = Json::array();
        for (size_t i = 0; i < 8; ++i) hue.push_back(floats[25 + i]);
        for (size_t i = 0; i < 8; ++i) sat.push_back(floats[33 + i]);
        for (size_t i = 0; i < 8; ++i) lum.push_back(floats[41 + i]);
        hslObj = {{"hue", std::move(hue)}, {"saturation", std::move(sat)}, {"lightness", std::move(lum)}};
    }

    Json procObj = {{"family", "rawlab"}, {"version", 1}, {"quality", "standard"}};
    if (auto it = fields.find("processing"); it != fields.end()) {
        const auto parts = splitPreserveEmpty(it->second, ',');
        if (parts.size() != 3 || parts[0] != "rawlab" || parts[2] != "standard") {
            throw StoreError(6, "output_io_error", "Invalid Android legacy processing identity");
        }
        const int64_t pv = parseStrictInt64(parts[1], "Invalid Android legacy processing version");
        if (pv < 1 || pv > 4) throw StoreError(6, "output_io_error", "Unsupported Android legacy processing version");
        procObj["version"] = pv;
    }

    Json s = {
        {"settingsVersion", 2},
        {"strength", floats[0]},
        {"exposure", floats[1]},
        {"highlights", normalizeScalarZero(-floats[2])},
        {"shadows", floats[3]},
        {"contrast", normalizeScalarZero(1.0 + floats[4])},
        {"toneCurve", floats[5]},
        {"saturation", normalizeScalarZero(1.0 + floats[6])},
        {"whiteBalanceMode", customWb ? "custom" : "camera"},
        {"temperature", floats[8]},
        {"tint", floats[9]},
        {"sharpening", floats[10]},
        {"x3fMode", "legacy"},
        {"exposureMode", canonicalExposureMode(Json(exposureModeInt))},
        {"chromaNoiseReduction", displayChroma},
        {"waveletNoiseReduction", std::move(wavelet)},
        {"processing", std::move(procObj)},
        {"masterRecipeID", recipeVal},
    };
    if (!effects.empty()) s["photoEffects"] = std::move(effects);
    if (!hslObj.empty()) s["hsl"] = std::move(hslObj);

    if (auto it = fields.find("lens"); it != fields.end()) {
        const auto parts = splitPreserveEmpty(it->second, '|');
        if (parts.size() != 5 && parts.size() != 7 && parts.size() != 8 && parts.size() != 12) {
            throw StoreError(6, "output_io_error", "Invalid Android legacy lens string");
        }
        auto parseBoolStr = [](const std::string& b) {
            if (b == "true" || b == "1") return true;
            if (b == "false" || b == "0") return false;
            throw StoreError(6, "output_io_error", "Invalid boolean in Android lens");
        };
        Json lc = {
            {"distortion", parseBoolStr(parts[0])},
            {"tca", parseBoolStr(parts[1])},
            {"autoCrop", parseBoolStr(parts[2])},
            {"manual", parseBoolStr(parts[3])},
        };
        if (!parts[4].empty()) {
            std::string decProf;
            if (decodeBase64UrlNoPad(parts[4], decProf) && isValidUtf8Strict(decProf)) {
                lc["profileId"] = decProf;
            } else {
                lc["profileId"] = parts[4];
            }
        } else {
            lc["profileId"] = nullptr;
        }
        if (parts.size() >= 7) {
            if (!parts[5].empty()) lc["focalLength"] = parseStrictFiniteDouble(parts[5], "Invalid focalLength in Android lens");
            if (!parts[6].empty()) lc["cropFactor"] = parseStrictFiniteDouble(parts[6], "Invalid cropFactor in Android lens");
        }
        if (parts.size() >= 8) {
            lc["vignetting"] = parseBoolStr(parts[7]);
        }
        if (parts.size() == 12) {
            lc["defringePurpleAmount"] = parseStrictFiniteDouble(parts[8], "Invalid defringePurpleAmount in Android lens");
            lc["defringePurpleHue"] = parseStrictFiniteDouble(parts[9], "Invalid defringePurpleHue in Android lens");
            lc["defringeGreenAmount"] = parseStrictFiniteDouble(parts[10], "Invalid defringeGreenAmount in Android lens");
            lc["defringeGreenHue"] = parseStrictFiniteDouble(parts[11], "Invalid defringeGreenHue in Android lens");
        }
        s["lensCorrection"] = std::move(lc);
    }

    if (auto it = fields.find("geometry"); it != fields.end()) {
        auto parseGeomBool = [](const std::string& b) {
            if (b == "true" || b == "1") return true;
            if (b == "false" || b == "0") return false;
            throw StoreError(6, "output_io_error", "Invalid boolean in Android geometry");
        };
        if (it->second.find('|') != std::string::npos) {
            const auto parts = splitPreserveEmpty(it->second, '|');
            if (parts.size() != 8 && parts.size() != 10) {
                throw StoreError(6, "output_io_error", "Invalid Android legacy geometry field count");
            }
            const int64_t qt = parseStrictInt64(parts[4], "Invalid quarterTurns in Android geometry");
            if (qt < 0 || qt > 3) {
                throw StoreError(6, "output_io_error", "Out-of-range quarterTurns in Android geometry");
            }
            Json gm = {
                {"cropX", parseStrictFiniteDouble(parts[0], "Invalid cropX in Android geometry")},
                {"cropY", parseStrictFiniteDouble(parts[1], "Invalid cropY in Android geometry")},
                {"cropWidth", parseStrictFiniteDouble(parts[2], "Invalid cropWidth in Android geometry")},
                {"cropHeight", parseStrictFiniteDouble(parts[3], "Invalid cropHeight in Android geometry")},
                {"quarterTurns", qt},
                {"flipHorizontal", parseGeomBool(parts[5])},
                {"flipVertical", parseGeomBool(parts[6])},
                {"straightenDegrees", parseStrictFiniteDouble(parts[7], "Invalid straightenDegrees in Android geometry")},
            };
            if (parts.size() == 10) {
                gm["perspectiveHorizontal"] = parseStrictFiniteDouble(parts[8], "Invalid perspectiveHorizontal in Android geometry");
                gm["perspectiveVertical"] = parseStrictFiniteDouble(parts[9], "Invalid perspectiveVertical in Android geometry");
            }
            s["geometry"] = std::move(gm);
        } else {
            const auto parts = splitPreserveEmpty(it->second, ',');
            const bool hasPersp = (parts.size() == 11 && parts[0] == "2");
            if (!hasPersp && !(parts.size() == 9 && parts[0] == "1")) {
                throw StoreError(6, "output_io_error", "Invalid Android versioned geometry string");
            }
            const int64_t qt = parseStrictInt64(parts[5], "Invalid quarterTurns in Android geometry");
            if (qt < 0 || qt > 3) {
                throw StoreError(6, "output_io_error", "Out-of-range quarterTurns in Android geometry");
            }
            if ((parts[6] != "0" && parts[6] != "1") || (parts[7] != "0" && parts[7] != "1")) {
                throw StoreError(6, "output_io_error", "Invalid flip flag in Android geometry");
            }
            Json gm = {
                {"cropX", parseStrictFiniteDouble(parts[1], "Invalid cropX in Android geometry")},
                {"cropY", parseStrictFiniteDouble(parts[2], "Invalid cropY in Android geometry")},
                {"cropWidth", parseStrictFiniteDouble(parts[3], "Invalid cropWidth in Android geometry")},
                {"cropHeight", parseStrictFiniteDouble(parts[4], "Invalid cropHeight in Android geometry")},
                {"quarterTurns", qt},
                {"flipHorizontal", parts[6] == "1"},
                {"flipVertical", parts[7] == "1"},
                {"straightenDegrees", parseStrictFiniteDouble(parts[8], "Invalid straightenDegrees in Android geometry")},
                {"perspectiveHorizontal", hasPersp ? parseStrictFiniteDouble(parts[9], "Invalid perspectiveHorizontal in Android geometry") : 0.0},
                {"perspectiveVertical", hasPersp ? parseStrictFiniteDouble(parts[10], "Invalid perspectiveVertical in Android geometry") : 0.0},
            };
            s["geometry"] = std::move(gm);
        }
    }

    normalizeNegativeZeroJson(s);
    Json canonical = {
        {"filmID", film},
        {"masterRecipeID", recipeVal},
        {"settings", std::move(s)},
    };
    normalizeNegativeZeroJson(canonical);
    return {std::move(canonical), Json::object()};
}

Json buildWindowsFallbackRecordFromCanonical(const Json& idJ, const Json& stJ) {
    Json winId = Json::object();
    if (idJ.is_object()) {
        if (idJ.contains("Path") || idJ.contains("Length") || idJ.contains("Modified") || idJ.contains("Created")) {
            winId = idJ;
        } else {
            if (idJ.contains("path")) winId["Path"] = idJ.at("path");
            if (idJ.contains("size")) winId["Length"] = idJ.at("size");
            if (idJ.contains("modified") && idJ.at("modified").is_number_integer()) winId["Modified"] = idJ.at("modified");
            if (idJ.contains("created") && idJ.at("created").is_number_integer()) winId["Created"] = idJ.at("created");
            if (idJ.contains("fileId")) winId["FileID"] = idJ.at("fileId");
            if (winId.empty() && !idJ.empty()) winId = idJ;
        }
    }

    Json lookVal = Json(nullptr);
    if (stJ.is_object() && stJ.contains("filmID") && stJ.at("filmID").is_string() &&
        !stJ.at("filmID").get<std::string>().empty()) {
        lookVal = stJ.at("filmID");
    }

    Json winSettings = Json::object();
    const Json inSettings = (stJ.is_object() && stJ.contains("settings") && stJ.at("settings").is_object())
        ? stJ.at("settings")
        : Json::object();
    if (inSettings.contains("SettingsVersion") || inSettings.contains("Values")) {
        winSettings = inSettings;
    } else {
        auto numVal = [&](const char* key, double fallback) -> double {
            if (inSettings.contains(key) && isFiniteNumberJson(inSettings.at(key))) {
                return inSettings.at(key).get<double>();
            }
            return fallback;
        };
        const std::array<double, 10> vals = {
            numVal("strength", 1.0),
            numVal("exposure", 0.0),
            numVal("temperature", 6500.0),
            numVal("tint", 0.0),
            numVal("contrast", 1.0),
            numVal("highlights", 0.0),
            numVal("shadows", 0.0),
            numVal("toneCurve", 0.0),
            numVal("saturation", 1.0),
            numVal("sharpening", 0.0),
        };
        int expModeInt = 0;
        if (inSettings.contains("exposureMode")) {
            const std::string em = canonicalExposureMode(inSettings.at("exposureMode"));
            expModeInt = (em == "preview") ? 1 : (em == "sensor" ? 2 : 0);
        }
        bool camWb = true;
        if (inSettings.contains("whiteBalanceMode")) {
            camWb = (canonicalWbMode(inSettings.at("whiteBalanceMode")) != "custom");
        }
        winSettings = {
            {"SettingsVersion", 2},
            {"Values", Json::array({
                vals[0], vals[1], vals[2], vals[3], vals[4],
                vals[5], vals[6], vals[7], vals[8], vals[9],
            })},
            {"ExposureMode", expModeInt},
            {"CameraWhiteBalance", camWb},
            {"MasterRecipeID", stJ.is_object() && stJ.contains("masterRecipeID")
                ? stJ.at("masterRecipeID")
                : (inSettings.contains("masterRecipeID") ? inSettings.at("masterRecipeID") : Json(nullptr))},
        };
        if (inSettings.contains("masterRecipeSettingsVersion")) {
            winSettings["MasterRecipeSettingsVersion"] = inSettings.at("masterRecipeSettingsVersion");
        }
        if (inSettings.contains("processing")) winSettings["Processing"] = inSettings.at("processing");
        if (inSettings.contains("rawDetail")) winSettings["RawDetail"] = inSettings.at("rawDetail");
        if (inSettings.contains("inputProfile") && inSettings.at("inputProfile").is_object()) {
            winSettings["InputProfile"] = inSettings.at("inputProfile");
        }
        if (inSettings.contains("x3fMode")) winSettings["X3fMode"] = inSettings.at("x3fMode");
        if (inSettings.contains("aiDenoiseEnabled")) winSettings["AIDenoiseEnabled"] = inSettings.at("aiDenoiseEnabled");
        if (inSettings.contains("aiDenoiseBlend")) winSettings["AIDenoiseBlend"] = inSettings.at("aiDenoiseBlend");
        if (inSettings.contains("aiDenoiseMode")) winSettings["AIDenoiseMode"] = inSettings.at("aiDenoiseMode");
        if (inSettings.contains("hdrCameraAI")) winSettings["hdrCameraAI"] = inSettings.at("hdrCameraAI");
        if (inSettings.contains("chromaNoiseReduction")) winSettings["DisplayChromaDenoise"] = inSettings.at("chromaNoiseReduction");
        if (inSettings.contains("proRAWDecodeVersion")) winSettings["ProRAWDecodeVersion"] = inSettings.at("proRAWDecodeVersion");
        if (inSettings.contains("asShotWhiteBalance") && inSettings.at("asShotWhiteBalance").is_object()) {
            const Json& wb = inSettings.at("asShotWhiteBalance");
            if (wb.contains("temperature")) winSettings["AsShotTemperature"] = wb.at("temperature");
            if (wb.contains("tint")) winSettings["AsShotTint"] = wb.at("tint");
        }
        if (inSettings.contains("waveletNoiseReduction") && inSettings.at("waveletNoiseReduction").is_object()) {
            const Json& w = inSettings.at("waveletNoiseReduction");
            winSettings["Denoise"] = {
                {"Enabled", w.value("enabled", false)},
                {"Luma", w.value("luma", 0.0)},
                {"Chroma", w.value("chroma", 46.0)},
                {"Coarse", w.value("coarse", 50.0)},
            };
        }
        if (inSettings.contains("toneControls") && inSettings.at("toneControls").is_object()) {
            const Json& tc = inSettings.at("toneControls");
            winSettings["ToneControls"] = {
                {"BlackPoint", tc.value("blackPoint", 0.0)},
                {"WhitePoint", tc.value("whitePoint", 0.0)},
                {"Vibrance", tc.value("vibrance", 0.0)},
            };
        }
        if (inSettings.contains("atmosphere") && inSettings.at("atmosphere").is_object()) {
            const Json& a = inSettings.at("atmosphere");
            Json atm = {{"Clarity", a.value("clarity", 0.0)}, {"Dehaze", a.value("dehaze", 0.0)}};
            if (a.contains("texture")) atm["Texture"] = a.at("texture");
            winSettings["Atmosphere"] = std::move(atm);
        }
        if (inSettings.contains("photoEffects") && inSettings.at("photoEffects").is_object()) {
            const Json& e = inSettings.at("photoEffects");
            Json fx = {
                {"VignetteAmount", e.value("vignetteAmount", 0.0)},
                {"VignetteMidpoint", e.value("vignetteMidpoint", 50.0)},
                {"VignetteRoundness", e.value("vignetteRoundness", 0.0)},
                {"VignetteFeather", e.value("vignetteFeather", 50.0)},
                {"VignetteHighlights", e.value("vignetteHighlights", 0.0)},
                {"GrainAmount", e.value("grainAmount", 0.0)},
                {"GrainSize", e.value("grainSize", 25.0)},
                {"GrainRoughness", e.value("grainRoughness", 50.0)},
            };
            if (e.contains("grainToneCurve")) fx["GrainToneCurve"] = e.at("grainToneCurve");
            if (e.contains("grainFormatPreset")) fx["GrainFormatPreset"] = e.at("grainFormatPreset");
            winSettings["Effects"] = std::move(fx);
        }
        if (inSettings.contains("lensCorrection") && inSettings.at("lensCorrection").is_object()) {
            const Json& l = inSettings.at("lensCorrection");
            Json lc = {
                {"Distortion", l.value("distortion", false)},
                {"Tca", l.value("tca", false)},
                {"Vignetting", l.value("vignetting", false)},
                {"AutoCrop", l.value("autoCrop", true)},
                {"Manual", l.value("mode", "automatic") == "manual"},
                {"ProfileId", l.contains("profileID") ? l.at("profileID") : (l.contains("profileId") ? l.at("profileId") : Json(nullptr))},
            };
            for (const char* k : {"defringePurpleAmount", "defringePurpleHue", "defringeGreenAmount", "defringeGreenHue"}) {
                if (l.contains(k)) {
                    std::string pk = k;
                    pk[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(pk[0])));
                    lc[pk] = l.at(k);
                }
            }
            winSettings["Lens"] = std::move(lc);
        }
        if (inSettings.contains("geometry") && inSettings.at("geometry").is_object()) {
            const Json& g = inSettings.at("geometry");
            winSettings["Geometry"] = {
                {"CropX", g.value("cropX", 0.0)},
                {"CropY", g.value("cropY", 0.0)},
                {"CropWidth", g.value("cropWidth", 1.0)},
                {"CropHeight", g.value("cropHeight", 1.0)},
                {"QuarterTurns", g.value("quarterTurns", 0)},
                {"FlipHorizontal", g.value("flipHorizontal", false)},
                {"FlipVertical", g.value("flipVertical", false)},
                {"StraightenDegrees", g.value("straightenDegrees", 0.0)},
                {"PerspectiveHorizontal", g.value("perspectiveHorizontal", 0.0)},
                {"PerspectiveVertical", g.value("perspectiveVertical", 0.0)},
            };
        }
        if (inSettings.contains("hsl") && inSettings.at("hsl").is_object()) {
            const Json& h = inSettings.at("hsl");
            if (h.contains("hue") && h.at("hue").is_array() && h.at("hue").size() == 8 &&
                h.contains("saturation") && h.at("saturation").is_array() && h.at("saturation").size() == 8 &&
                h.contains("lightness") && h.at("lightness").is_array() && h.at("lightness").size() == 8) {
                Json arr = Json::array();
                for (const auto& v : h.at("hue")) arr.push_back(v);
                for (const auto& v : h.at("saturation")) arr.push_back(v);
                for (const auto& v : h.at("lightness")) arr.push_back(v);
                winSettings["Hsl"] = {{"Values", std::move(arr)}};
            }
        }
        if (inSettings.contains("toneCurveConfig")) winSettings["Curve"] = inSettings.at("toneCurveConfig");
        if (inSettings.contains("colorGrading") && inSettings.at("colorGrading").is_object()) {
            const Json& cg = inSettings.at("colorGrading");
            auto convW = [](const Json& w) {
                Json out = {{"Hue", w.value("hue", 0.0)}, {"Saturation", w.value("saturation", 0.0)}};
                if (w.contains("luminance") && w.at("luminance") != 0.0) out["Luminance"] = w.at("luminance");
                return out;
            };
            Json cgOut = Json::object();
            if (cg.contains("shadows")) cgOut["Shadows"] = convW(cg.at("shadows"));
            if (cg.contains("midtones")) cgOut["Midtones"] = convW(cg.at("midtones"));
            if (cg.contains("highlights")) cgOut["Highlights"] = convW(cg.at("highlights"));
            if (cg.contains("global")) cgOut["Global"] = convW(cg.at("global"));
            if (cg.contains("blending")) cgOut["Blending"] = cg.at("blending");
            if (cg.contains("balance")) cgOut["Balance"] = cg.at("balance");
            winSettings["ColorGrading"] = std::move(cgOut);
        }
        if (inSettings.contains("cameraCalibration")) winSettings["CameraCalibration"] = inSettings.at("cameraCalibration");
        if (inSettings.contains("pointColor")) winSettings["PointColor"] = inSettings.at("pointColor");
        if (inSettings.contains("selectiveColor")) winSettings["SelectiveColor"] = inSettings.at("selectiveColor");
        if (inSettings.contains("bwMixer")) winSettings["BwMixer"] = inSettings.at("bwMixer");
        if (inSettings.contains("sharpenV2")) winSettings["SharpenV2"] = inSettings.at("sharpenV2");
        if (inSettings.contains("filmOptics")) winSettings["FilmOptics"] = inSettings.at("filmOptics");
        if (inSettings.contains("opticalDiffusion")) winSettings["OpticalDiffusion"] = inSettings.at("opticalDiffusion");
        if (inSettings.contains("filmEmulsion")) winSettings["FilmEmulsion"] = inSettings.at("filmEmulsion");
        if (inSettings.contains("localMasks") && !inSettings.at("localMasks").is_null()) {
            winSettings["LocalMasks"] = inSettings.at("localMasks");
        }
        if (inSettings.contains("spotHeal") && !inSettings.at("spotHeal").is_null()) {
            winSettings["SpotHeal"] = inSettings.at("spotHeal");
        }
        if (inSettings.contains("schemaVersion") && !inSettings.at("schemaVersion").is_null()) {
            winSettings["SchemaVersion"] = inSettings.at("schemaVersion");
        }
        if (inSettings.contains("hdr")) winSettings["HDR"] = inSettings.at("hdr");
    }

    return Json{
        {"Identity", std::move(winId)},
        {"Settings", std::move(winSettings)},
        {"Look", std::move(lookVal)},
    };
}

void stripKnownWave2UnknownSettings(Json& unknownSlices, bool isWindows) {
    if (!unknownSlices.is_object() || !unknownSlices.contains("settings") ||
        !unknownSlices.at("settings").is_object()) {
        return;
    }
    Json& unkSettings = unknownSlices.at("settings");
    if (isWindows) {
        unkSettings.erase("LocalMasks");
        unkSettings.erase("SpotHeal");
        unkSettings.erase("SchemaVersion");
        unkSettings.erase("InputProfile");
    } else {
        unkSettings.erase("localMasks");
        unkSettings.erase("spotHeal");
        unkSettings.erase("schemaVersion");
        unkSettings.erase("inputProfile");
    }
    if (unkSettings.empty()) {
        unknownSlices.erase("settings");
    }
}

void mergeUnknownSlices(Json& dst, const Json& src) {
    if (!src.is_object()) return;
    for (const auto& kv : src.items()) {
        if ((kv.key() == "settings" || kv.key() == "record") &&
            kv.value().is_object() &&
            dst.contains(kv.key()) &&
            dst.at(kv.key()).is_object()) {
            Json& dstSub = dst.at(kv.key());
            for (const auto& subKv : kv.value().items()) {
                dstSub[subKv.key()] = subKv.value();
            }
        } else {
            dst[kv.key()] = kv.value();
        }
    }
}

std::string encodeHexLower(const std::string& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string sanitizeUtf8StringField(const std::string& s) {
    if (isValidUtf8Strict(s) && s.find('\0') == std::string::npos) {
        return s;
    }
    std::string noNul;
    noNul.reserve(s.size());
    for (unsigned char b : s) {
        if (b == 0) {
            noNul.append("\xEF\xBF\xBD");
        } else {
            noNul.push_back(static_cast<char>(b));
        }
    }
    const std::string dumped = Json(noNul).dump(-1, ' ', false, Json::error_handler_t::replace);
    try {
        return Json::parse(dumped).get<std::string>();
    } catch (...) {
        return "hex:" + encodeHexLower(s);
    }
}

std::string safeRawUnusableBlobForJson(const std::string& rawBytes) {
    if (isValidUtf8Strict(rawBytes) && rawBytes.find('\0') == std::string::npos) {
        return rawBytes;
    }
    return "hex:" + encodeHexLower(rawBytes);
}

std::string dumpSafeJson(const Json& j) {
    return j.dump(-1, ' ', false, Json::error_handler_t::replace);
}

bool hasInvalidSnapshotText(const std::string& s) {
    return !isValidUtf8Strict(s) || s.find('\0') != std::string::npos;
}

void validateSnapshotHdrBlock(const Json& hdr) {
    if (!hdr.is_object() || hdr.empty()) {
        throw StoreError(2, "invalid_argument", "HDR snapshot requires a non-empty hdr object");
    }
    if (hdr.contains("mode")) {
        if (!hdr.at("mode").is_string() || hdr.at("mode").get<std::string>() != "hdr") {
            throw StoreError(2, "invalid_argument", "HDR snapshot hdr.mode must be 'hdr'");
        }
    } else {
        bool hasAnyHdrBlock = false;
        for (const char* k : {"rendition", "tone", "color", "detail", "look", "camera_development", "cameraDevelopment"}) {
            if (hdr.contains(k) && hdr.at(k).is_object()) {
                hasAnyHdrBlock = true;
                break;
            }
        }
        if (!hasAnyHdrBlock) {
            throw StoreError(2, "invalid_argument", "HDR snapshot hdr object missing mode or valid HDR block");
        }
    }
    for (const char* objKey : {"tone", "color", "rendition", "effects", "detail", "look",
                               "camera_development", "cameraDevelopment", "geometry"}) {
        if (hdr.contains(objKey) && !hdr.at(objKey).is_object()) {
            throw StoreError(2, "invalid_argument", std::string("HDR snapshot hdr.") + objKey + " must be an object");
        }
    }
    if (hdr.contains("hdr_processing_version")) {
        int64_t hv = 0;
        if (!isStrictIntJson(hdr.at("hdr_processing_version"), hv) || hv < 1 || hv > 10) {
            throw StoreError(2, "invalid_argument", "HDR snapshot hdr_processing_version must be 1..10");
        }
    }
    if (hdr.contains("record_version")) {
        int64_t rv = 0;
        if (!isStrictIntJson(hdr.at("record_version"), rv) || rv < 1) {
            throw StoreError(2, "invalid_argument", "HDR snapshot record_version must be >= 1");
        }
    }
    auto checkRange = [&](const char* k, double lo, double hi) {
        if (!hdr.contains(k)) return;
        if (!isFiniteNumberJson(hdr.at(k))) {
            throw StoreError(2, "invalid_argument", std::string("HDR snapshot hdr.") + k + " must be a finite number");
        }
        const double v = hdr.at(k).get<double>();
        if (v < lo || v > hi) {
            throw StoreError(2, "invalid_argument", std::string("HDR snapshot hdr.") + k + " out of range");
        }
    };
    checkRange("exposure_ev", -4.0, 4.0);
    checkRange("relative_temperature", 2000.0, 50000.0);
    checkRange("relative_tint", -150.0, 150.0);
    for (const char* k : {"contrast", "highlights", "shadows", "saturation"}) {
        checkRange(k, -100.0, 100.0);
    }
}

Json canonicalizeAndValidateSnapshotPayload(const Json& rawPayload, const std::string& rendition, bool isIos) {
    if (rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }
    if (!rawPayload.is_object()) {
        throw StoreError(2, "invalid_argument", "Snapshot payload must be a JSON object");
    }

    Json canonical;
    if (rawPayload.contains("Settings")) {
        if (!rawPayload.at("Settings").is_object() || !isSupportedWindowsSettings(rawPayload.at("Settings"))) {
            throw StoreError(2, "invalid_argument", "Unsupported or invalid Windows snapshot settings");
        }
        const Json& winSettings = rawPayload.at("Settings");
        if (winSettings.contains("SchemaVersion") && !winSettings.at("SchemaVersion").is_null()) {
            int64_t sv = 0;
            if (!isStrictIntJson(winSettings.at("SchemaVersion"), sv) || sv < 1 || sv > 23) {
                throw StoreError(2, "invalid_argument", "Snapshot SchemaVersion must be an integer in 1..23");
            }
        }
        if (rawPayload.contains("Look") && !rawPayload.at("Look").is_null() && !rawPayload.at("Look").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot Look must be a string or null");
        }
        canonical = canonicalizeWindowsRecord(rawPayload).first;
    } else {
        const Json* statePtr = &rawPayload;
        if (rawPayload.contains("state")) {
            if (!rawPayload.at("state").is_object()) {
                throw StoreError(2, "invalid_argument", "Snapshot payload.state must be an object");
            }
            statePtr = &rawPayload.at("state");
        }
        if (!statePtr->contains("settings") || !statePtr->at("settings").is_object()) {
            throw StoreError(2, "invalid_argument", "Snapshot payload must contain a settings object");
        }
        if (statePtr->contains("filmID") && !statePtr->at("filmID").is_null() && !statePtr->at("filmID").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot filmID must be a string or null");
        }
        if (statePtr->contains("masterRecipeID") && !statePtr->at("masterRecipeID").is_null() && !statePtr->at("masterRecipeID").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot masterRecipeID must be a string or null");
        }
        const Json& inSettings = statePtr->at("settings");
        if (!isSupportedMacOrIosSettings(inSettings)) {
            throw StoreError(2, "invalid_argument", "Unsupported or invalid snapshot settings");
        }
        if (inSettings.contains("schemaVersion") && !inSettings.at("schemaVersion").is_null()) {
            int64_t sv = 0;
            if (!isStrictIntJson(inSettings.at("schemaVersion"), sv) || sv < 1 || sv > 23) {
                throw StoreError(2, "invalid_argument", "Snapshot settings.schemaVersion must be an integer in 1..23");
            }
        }
        canonical = canonicalizeAppleState(*statePtr, isIos).first;
    }

    if (!canonical.is_object() || !canonical.contains("settings") || !canonical.at("settings").is_object()) {
        throw StoreError(2, "invalid_argument", "Canonical snapshot payload missing settings object");
    }
    Json& settings = canonical.at("settings");
    if (!isSupportedMacOrIosSettings(settings)) {
        throw StoreError(2, "invalid_argument", "Unsupported canonical snapshot settings");
    }
    if (settings.contains("schemaVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("schemaVersion"), sv) || sv < 1 || sv > 23) {
            throw StoreError(2, "invalid_argument", "Snapshot settings.schemaVersion must be an integer in 1..23");
        }
    }

    if (rendition == "sdr") {
        if (settings.contains("hdr")) {
            const Json& hdrVal = settings.at("hdr");
            if (!hdrVal.is_null() && !hdrVal.is_object()) {
                throw StoreError(2, "invalid_argument", "Invalid hdr field in SDR snapshot payload");
            }
            if (hdrVal.is_object() && hdrVal.contains("mode")) {
                if (!hdrVal.at("mode").is_string()) {
                    throw StoreError(2, "invalid_argument", "Invalid hdr.mode in SDR snapshot payload");
                }
                if (hdrVal.at("mode").get<std::string>() == "hdr") {
                    throw StoreError(2, "invalid_argument", "SDR snapshot cannot contain active hdr.mode == 'hdr'");
                }
            }
            settings.erase("hdr");
        }
    } else {
        if (!settings.contains("hdr") || !settings.at("hdr").is_object()) {
            throw StoreError(2, "invalid_argument", "HDR snapshot requires a valid payload.settings.hdr object");
        }
        validateSnapshotHdrBlock(settings.at("hdr"));
    }

    normalizeNegativeZeroJson(canonical);
    return canonical;
}

bool validateSnapshotRow(
    const std::string& snapshotId,
    const std::string& photoKey,
    const std::string& rowLookupKey,
    const std::string& expectedLookupKey,
    const std::string& rendition,
    const std::string& name,
    int64_t schemaVersion,
    const std::string& payloadJson,
    int64_t createdAt,
    int64_t updatedAt,
    bool isUnusableFlag,
    Json& outParsedPayload,
    std::string& outReason) {
    if (hasInvalidSnapshotText(snapshotId) || !isCanonicalUuidLower(snapshotId)) {
        outReason = "invalid_snapshot_id";
        return false;
    }
    if (photoKey.empty() || hasInvalidSnapshotText(photoKey)) {
        outReason = "invalid_photo_key";
        return false;
    }
    if (hasInvalidSnapshotText(rowLookupKey) || rowLookupKey != expectedLookupKey) {
        outReason = "mismatched_lookup_key";
        return false;
    }
    if (rendition != "sdr" && rendition != "hdr") {
        outReason = "invalid_rendition";
        return false;
    }
    if (name.empty() || hasInvalidSnapshotText(name) || hasControlChars(name)) {
        outReason = "invalid_name";
        return false;
    }
    try {
        if (platform::normalizePresetNameUtf8(name) != name) {
            outReason = "invalid_name";
            return false;
        }
    } catch (const StoreError&) {
        outReason = "invalid_name";
        return false;
    }
    if (schemaVersion < 1) {
        outReason = "invalid_schema_version";
        return false;
    }
    if (createdAt < 0 || updatedAt < createdAt) {
        outReason = "invalid_timestamps";
        return false;
    }
    if (hasInvalidSnapshotText(payloadJson)) {
        outReason = "corrupt_payload_json";
        return false;
    }
    try {
        outParsedPayload = parseStrictJsonObject(payloadJson, 6, "output_io_error");
    } catch (const StoreError&) {
        outReason = "corrupt_payload_json";
        return false;
    }
    if (!outParsedPayload.contains("settings") || !outParsedPayload.at("settings").is_object()) {
        outReason = "corrupt_payload_json";
        return false;
    }
    if (outParsedPayload.contains("filmID") && !outParsedPayload.at("filmID").is_null() &&
        !outParsedPayload.at("filmID").is_string()) {
        outReason = "corrupt_payload_json";
        return false;
    }
    if (outParsedPayload.contains("masterRecipeID") && !outParsedPayload.at("masterRecipeID").is_null() &&
        !outParsedPayload.at("masterRecipeID").is_string()) {
        outReason = "corrupt_payload_json";
        return false;
    }
    const Json& settings = outParsedPayload.at("settings");
    if (!isSupportedMacOrIosSettings(settings)) {
        outReason = "unsupported_settings";
        return false;
    }
    if (settings.contains("schemaVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("schemaVersion"), sv) || sv < 1 || sv > 23) {
            outReason = "invalid_schema_version";
            return false;
        }
    }
    if (rendition == "sdr") {
        if (settings.contains("hdr") && !settings.at("hdr").is_null()) {
            const Json& hdrVal = settings.at("hdr");
            if (!hdrVal.is_object()) {
                outReason = "invalid_hdr_payload";
                return false;
            }
            if (hdrVal.contains("mode") && (!hdrVal.at("mode").is_string() || hdrVal.at("mode").get<std::string>() == "hdr")) {
                outReason = "invalid_hdr_payload";
                return false;
            }
        }
    } else {
        if (!settings.contains("hdr") || !settings.at("hdr").is_object()) {
            outReason = "invalid_hdr_payload";
            return false;
        }
        try {
            validateSnapshotHdrBlock(settings.at("hdr"));
        } catch (const StoreError&) {
            outReason = "invalid_hdr_payload";
            return false;
        }
    }
    if (isUnusableFlag) {
        outReason = "quarantined";
        return false;
    }
    return true;
}

Json snapshotEntryToJson(
    const std::string& snapshotId,
    const std::string& photoKey,
    const std::string& rendition,
    const std::string& name,
    int64_t schemaVersion,
    const Json& payload,
    int64_t createdAt,
    int64_t updatedAt) {
    return Json{
        {"snapshot_id", snapshotId},
        {"photo_key", photoKey},
        {"rendition", rendition},
        {"name", name},
        {"schema_version", schemaVersion},
        {"payload", payload},
        {"created_at", createdAt},
        {"updated_at", updatedAt},
    };
}

} // namespace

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

// ---------------------------------------------------------------------------
// EditStoreSqlite Implementation
// ---------------------------------------------------------------------------

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::open(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    // Validate controlled paths & initialize/migrate both stores cleanly.
    {
        std::lock_guard<std::mutex> lk(store->editsMutex_);
        ScopedFileLock fileLock(store->editsLockPath_);
        store->ensureEditsOpenLocked(true);
    }
    {
        std::lock_guard<std::mutex> lk(store->presetsMutex_);
        ScopedFileLock fileLock(store->presetsLockPath_);
        store->ensurePresetsOpenLocked(true);
    }
    return store;
}

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::openEditsOnly(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    store->noCkptOnClose_ = true;
    std::lock_guard<std::mutex> lk(store->editsMutex_);
    ScopedFileLock fileLock(store->editsLockPath_);
    store->ensureEditsOpenLocked(true);
    return store;
}

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::openPresetsOnly(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    store->noCkptOnClose_ = true;
    std::lock_guard<std::mutex> lk(store->presetsMutex_);
    ScopedFileLock fileLock(store->presetsLockPath_);
    store->ensurePresetsOpenLocked(true);
    return store;
}

EditStoreSqlite::EditStoreSqlite(std::filesystem::path dataDir, StorePlatform platform)
    : dataDir_(std::move(dataDir)), platform_(platform) {
#if defined(_WIN32)
    const char* editsLockName = "edits.json.lock";
    const char* presetsLockName = "presets.json.lock";
#else
    const char* editsLockName = ".edits.lock";
    const char* presetsLockName = ".presets.lock";
#endif
    editsDbPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db");
    editsLockPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", editsLockName);
    editsNotifyPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", ".edits.notify");
    editsJsonPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", "edits.json");
    editsPropsPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", "edits.properties");

    presetsDbPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db");
    presetsLockPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", presetsLockName);
    presetsNotifyPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", ".presets.notify");
    presetsJsonPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", "presets.json");
}

EditStoreSqlite::~EditStoreSqlite() {
    auto closeDbWithLock = [&](std::mutex& mtx, sqlite3*& dbHandle, const std::filesystem::path& lockPath, const std::filesystem::path& dbPath) {
        std::lock_guard<std::mutex> lk(mtx);
        if (!dbHandle) return;
        std::optional<ScopedFileLock> fileLock;
        try {
            if (!lockPath.empty() && !dbPath.empty()) {
                std::error_code ec;
                const auto parent = dbPath.parent_path();
                const auto parentSt = std::filesystem::symlink_status(parent, ec);
                if (!ec && std::filesystem::exists(parentSt) && !std::filesystem::is_symlink(parentSt) &&
                    std::filesystem::is_directory(parentSt)) {
                    fileLock.emplace(lockPath);
                }
            }
        } catch (...) {
            fileLock.reset();
        }
        sqlite3_close_v2(dbHandle);
        dbHandle = nullptr;
    };
    closeDbWithLock(editsMutex_, editsDb_, editsLockPath_, editsDbPath_);
    closeDbWithLock(presetsMutex_, presetsDb_, presetsLockPath_, presetsDbPath_);
}

std::string EditStoreSqlite::makeLookupKey(const std::string& photoKey, StorePlatform platform, bool forceIgnoreCase) {
    if (forceIgnoreCase || platform == StorePlatform::Windows) {
        return asciiLower(photoKey);
    }
    return photoKey;
}

void EditStoreSqlite::validateEditsControlledPathsLocked() const {
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db-wal");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db-shm");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db-journal");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", ".edits.notify");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.json");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.properties");
}

void EditStoreSqlite::validatePresetsControlledPathsLocked() const {
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db-wal");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db-shm");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db-journal");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", ".presets.notify");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.json");
}

void EditStoreSqlite::quarantineDbFilesLocked(
    const std::filesystem::path& dbPath,
    sqlite3*& dbHandle,
    std::string& outQuarantinedName) {
    if (dbHandle) {
        sqlite3_close_v2(dbHandle);
        dbHandle = nullptr;
    }
    const std::string ts = utcTimestampCompact();
    const std::string base = platform::pathToUtf8(dbPath.filename()) + ".corrupt-" + ts;
    const std::filesystem::path parent = dbPath.parent_path();
    std::filesystem::path target = parent / platform::pathFromUtf8(base);
    int suffix = 1;
    std::error_code ec;
    while (std::filesystem::exists(std::filesystem::symlink_status(target, ec)) && !ec) {
        target = parent / platform::pathFromUtf8(base + "-" + std::to_string(suffix++));
    }
    if (std::filesystem::exists(dbPath, ec)) {
        std::filesystem::rename(dbPath, target, ec);
        if (ec) {
            throw StoreError(6, "output_io_error", "Cannot quarantine corrupt DB: " + ec.message());
        }
    }
    for (const char* sidecar : {"-wal", "-shm"}) {
        const std::filesystem::path srcSidecar = platform::pathFromUtf8(platform::pathToUtf8(dbPath) + sidecar);
        if (std::filesystem::exists(srcSidecar, ec)) {
            const std::filesystem::path dstSidecar = platform::pathFromUtf8(platform::pathToUtf8(target) + sidecar);
            std::filesystem::rename(srcSidecar, dstSidecar, ec);
        }
    }
    outQuarantinedName = platform::pathToUtf8(target.filename());
}

void EditStoreSqlite::ensureEditsOpenLocked(bool allowMigrate) {
    validateEditsControlledPathsLocked();
    if (editsDb_) {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(editsDbPath_.parent_path(), ec);
    if (ec) {
        throw StoreError(6, "output_io_error", "Cannot create Edits directory: " + ec.message());
    }

    bool existedBeforeOpen = std::filesystem::exists(editsDbPath_, ec);
    const uintmax_t preSize = existedBeforeOpen ? std::filesystem::file_size(editsDbPath_, ec) : 0;
    if (existedBeforeOpen && (preSize < 100 || !hasSqliteHeader100(editsDbPath_))) {
        quarantineDbFilesLocked(editsDbPath_, editsDb_, lastSummary_.quarantinedEditsPath);
        existedBeforeOpen = false;
    }

    bool schemaReady = false;
    auto openAndValidate = [&]() -> bool {
        schemaReady = false;
        const std::string utf8Path = platform::pathToUtf8(editsDbPath_);
        const int rc = sqlite3_open_v2(
            utf8Path.c_str(),
            &editsDb_,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            nullptr);
        if (rc != SQLITE_OK || !editsDb_) {
            return false;
        }
        try {
            if (noCkptOnClose_) {
                sqlite3_db_config(editsDb_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
            }
            execSql(editsDb_, "PRAGMA busy_timeout=5000;");
            execSql(editsDb_, "PRAGMA foreign_keys=ON;");
            if (existedBeforeOpen) {
                int totalTables = 0;
                {
                    SqliteStmt stAll(editsDb_, "SELECT count(*) FROM sqlite_master WHERE type='table';");
                    if (stAll.stepRow(editsDb_)) totalTables = stAll.colInt(0);
                }
                if (totalTables > 0) {
                    SqliteStmt stReq(editsDb_,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' "
                        "AND name IN ('store_meta','edit_records','processing_migrations');");
                    if (!stReq.stepRow(editsDb_) || stReq.colInt(0) != 3) {
                        return false;
                    }
                    const std::string schemaVer = getMetaValue(editsDb_, "schema_version");
                    if (schemaVer != "1" && schemaVer != "2") {
                        return false;
                    }
                    SqliteStmt stSnap(editsDb_,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_snapshots';");
                    const bool hasSnapshotsTable = stSnap.stepRow(editsDb_) && stSnap.colInt(0) == 1;
                    schemaReady = (schemaVer == "2") && hasSnapshotsTable;
                }
            }
            bool alreadyWal = false;
            if (existedBeforeOpen) {
                SqliteStmt jm(editsDb_, "PRAGMA journal_mode;");
                if (jm.stepRow(editsDb_)) {
                    alreadyWal = (asciiLower(jm.colText(0)) == "wal");
                }
            }
            if (!alreadyWal) {
                execSql(editsDb_, "PRAGMA journal_mode=WAL;");
            }
            execSql(editsDb_, "PRAGMA synchronous=NORMAL;");
            return true;
        } catch (const StoreError&) {
            return false;
        }
    };

    if (!openAndValidate()) {
        quarantineDbFilesLocked(editsDbPath_, editsDb_, lastSummary_.quarantinedEditsPath);
        existedBeforeOpen = false;
        if (!openAndValidate()) {
            throw StoreError(6, "output_io_error", "Failed to initialize edits.db after quarantine");
        }
    }

    if (schemaReady && (!allowMigrate || getMetaValue(editsDb_, "legacy_migrated") == "1")) {
        return;
    }

    SqliteTx tx(editsDb_);
    execSql(editsDb_,
        "CREATE TABLE IF NOT EXISTS store_meta ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS edit_records ("
        "  photo_key TEXT PRIMARY KEY,"
        "  lookup_key TEXT NOT NULL,"
        "  platform_kind TEXT NOT NULL,"
        "  identity_json TEXT NOT NULL DEFAULT '{}',"
        "  canonical_state_json TEXT NOT NULL DEFAULT '{}',"
        "  unknown_slices_json TEXT NOT NULL DEFAULT '{}',"
        "  raw_unusable_blob TEXT,"
        "  is_unusable INTEGER NOT NULL DEFAULT 0,"
        "  deleted_tombstone INTEGER NOT NULL DEFAULT 0,"
        "  updated_at_ms INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_edit_records_lookup ON edit_records(lookup_key);"
        "CREATE TABLE IF NOT EXISTS processing_migrations ("
        "  photo_key TEXT PRIMARY KEY,"
        "  lookup_key TEXT NOT NULL,"
        "  migration_json TEXT NOT NULL"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_processing_migrations_lookup ON processing_migrations(lookup_key);"
        "CREATE TABLE IF NOT EXISTS edit_snapshots ("
        "  snapshot_id TEXT PRIMARY KEY,"
        "  photo_key TEXT NOT NULL,"
        "  lookup_key TEXT NOT NULL,"
        "  rendition TEXT NOT NULL CHECK (rendition IN ('sdr', 'hdr')),"
        "  name TEXT NOT NULL,"
        "  schema_version INTEGER NOT NULL,"
        "  payload_json TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  is_unusable INTEGER NOT NULL DEFAULT 0,"
        "  raw_unusable_blob TEXT"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_edit_snapshots_photo_rendition "
        "  ON edit_snapshots(lookup_key, rendition, created_at ASC, snapshot_id ASC);"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_edit_snapshots_unique_name "
        "  ON edit_snapshots(lookup_key, rendition, name) "
        "  WHERE is_unusable = 0;");

    const std::string prevSchemaVer = getMetaValue(editsDb_, "schema_version");
    const bool upgradedFromV1 = (prevSchemaVer == "1");
    if (prevSchemaVer.empty() || prevSchemaVer == "1") {
        setMetaValue(editsDb_, "schema_version", "2");
    }
    if (getMetaValue(editsDb_, "notify_seq").empty()) {
        setMetaValue(editsDb_, "notify_seq", "0");
    }

    std::optional<uint64_t> migratedSeq;
    if (allowMigrate && getMetaValue(editsDb_, "legacy_migrated") != "1") {
        migrateLegacyEditsInTxLocked();
        migratedSeq = bumpNotifySeqInTxLocked(editsDb_);
    } else if (upgradedFromV1) {
        migratedSeq = bumpNotifySeqInTxLocked(editsDb_);
    }
    tx.commit();
    if (migratedSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *migratedSeq);
    }
}

void EditStoreSqlite::ensurePresetsOpenLocked(bool allowMigrate) {
    validatePresetsControlledPathsLocked();
    if (presetsDb_) {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(presetsDbPath_.parent_path(), ec);
    if (ec) {
        throw StoreError(6, "output_io_error", "Cannot create Presets directory: " + ec.message());
    }

    bool existedBeforeOpen = std::filesystem::exists(presetsDbPath_, ec);
    const uintmax_t preSize = existedBeforeOpen ? std::filesystem::file_size(presetsDbPath_, ec) : 0;
    if (existedBeforeOpen && (preSize < 100 || !hasSqliteHeader100(presetsDbPath_))) {
        quarantineDbFilesLocked(presetsDbPath_, presetsDb_, lastSummary_.quarantinedPresetsPath);
        existedBeforeOpen = false;
    }

    bool schemaReady = false;
    auto openAndValidate = [&]() -> bool {
        schemaReady = false;
        const std::string utf8Path = platform::pathToUtf8(presetsDbPath_);
        const int rc = sqlite3_open_v2(
            utf8Path.c_str(),
            &presetsDb_,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            nullptr);
        if (rc != SQLITE_OK || !presetsDb_) {
            return false;
        }
        try {
            if (noCkptOnClose_) {
                sqlite3_db_config(presetsDb_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
            }
            execSql(presetsDb_, "PRAGMA busy_timeout=5000;");
            execSql(presetsDb_, "PRAGMA foreign_keys=ON;");
            if (existedBeforeOpen) {
                int totalTables = 0;
                {
                    SqliteStmt stAll(presetsDb_, "SELECT count(*) FROM sqlite_master WHERE type='table';");
                    if (stAll.stepRow(presetsDb_)) totalTables = stAll.colInt(0);
                }
                if (totalTables > 0) {
                    SqliteStmt stReq(presetsDb_,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' "
                        "AND name IN ('store_meta','presets','retired_preset_ids');");
                    if (!stReq.stepRow(presetsDb_) || stReq.colInt(0) != 3) {
                        return false;
                    }
                    schemaReady = (getMetaValue(presetsDb_, "registry_version") == "1");
                }
            }
            bool alreadyWal = false;
            if (existedBeforeOpen) {
                SqliteStmt jm(presetsDb_, "PRAGMA journal_mode;");
                if (jm.stepRow(presetsDb_)) {
                    alreadyWal = (asciiLower(jm.colText(0)) == "wal");
                }
            }
            if (!alreadyWal) {
                execSql(presetsDb_, "PRAGMA journal_mode=WAL;");
            }
            execSql(presetsDb_, "PRAGMA synchronous=NORMAL;");
            return true;
        } catch (const StoreError&) {
            return false;
        }
    };

    if (!openAndValidate()) {
        quarantineDbFilesLocked(presetsDbPath_, presetsDb_, lastSummary_.quarantinedPresetsPath);
        existedBeforeOpen = false;
        if (!openAndValidate()) {
            throw StoreError(6, "output_io_error", "Failed to initialize presets.db after quarantine");
        }
    }

    if (schemaReady && (!allowMigrate || getMetaValue(presetsDb_, "legacy_migrated") == "1")) {
        return;
    }

    SqliteTx tx(presetsDb_);
    execSql(presetsDb_,
        "CREATE TABLE IF NOT EXISTS store_meta ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS presets ("
        "  id TEXT PRIMARY KEY,"
        "  name TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  payload_json TEXT NOT NULL,"
        "  is_unusable INTEGER NOT NULL DEFAULT 0,"
        "  raw_unusable_json TEXT"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_presets_name ON presets(name);"
        "CREATE INDEX IF NOT EXISTS idx_presets_unusable_name ON presets(is_unusable, name);"
        "CREATE TABLE IF NOT EXISTS retired_preset_ids ("
        "  id TEXT PRIMARY KEY"
        ");");

    if (getMetaValue(presetsDb_, "registry_version").empty()) {
        setMetaValue(presetsDb_, "registry_version", "1");
    }
    if (getMetaValue(presetsDb_, "notify_seq").empty()) {
        setMetaValue(presetsDb_, "notify_seq", "0");
    }

    std::optional<uint64_t> migratedSeq;
    if (allowMigrate && getMetaValue(presetsDb_, "legacy_migrated") != "1") {
        migrateLegacyPresetsInTxLocked();
        migratedSeq = bumpNotifySeqInTxLocked(presetsDb_);
    }
    tx.commit();
    if (migratedSeq.has_value()) {
        writeNotifyFileLocked(presetsNotifyPath_, *migratedSeq);
    }
}

uint64_t EditStoreSqlite::bumpNotifySeqInTxLocked(sqlite3* db) {
    const std::string curStr = getMetaValue(db, "notify_seq", "0");
    uint64_t nextSeq = 1;
    try {
        nextSeq = std::stoull(curStr) + 1;
    } catch (...) {
        nextSeq = 1;
    }
    setMetaValue(db, "notify_seq", std::to_string(nextSeq));
    const std::string pragmaSql = "PRAGMA user_version=" + std::to_string(static_cast<int64_t>(nextSeq & 0x7FFFFFFFULL)) + ";";
    execSql(db, pragmaSql.c_str());
    return nextSeq;
}

void EditStoreSqlite::writeNotifyFileLocked(const std::filesystem::path& notifyPath, uint64_t seq) {
    platform::atomicWriteBytesFast(notifyPath, std::to_string(seq) + "\n");
}

void EditStoreSqlite::executeWithEditsCorruptRecoveryLocked(const std::function<void()>& fn) {
    ensureEditsOpenLocked(true);
    try {
        fn();
    } catch (const SqliteCorruptError&) {
        quarantineDbFilesLocked(editsDbPath_, editsDb_, lastSummary_.quarantinedEditsPath);
        ensureEditsOpenLocked(true);
        fn();
    }
}

void EditStoreSqlite::executeWithPresetsCorruptRecoveryLocked(const std::function<void()>& fn) {
    ensurePresetsOpenLocked(true);
    try {
        fn();
    } catch (const SqliteCorruptError&) {
        quarantineDbFilesLocked(presetsDbPath_, presetsDb_, lastSummary_.quarantinedPresetsPath);
        ensurePresetsOpenLocked(true);
        fn();
    }
}

void EditStoreSqlite::migrateLegacyEditsInTxLocked() {
    std::error_code ec;
    const bool hasJson = std::filesystem::exists(editsJsonPath_, ec);
    const bool hasProps = !hasJson && std::filesystem::exists(editsPropsPath_, ec);
    if (!hasJson && !hasProps) {
        setMetaValue(editsDb_, "legacy_migrated", "1");
        return;
    }

    SqliteStmt insertEditStmt(editsDb_,
        "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
        "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
        "deleted_tombstone, updated_at_ms) "
        "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
        "ON CONFLICT(photo_key) DO UPDATE SET "
        "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
        "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
        "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=excluded.raw_unusable_blob, "
        "is_unusable=excluded.is_unusable, deleted_tombstone=excluded.deleted_tombstone, "
        "updated_at_ms=excluded.updated_at_ms;");

    auto insertEditRow = [&](const std::string& photoKey,
                             const std::string& lookupKey,
                             const std::string& platformKind,
                             const std::string& identityJson,
                             const std::string& canonicalStateJson,
                             const std::string& unknownSlicesJson,
                             const std::optional<std::string>& rawUnusableBlob,
                             bool isUnusable,
                             bool deletedTombstone,
                             int64_t updatedAtMs) {
        insertEditStmt.reset();
        insertEditStmt.bindText(1, photoKey);
        insertEditStmt.bindText(2, lookupKey);
        insertEditStmt.bindText(3, platformKind);
        insertEditStmt.bindText(4, identityJson);
        insertEditStmt.bindText(5, canonicalStateJson);
        insertEditStmt.bindText(6, unknownSlicesJson);
        if (rawUnusableBlob.has_value()) insertEditStmt.bindText(7, *rawUnusableBlob);
        else insertEditStmt.bindNull(7);
        insertEditStmt.bindInt(8, isUnusable ? 1 : 0);
        insertEditStmt.bindInt(9, deletedTombstone ? 1 : 0);
        insertEditStmt.bindInt64(10, updatedAtMs);
        insertEditStmt.stepDone(editsDb_);
    };

    SqliteStmt insertMigStmt(editsDb_,
        "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) "
        "VALUES(?1, ?2, ?3) "
        "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");

    auto insertMigrationRow = [&](const std::string& photoKey, const std::string& lookupKey, const std::string& migJson) {
        insertMigStmt.reset();
        insertMigStmt.bindText(1, photoKey);
        insertMigStmt.bindText(2, lookupKey);
        insertMigStmt.bindText(3, migJson);
        insertMigStmt.stepDone(editsDb_);
    };

    if (hasJson) {
        const std::string rawBytes = platform::readFileBytes(editsJsonPath_, 6, "output_io_error");
        StrictJsonScanner scanner(rawBytes);
        const JsonNode rootNode = scanner.scanRoot();
        if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Unsupported or corrupt edits.json");
        }

        const JsonNode* winVerNode = nullptr;
        const JsonNode* winRecordsNode = nullptr;
        const JsonNode* winReceiptsNode = nullptr;
        const JsonNode* appleVerNode = nullptr;
        const JsonNode* appleRecordsNode = nullptr;
        const JsonNode* appleMigNode = nullptr;
        const JsonNode* iosDeletedNode = nullptr;
        const JsonNode* iosRevisionsNode = nullptr;
        std::map<std::string, std::string> unknownRootSlices;

        for (const auto& [k, child] : rootNode.members) {
            if (k == "Version") winVerNode = &child;
            else if (k == "Records") winRecordsNode = &child;
            else if (k == "MigrationReceipts") winReceiptsNode = &child;
            else if (k == "version") appleVerNode = &child;
            else if (k == "records") appleRecordsNode = &child;
            else if (k == "processingMigrations") appleMigNode = &child;
            else if (k == "deleted") iosDeletedNode = &child;
            else if (k == "revisions") iosRevisionsNode = &child;
            else {
                std::string slice = rawBytes.substr(child.start, child.end - child.start);
                if (!child.nestedDuplicateKey) {
                    try {
                        Json sj = Json::parse(slice);
                        normalizeNegativeZeroJson(sj);
                        slice = dumpCompactJson(sj);
                    } catch (...) {
                    }
                }
                unknownRootSlices[k] = std::move(slice);
            }
        }

        const bool isWindowsSchema = (winVerNode != nullptr || winRecordsNode != nullptr || winReceiptsNode != nullptr);
        if (isWindowsSchema) {
            if (!isVersionOneLiteral(winVerNode) || winRecordsNode == nullptr ||
                winRecordsNode->kind != JsonNode::Kind::Object || winRecordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt Windows edits.json");
            }
            if (!unknownRootSlices.empty()) {
                setMetaValue(editsDb_, "root_unknown_json", encodeRawMapSorted(unknownRootSlices));
            }
            std::unordered_set<std::string> seenLower;
            for (const auto& [k, child] : winRecordsNode->members) {
                const std::string lk = asciiLower(k);
                if (!seenLower.insert(lk).second) {
                    throw StoreError(6, "output_io_error", "Duplicate case-insensitive key in Windows edits.json Records");
                }
                const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
                bool usable = false;
                Json identityJson = Json::object();
                Json canonicalState = Json::object();
                Json unknownSlices = Json::object();
                if (child.kind == JsonNode::Kind::Object && !child.nestedDuplicateKey) {
                    try {
                        Json recObj = Json::parse(rawSlice);
                        if (recObj.is_object() &&
                            (!recObj.contains("Settings") || isSupportedWindowsSettings(recObj.at("Settings")))) {
                            if (recObj.contains("Identity") && recObj.at("Identity").is_object()) {
                                identityJson = recObj.at("Identity");
                                normalizeNegativeZeroJson(identityJson);
                            }
                            auto [canon, unk] = canonicalizeWindowsRecord(recObj);
                            canonicalState = std::move(canon);
                            unknownSlices = std::move(unk);
                            unknownSlices["raw_bridge_slice"] = rawSlice;
                            usable = true;
                        }
                    } catch (const std::exception&) {
                        usable = false;
                    }
                }
                if (usable) {
                    insertEditRow(k, lk, "windows", dumpCompactJson(identityJson),
                                  dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                                  std::nullopt, false, false, 0);
                } else {
                    insertEditRow(k, lk, "windows", "{}", "{}", "{}", rawSlice, true, false, 0);
                }
                ++lastSummary_.migratedEditCount;
            }
            if (winReceiptsNode != nullptr && winReceiptsNode->kind != JsonNode::Kind::Null) {
                if (winReceiptsNode->kind != JsonNode::Kind::Object || winReceiptsNode->ownDuplicateKey) {
                    throw StoreError(6, "output_io_error", "Corrupt Windows MigrationReceipts");
                }
                std::unordered_set<std::string> migSeenLower;
                for (const auto& [k, child] : winReceiptsNode->members) {
                    const std::string lk = asciiLower(k);
                    if (!migSeenLower.insert(lk).second) {
                        throw StoreError(6, "output_io_error", "Duplicate case-insensitive key in MigrationReceipts");
                    }
                    const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
                    std::string normalizedMig = rawSlice;
                    try {
                        Json mj = Json::parse(rawSlice);
                        if (mj.is_object()) {
                            if (!mj.contains("policyVersion")) mj["policyVersion"] = 1;
                            if (!mj.contains("targetVersion")) mj["targetVersion"] = 3;
                            normalizedMig = dumpCompactJson(mj);
                        }
                    } catch (...) {
                    }
                    insertMigrationRow(k, lk, normalizedMig);
                    ++lastSummary_.migratedMigrationCount;
                }
            }
            lastSummary_.editsSourceKind = "windows_json";
        } else {
            // Apple schema: macOS or iOS
            bool isIos = (iosDeletedNode != nullptr || iosRevisionsNode != nullptr || platform_ == StorePlatform::IOS);
            if (appleRecordsNode == nullptr || appleRecordsNode->kind != JsonNode::Kind::Object || appleRecordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt Apple edits.json");
            }
            // Inspect first valid record object to disambiguate Mac ({identity, state}) vs iOS (flat PhotoEditState)
            for (const auto& [k, child] : appleRecordsNode->members) {
                (void)k;
                if (child.kind == JsonNode::Kind::Object) {
                    bool hasState = false;
                    bool hasIdentity = false;
                    bool hasSettings = false;
                    for (const auto& [mk, mv] : child.members) {
                        (void)mv;
                        if (mk == "state") hasState = true;
                        else if (mk == "identity") hasIdentity = true;
                        else if (mk == "settings") hasSettings = true;
                    }
                    if (hasState && hasIdentity) { isIos = false; break; }
                    if (hasSettings && !hasState) { isIos = true; break; }
                }
            }
            if (!isIos && !isVersionOneLiteral(appleVerNode)) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt macOS edits.json version");
            }
            if (isIos && appleVerNode != nullptr && appleVerNode->kind != JsonNode::Kind::Null &&
                !isVersionOneLiteral(appleVerNode)) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt iOS edits.json version");
            }

            if (!unknownRootSlices.empty()) {
                setMetaValue(editsDb_, "root_unknown_json", encodeRawMapSorted(unknownRootSlices));
            }

            std::unordered_set<std::string> presentKeys;
            for (const auto& [k, child] : appleRecordsNode->members) {
                presentKeys.insert(k);
                const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
                bool usable = false;
                Json identityJson = Json::object();
                Json canonicalState = Json::object();
                Json unknownSlices = Json::object();
                int64_t updatedAtMs = 0;

                if (child.kind == JsonNode::Kind::Object && !child.nestedDuplicateKey) {
                    try {
                        Json recObj = Json::parse(rawSlice);
                        if (!isIos) {
                            if (recObj.contains("state") && recObj.at("state").is_object()) {
                                const Json& st = recObj.at("state");
                                if (!st.contains("settings") || isSupportedMacOrIosSettings(st.at("settings"))) {
                                    if (recObj.contains("identity") && recObj.at("identity").is_object()) {
                                        identityJson = recObj.at("identity");
                                        normalizeNegativeZeroJson(identityJson);
                                    }
                                    auto [canon, unk] = canonicalizeAppleState(st, false);
                                    canonicalState = std::move(canon);
                                    unknownSlices = std::move(unk);
                                    for (const auto& rkv : recObj.items()) {
                                        if (rkv.key() != "identity" && rkv.key() != "state") {
                                            Json wVal = rkv.value();
                                            normalizeNegativeZeroJson(wVal);
                                            unknownSlices["wrapper_" + rkv.key()] = std::move(wVal);
                                        }
                                    }
                                    unknownSlices["raw_bridge_slice"] = rawSlice;
                                    updatedAtMs = parseUpdatedAtMs(st).value_or(0);
                                    usable = true;
                                }
                            }
                        } else {
                            if (!recObj.contains("settings") || isSupportedMacOrIosSettings(recObj.at("settings"))) {
                                auto [canon, unk] = canonicalizeAppleState(recObj, true);
                                canonicalState = std::move(canon);
                                unknownSlices = std::move(unk);
                                unknownSlices["raw_bridge_slice"] = rawSlice;
                                updatedAtMs = parseUpdatedAtMs(recObj).value_or(0);
                                usable = true;
                            }
                        }
                    } catch (const std::exception&) {
                        usable = false;
                    }
                }

                if (usable) {
                    insertEditRow(k, k, isIos ? "ios" : "macos", dumpCompactJson(identityJson),
                                  dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                                  std::nullopt, false, false, updatedAtMs);
                } else {
                    insertEditRow(k, k, isIos ? "ios" : "macos", "{}", "{}", "{}", rawSlice, true, false, 0);
                }
                ++lastSummary_.migratedEditCount;
            }

            if (isIos) {
                std::unordered_set<std::string> tombstones;
                if (iosDeletedNode != nullptr && iosDeletedNode->kind != JsonNode::Kind::Null) {
                    if (iosDeletedNode->kind != JsonNode::Kind::Array) {
                        throw StoreError(6, "output_io_error", "Corrupt iOS deleted array");
                    }
                    for (const auto& item : iosDeletedNode->items) {
                        if (item.kind != JsonNode::Kind::String || item.stringVal.empty()) {
                            throw StoreError(6, "output_io_error", "Corrupt iOS deleted tombstone entry");
                        }
                        tombstones.insert(item.stringVal);
                    }
                }
                if (iosRevisionsNode != nullptr && iosRevisionsNode->kind != JsonNode::Kind::Null) {
                    if (iosRevisionsNode->kind != JsonNode::Kind::Object || iosRevisionsNode->ownDuplicateKey) {
                        throw StoreError(6, "output_io_error", "Corrupt iOS revisions object");
                    }
                    for (const auto& [rk, rv] : iosRevisionsNode->members) {
                        if (rv.kind != JsonNode::Kind::String || rv.stringVal.empty()) {
                            throw StoreError(6, "output_io_error", "Corrupt iOS revision entry");
                        }
                        if (!presentKeys.count(rk)) {
                            tombstones.insert(rk);
                        }
                    }
                }
                for (const auto& tk : tombstones) {
                    if (!presentKeys.count(tk)) {
                        insertEditRow(tk, tk, "ios", "{}", "{}", "{}", std::nullopt, false, true, 0);
                        ++lastSummary_.migratedTombstoneCount;
                    }
                }
            }

            if (appleMigNode != nullptr && appleMigNode->kind != JsonNode::Kind::Null) {
                if (appleMigNode->kind != JsonNode::Kind::Object || appleMigNode->ownDuplicateKey) {
                    throw StoreError(6, "output_io_error", "Corrupt Apple processingMigrations");
                }
                for (const auto& [k, child] : appleMigNode->members) {
                    insertMigrationRow(k, k, rawBytes.substr(child.start, child.end - child.start));
                    ++lastSummary_.migratedMigrationCount;
                }
            }
            lastSummary_.editsSourceKind = isIos ? "ios_json" : "macos_json";
        }

        setMetaValue(editsDb_, "legacy_source_kind", lastSummary_.editsSourceKind);
        setMetaValue(editsDb_, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
        uint64_t migratedJsonSize = 0;
        const std::string migratedStat = readFileStatSignature(editsJsonPath_, migratedJsonSize);
        if (!migratedStat.empty()) {
            setMetaValue(editsDb_, "bridge_json_stat", migratedStat);
        }
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsJsonPath_) + ".bak"));
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsJsonPath_) + ".migrated"));
        lastSummary_.editsMigrated = true;
    } else if (hasProps) {
        const std::string rawBytes = platform::readFileBytes(editsPropsPath_, 6, "output_io_error");
        const auto parsedProps = parseJavaPropertiesLatin1(rawBytes);

        if (auto it = parsedProps.entries.find("format.version"); it != parsedProps.entries.end()) {
            if (it->second != "1") {
                throw StoreError(6, "output_io_error", "Unsupported Android edits.properties format.version");
            }
        }

        std::map<std::string, std::unordered_map<std::string, std::string>> recordsByPhoto;
        std::unordered_set<std::string> unusablePhotoKeys;
        std::map<std::string, std::string> migrationsByPhoto;

        for (const auto& [k, v] : parsedProps.entries) {
            if (k == "format.version") {
                continue;
            }
            if (k.rfind("revision.", 0) == 0) {
                if (k.size() <= std::strlen("revision.")) {
                    throw StoreError(6, "output_io_error", "Invalid revision key in edits.properties");
                }
                continue;
            }
            if (k.rfind("migration.", 0) == 0) {
                const std::string encodedId = k.substr(std::strlen("migration."));
                if (encodedId.empty() || encodedId.find('.') != std::string::npos) {
                    throw StoreError(6, "output_io_error", "Invalid migration key in edits.properties");
                }
                std::string photoKey;
                if (!decodeBase64UrlNoPad(encodedId, photoKey) || !isValidUtf8Strict(photoKey) ||
                    photoKey.empty() || encodeBase64UrlNoPad(photoKey) != encodedId) {
                    throw StoreError(6, "output_io_error", "Invalid base64url identity in migration key");
                }
                migrationsByPhoto[photoKey] = v;
                continue;
            }
            if (k.rfind("record.", 0) == 0) {
                const std::string rest = k.substr(std::strlen("record."));
                const size_t dot = rest.find('.');
                if (dot == std::string::npos || dot == 0 || dot + 1 >= rest.size()) {
                    throw StoreError(6, "output_io_error", "Invalid record key in edits.properties");
                }
                const std::string encodedId = rest.substr(0, dot);
                const std::string suffix = rest.substr(dot + 1);
                std::string photoKey;
                if (!decodeBase64UrlNoPad(encodedId, photoKey) || !isValidUtf8Strict(photoKey) ||
                    photoKey.empty() || encodeBase64UrlNoPad(photoKey) != encodedId) {
                    throw StoreError(6, "output_io_error", "Invalid base64url identity in record key");
                }
                recordsByPhoto[photoKey][suffix] = v;
            }
        }

        for (const auto& [k, v] : parsedProps.malformedEntries) {
            if (k.rfind("record.", 0) == 0) {
                const std::string rest = k.substr(std::strlen("record."));
                const size_t dot = rest.find('.');
                if (dot != std::string::npos && dot > 0 && dot + 1 < rest.size()) {
                    const std::string encodedId = rest.substr(0, dot);
                    const std::string suffix = rest.substr(dot + 1);
                    std::string photoKey;
                    if (decodeBase64UrlNoPad(encodedId, photoKey) && isValidUtf8Strict(photoKey) &&
                        !photoKey.empty() && encodeBase64UrlNoPad(photoKey) == encodedId) {
                        unusablePhotoKeys.insert(photoKey);
                        recordsByPhoto[photoKey][suffix] = v;
                    }
                }
            }
        }

        static const std::unordered_set<std::string> kAllowedSuffixes = {
            "values", "film", "recipe", "lens", "geometry", "processing"
        };
        for (const auto& [photoKey, fields] : recordsByPhoto) {
            bool usable = (unusablePhotoKeys.count(photoKey) == 0);
            Json canonicalState;
            Json unknownSlices;
            if (usable) {
                try {
                    for (const auto& kv : fields) {
                        if (kAllowedSuffixes.find(kv.first) == kAllowedSuffixes.end()) {
                            throw StoreError(6, "output_io_error", "Unknown record suffix: " + kv.first);
                        }
                    }
                    auto [canon, unk] = canonicalizeAndroidPropertiesRecord(fields);
                    canonicalState = std::move(canon);
                    unknownSlices = std::move(unk);
                } catch (const std::exception&) {
                    usable = false;
                }
            }

            if (usable) {
                insertEditRow(photoKey, photoKey, "android", "{}",
                              dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                              std::nullopt, false, false, 0);
            } else {
                Json rawProps = Json::object();
                for (const auto& kv : fields) rawProps[kv.first] = kv.second;
                insertEditRow(photoKey, photoKey, "android", "{}", "{}", "{}",
                              dumpCompactJson(rawProps), true, false, 0);
            }
            ++lastSummary_.migratedEditCount;
        }

        for (const auto& [photoKey, migJson] : migrationsByPhoto) {
            insertMigrationRow(photoKey, photoKey, migJson);
            ++lastSummary_.migratedMigrationCount;
        }

        lastSummary_.editsSourceKind = "android_properties";
        setMetaValue(editsDb_, "legacy_source_kind", lastSummary_.editsSourceKind);
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsPropsPath_) + ".bak"));
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsPropsPath_) + ".migrated"));
        lastSummary_.editsMigrated = true;
    }

    setMetaValue(editsDb_, "legacy_migrated", "1");
}

void EditStoreSqlite::migrateLegacyPresetsInTxLocked() {
    std::error_code ec;
    if (!std::filesystem::exists(presetsJsonPath_, ec)) {
        setMetaValue(presetsDb_, "legacy_migrated", "1");
        return;
    }

    const std::string rawBytes = platform::readFileBytes(presetsJsonPath_, 6, "output_io_error");
    StrictJsonScanner scanner(rawBytes);
    const JsonNode rootNode = scanner.scanRoot();
    if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt presets.json");
    }
    const JsonNode* rvNode = nullptr;
    const JsonNode* presetsNode = nullptr;
    const JsonNode* retiredNode = nullptr;
    for (const auto& [k, child] : rootNode.members) {
        if (k == "registry_version") rvNode = &child;
        else if (k == "presets") presetsNode = &child;
        else if (k == "retired_ids") retiredNode = &child;
        else throw StoreError(6, "output_io_error", "Corrupt presets.json root keys");
    }
    if (rvNode == nullptr || presetsNode == nullptr ||
        !isVersionOneLiteral(rvNode) || presetsNode->kind != JsonNode::Kind::Array) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt presets.json");
    }

    std::unordered_set<std::string> retiredSet;
    if (retiredNode != nullptr) {
        if (retiredNode->kind != JsonNode::Kind::Array) {
            throw StoreError(6, "output_io_error", "Corrupt presets.json retired_ids");
        }
        for (const auto& item : retiredNode->items) {
            if (item.kind != JsonNode::Kind::String || !isCanonicalUuidLower(item.stringVal)) {
                throw StoreError(6, "output_io_error", "Corrupt presets.json retired_ids");
            }
            if (!retiredSet.insert(item.stringVal).second) {
                throw StoreError(6, "output_io_error", "Duplicate entries in presets.json retired_ids");
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
            st.bindText(1, item.stringVal);
            st.stepDone(presetsDb_);
            ++lastSummary_.migratedRetiredPresetCount;
        }
    }

    std::unordered_set<std::string> seenIds;
    std::unordered_set<std::string> seenNames;
    int unusableSeq = 0;

    for (const auto& element : presetsNode->items) {
        const std::string rawSlice = rawBytes.substr(element.start, element.end - element.start);
        std::optional<std::string> entryId;
        std::optional<std::string> entryName;
        if (element.kind == JsonNode::Kind::Object) {
            for (const auto& [mk, mv] : element.members) {
                if (mk == "id" && mv.kind == JsonNode::Kind::String && !entryId.has_value()) {
                    entryId = mv.stringVal;
                } else if (mk == "name" && mv.kind == JsonNode::Kind::String && !entryName.has_value()) {
                    entryName = mv.stringVal;
                }
            }
        }
        bool parsedOk = false;
        Json parsedEntry;
        if (element.kind == JsonNode::Kind::Object && !element.nestedDuplicateKey &&
            timestampsAreIntegers(element)) {
            try {
                parsedEntry = Json::parse(rawSlice);
                parsedOk = isCanonicalPresetEntry(parsedEntry);
            } catch (const std::exception&) {
                parsedOk = false;
            }
        }
        if (parsedOk) {
            const std::string idStr = parsedEntry.at("id").get<std::string>();
            const std::string nameStr = parsedEntry.at("name").get<std::string>();
            if (!seenIds.insert(idStr).second || !seenNames.insert(nameStr).second || retiredSet.count(idStr)) {
                throw StoreError(6, "output_io_error", "Corrupt presets.json identity collision");
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL);");
            st.bindText(1, idStr);
            st.bindText(2, nameStr);
            st.bindInt64(3, parsedEntry.at("created_at").get<int64_t>());
            st.bindInt64(4, parsedEntry.at("updated_at").get<int64_t>());
            st.bindText(5, dumpCompactJson(parsedEntry.at("payload")));
            st.stepDone(presetsDb_);
        } else {
            std::string rowId = (entryId.has_value() && !entryId->empty() && seenIds.insert(*entryId).second)
                ? *entryId
                : ("__unusable__:" + std::to_string(unusableSeq++));
            std::string normName;
            if (entryName.has_value()) {
                try {
                    normName = platform::normalizePresetNameUtf8(*entryName);
                } catch (const StoreError&) {
                    normName.clear();
                }
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, 0, 0, '{}', 1, ?3);");
            st.bindText(1, rowId);
            st.bindText(2, normName);
            st.bindText(3, rawSlice);
            st.stepDone(presetsDb_);
        }
        ++lastSummary_.migratedPresetCount;
    }

    setMetaValue(presetsDb_, "legacy_migrated", "1");
    setMetaValue(presetsDb_, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(presetsJsonPath_) + ".bak"));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(presetsJsonPath_) + ".migrated"));
    lastSummary_.presetsMigrated = true;
}

StoreMigrationSummary EditStoreSqlite::migrateLegacy() {
    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            SqliteStmt qc(editsDb_, "PRAGMA quick_check(1);");
            if (!qc.stepRow(editsDb_) || qc.colText(0) != "ok") {
                throw SqliteCorruptError("edits.db failed integrity check");
            }
            if (getMetaValue(editsDb_, "legacy_migrated") != "1") {
                SqliteTx tx(editsDb_);
                migrateLegacyEditsInTxLocked();
                const uint64_t seq = bumpNotifySeqInTxLocked(editsDb_);
                tx.commit();
                writeNotifyFileLocked(editsNotifyPath_, seq);
            }
        });
    }
    {
        std::lock_guard<std::mutex> lk(presetsMutex_);
        ScopedFileLock fileLock(presetsLockPath_);
        executeWithPresetsCorruptRecoveryLocked([&]() {
            SqliteStmt qc(presetsDb_, "PRAGMA quick_check(1);");
            if (!qc.stepRow(presetsDb_) || qc.colText(0) != "ok") {
                throw SqliteCorruptError("presets.db failed integrity check");
            }
            if (getMetaValue(presetsDb_, "legacy_migrated") != "1") {
                SqliteTx tx(presetsDb_);
                migrateLegacyPresetsInTxLocked();
                const uint64_t seq = bumpNotifySeqInTxLocked(presetsDb_);
                tx.commit();
                writeNotifyFileLocked(presetsNotifyPath_, seq);
            }
        });
    }
    return lastSummary_;
}

uint64_t EditStoreSqlite::notifySequence(StoreDomain domain) {
    if (domain == StoreDomain::Edits) {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        uint64_t out = 0;
        executeWithEditsCorruptRecoveryLocked([&]() {
            const std::string s = getMetaValue(editsDb_, "notify_seq", "0");
            out = std::stoull(s);
        });
        return out;
    }
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);
    uint64_t out = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        const std::string s = getMetaValue(presetsDb_, "notify_seq", "0");
        out = std::stoull(s);
    });
    return out;
}

void EditStoreSqlite::upsertEdit(const std::string& photoKey, const std::string& recordJson) {
    requireValidPhotoKey(photoKey);
    Json input = parseStrictJsonObject(recordJson, 2, "invalid_argument");
    normalizeNegativeZeroJson(input);

    Json identityJson = Json::object();
    Json canonicalState = Json::object();
    Json unknownSlices = Json::object();
    std::string platKind = "canonical";
    int64_t updatedAtMs = platform::currentUnixMillis();

    if (input.contains("identity") && input.at("identity").is_object()) {
        identityJson = input.at("identity");
    } else if (input.contains("Identity") && input.at("Identity").is_object()) {
        identityJson = input.at("Identity");
    }
    if (input.contains("unknown_slices") && input.at("unknown_slices").is_object()) {
        unknownSlices = input.at("unknown_slices");
    }
    if (input.contains("updated_at_ms") && input.at("updated_at_ms").is_number_integer()) {
        updatedAtMs = input.at("updated_at_ms").get<int64_t>();
    }

    if (input.contains("Settings") && input.at("Settings").is_object()) {
        auto [canon, unk] = canonicalizeWindowsRecord(input);
        canonicalState = std::move(canon);
        stripKnownWave2UnknownSettings(unknownSlices, true);
        mergeUnknownSlices(unknownSlices, unk);
        platKind = "windows";
    } else if (input.contains("state") && input.at("state").is_object()) {
        auto [canon, unk] = canonicalizeAppleState(input.at("state"), platform_ == StorePlatform::IOS);
        canonicalState = std::move(canon);
        for (const auto& kv : input.items()) {
            if (kv.key() != "identity" && kv.key() != "state" && kv.key() != "unknown_slices" && kv.key() != "updated_at_ms") {
                unk["record_" + kv.key()] = kv.value();
            }
        }
        stripKnownWave2UnknownSettings(unknownSlices, false);
        mergeUnknownSlices(unknownSlices, unk);
        platKind = (platform_ == StorePlatform::IOS) ? "ios" : "macos";
        if (auto u = parseUpdatedAtMs(input.at("state")); u.has_value()) updatedAtMs = *u;
    } else if (input.contains("settings") && input.at("settings").is_object()) {
        auto [canon, unk] = canonicalizeAppleState(input, platform_ == StorePlatform::IOS);
        canonicalState = std::move(canon);
        stripKnownWave2UnknownSettings(unknownSlices, false);
        mergeUnknownSlices(unknownSlices, unk);
        if (auto u = parseUpdatedAtMs(input); u.has_value()) updatedAtMs = *u;
    } else {
        canonicalState = input;
        stripKnownWave2UnknownSettings(unknownSlices, platform_ == StorePlatform::Windows);
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    const std::string idStr = dumpCompactJson(identityJson);
    const std::string stateStr = dumpCompactJson(canonicalState);
    const std::string unkStr = dumpCompactJson(unknownSlices);

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        if (platform_ == StorePlatform::Windows) {
            SqliteStmt findSt(editsDb_, "SELECT photo_key FROM edit_records WHERE lookup_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            if (findSt.stepRow(editsDb_)) {
                effectiveKey = findSt.colText(0);
            }
        }
        SqliteStmt st(editsDb_,
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
            "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
            "deleted_tombstone, updated_at_ms) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, NULL, 0, 0, ?7) "
            "ON CONFLICT(photo_key) DO UPDATE SET "
            "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
            "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
            "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=NULL, "
            "is_unusable=0, deleted_tombstone=0, updated_at_ms=excluded.updated_at_ms;");
        st.bindText(1, effectiveKey);
        st.bindText(2, lookupKey);
        st.bindText(3, platKind);
        st.bindText(4, idStr);
        st.bindText(5, stateStr);
        st.bindText(6, unkStr);
        st.bindInt64(7, updatedAtMs);
        st.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

bool EditStoreSqlite::getEdit(const std::string& photoKey, bool includeTombstone, EditRecordEntry& outEntry) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool found = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const bool winMode = (platform_ == StorePlatform::Windows);
        const char* sql = winMode
            ? "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms "
              "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
            : "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms "
              "FROM edit_records WHERE photo_key = ?1 LIMIT 1;";
        SqliteStmt st(editsDb_, sql);
        st.bindText(1, winMode ? asciiLower(photoKey) : photoKey);
        if (!st.stepRow(editsDb_)) {
            found = false;
            return;
        }
        const bool tombstone = st.colInt(7) != 0;
        if (tombstone && !includeTombstone) {
            found = false;
            return;
        }
        outEntry.photoKey = st.colText(0);
        outEntry.platformKind = st.colText(1);
        outEntry.identityJson = st.colText(2);
        outEntry.canonicalStateJson = st.colText(3);
        outEntry.unknownSlicesJson = st.colText(4);
        outEntry.rawUnusableBlob = st.colIsNull(5) ? "" : st.colText(5);
        outEntry.isUnusable = st.colInt(6) != 0;
        outEntry.deletedTombstone = tombstone;
        outEntry.updatedAtMs = st.colInt64(8);
        found = true;
    });
    return found;
}

bool EditStoreSqlite::deleteEdit(const std::string& photoKey, bool writeTombstone, bool clearMigration) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    bool existed = false;
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        existed = false;
        seq = 0;
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        {
            SqliteStmt findSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "SELECT photo_key FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            existed = findSt.stepRow(editsDb_);
            if (existed) {
                effectiveKey = findSt.colText(0);
            }
        }
        if (writeTombstone) {
            SqliteStmt st(editsDb_,
                "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
                "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
                "deleted_tombstone, updated_at_ms) "
                "VALUES(?1, ?2, ?3, '{}', '{}', '{}', NULL, 0, 1, ?4) "
                "ON CONFLICT(photo_key) DO UPDATE SET "
                "lookup_key=excluded.lookup_key, deleted_tombstone=1, is_unusable=0, "
                "raw_unusable_blob=NULL, updated_at_ms=excluded.updated_at_ms;");
            st.bindText(1, effectiveKey);
            st.bindText(2, lookupKey);
            st.bindText(3, platform_ == StorePlatform::IOS ? "ios" : (platform_ == StorePlatform::Windows ? "windows" : "canonical"));
            st.bindInt64(4, platform::currentUnixMillis());
            st.stepDone(editsDb_);
        } else if (existed) {
            SqliteStmt delSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "DELETE FROM edit_records WHERE lookup_key = ?1;"
                    : "DELETE FROM edit_records WHERE photo_key = ?1;");
            delSt.bindText(1, lookupKey);
            delSt.stepDone(editsDb_);
        }
        if (clearMigration) {
            SqliteStmt migDel(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                    : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
            migDel.bindText(1, lookupKey);
            migDel.stepDone(editsDb_);
        }
        if (existed || writeTombstone || clearMigration) {
            seq = bumpNotifySeqInTxLocked(editsDb_);
        }
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return existed;
}

std::string EditStoreSqlite::listEditsJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        Json keys = Json::array();
        Json deleted = Json::array();
        Json unusable = Json::array();

        SqliteStmt st(editsDb_,
            "SELECT photo_key, is_unusable, deleted_tombstone FROM edit_records ORDER BY photo_key ASC;");
        while (st.stepRow(editsDb_)) {
            const std::string pk = st.colText(0);
            if (st.colInt(2) != 0) deleted.push_back(pk);
            else if (st.colInt(1) != 0) unusable.push_back(pk);
            else keys.push_back(pk);
        }
        out = dumpCompactJson(Json{
            {"keys", std::move(keys)},
            {"deleted", std::move(deleted)},
            {"unusable", std::move(unusable)},
        });
    });
    return out;
}

std::string EditStoreSqlite::exportEditsSnapshotJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        Json records = Json::object();
        Json deleted = Json::array();
        Json unusable = Json::object();
        Json migrations = Json::object();

        {
            SqliteStmt st(editsDb_,
                "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
                "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms "
                "FROM edit_records ORDER BY photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                const std::string pk = st.colText(0);
                if (st.colInt(7) != 0) {
                    deleted.push_back(pk);
                } else if (st.colInt(6) != 0) {
                    unusable[pk] = st.colText(5);
                } else {
                    records[pk] = {
                        {"platform_kind", st.colText(1)},
                        {"identity", Json::parse(st.colText(2))},
                        {"state", Json::parse(st.colText(3))},
                        {"unknown_slices", Json::parse(st.colText(4))},
                        {"updated_at_ms", st.colInt64(8)},
                    };
                }
            }
        }
        {
            SqliteStmt st(editsDb_, "SELECT photo_key, migration_json FROM processing_migrations ORDER BY photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                migrations[st.colText(0)] = Json::parse(st.colText(1));
            }
        }

        Json rootUnknown = Json::object();
        const std::string unkStr = getMetaValue(editsDb_, "root_unknown_json");
        if (!unkStr.empty()) {
            try {
                rootUnknown = Json::parse(unkStr);
                normalizeNegativeZeroJson(rootUnknown);
            } catch (...) {}
        }

        int64_t snapshotCount = 0;
        {
            SqliteStmt stSnap(editsDb_, "SELECT count(*) FROM edit_snapshots;");
            if (stSnap.stepRow(editsDb_)) {
                snapshotCount = stSnap.colInt64(0);
            }
        }

        out = dumpCompactJson(Json{
            {"schema_version", 1},
            {"notify_seq", std::stoull(getMetaValue(editsDb_, "notify_seq", "0"))},
            {"snapshot_count", snapshotCount},
            {"records", std::move(records)},
            {"deleted", std::move(deleted)},
            {"unusable", std::move(unusable)},
            {"processing_migrations", std::move(migrations)},
            {"root_unknown", std::move(rootUnknown)},
        });
    });
    return out;
}

void EditStoreSqlite::upsertProcessingMigration(const std::string& photoKey, const std::string& migrationJson) {
    requireValidPhotoKey(photoKey);
    (void)parseStrictJsonObject(migrationJson, 2, "invalid_argument");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        seq = 0;
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        if (platform_ == StorePlatform::Windows) {
            SqliteStmt findSt(editsDb_, "SELECT photo_key FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            if (findSt.stepRow(editsDb_)) {
                effectiveKey = findSt.colText(0);
            }
        }
        SqliteStmt st(editsDb_,
            "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) VALUES(?1, ?2, ?3) "
            "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");
        st.bindText(1, effectiveKey);
        st.bindText(2, lookupKey);
        st.bindText(3, migrationJson);
        st.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

bool EditStoreSqlite::getProcessingMigration(const std::string& photoKey, std::string& outMigrationJson) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool found = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const bool winMode = (platform_ == StorePlatform::Windows);
        SqliteStmt st(editsDb_,
            winMode
                ? "SELECT migration_json FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;"
                : "SELECT migration_json FROM processing_migrations WHERE photo_key = ?1 LIMIT 1;");
        st.bindText(1, winMode ? asciiLower(photoKey) : photoKey);
        if (!st.stepRow(editsDb_)) {
            found = false;
            return;
        }
        outMigrationJson = st.colText(0);
        found = true;
    });
    return found;
}

std::string EditStoreSqlite::createEditSnapshotJson(const std::string& requestJson, const PresetCallbacks& callbacks) {
    const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");

    if (!req.contains("photo_key") || !req.at("photo_key").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires nonempty string 'photo_key'");
    }
    const std::string photoKey = req.at("photo_key").get<std::string>();
    requireValidPhotoKey(photoKey);

    if (!req.contains("rendition") || !req.at("rendition").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires string 'rendition' ('sdr' or 'hdr')");
    }
    const std::string rendition = req.at("rendition").get<std::string>();
    if (rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }

    if (!req.contains("name") || !req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires string 'name'");
    }
    const std::string rawName = req.at("name").get<std::string>();
    const std::string normalizedName = platform::normalizePresetNameUtf8(rawName);
    if (normalizedName.empty() || hasControlChars(normalizedName)) {
        throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
    }

    Json rawPayload;
    const bool hasPayloadObj = req.contains("payload");
    const bool hasPayloadStr = req.contains("payload_json");
    if (hasPayloadObj == hasPayloadStr) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires exactly one of 'payload' object or 'payload_json' string");
    }
    if (hasPayloadObj) {
        if (!req.at("payload").is_object()) {
            throw StoreError(2, "invalid_argument", "Snapshot 'payload' must be a JSON object");
        }
        rawPayload = req.at("payload");
    } else {
        if (!req.at("payload_json").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot 'payload_json' must be a JSON string");
        }
        rawPayload = parseStrictJsonObject(req.at("payload_json").get<std::string>(), 2, "invalid_argument");
    }

    Json canonicalPayload = canonicalizeAndValidateSnapshotPayload(rawPayload, rendition, platform_ == StorePlatform::IOS);

    int64_t schemaVersion = 0;
    if (req.contains("schema_version") && !req.at("schema_version").is_null()) {
        if (!isStrictIntJson(req.at("schema_version"), schemaVersion) || schemaVersion < 1 || schemaVersion > 23) {
            throw StoreError(2, "invalid_argument", "Snapshot schema_version must be an integer in 1..23");
        }
    } else if (canonicalPayload.at("settings").contains("schemaVersion")) {
        schemaVersion = canonicalPayload.at("settings").at("schemaVersion").get<int64_t>();
    } else {
        schemaVersion = 23;
    }

    std::optional<std::string> requestedId;
    if (req.contains("snapshot_id") && !req.at("snapshot_id").is_null()) {
        if (!req.at("snapshot_id").is_string() || !isCanonicalUuidLower(req.at("snapshot_id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
        }
        requestedId = req.at("snapshot_id").get<std::string>();
    }

    const int64_t defaultNowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
    int64_t createdAt = defaultNowMs;
    if (req.contains("created_at") && !req.at("created_at").is_null()) {
        if (!isStrictIntJson(req.at("created_at"), createdAt) || createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
        }
    } else if (req.contains("created_at_ms") && !req.at("created_at_ms").is_null()) {
        if (!isStrictIntJson(req.at("created_at_ms"), createdAt) || createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at_ms must be a non-negative integer");
        }
    }
    int64_t updatedAt = createdAt;
    if (req.contains("updated_at") && !req.at("updated_at").is_null()) {
        if (!isStrictIntJson(req.at("updated_at"), updatedAt) || updatedAt < createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
        }
    } else if (req.contains("updated_at_ms") && !req.at("updated_at_ms").is_null()) {
        if (!isStrictIntJson(req.at("updated_at_ms"), updatedAt) || updatedAt < createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at_ms must be >= created_at");
        }
    }
    if (createdAt < 0) {
        throw StoreError(2, "invalid_argument", "created_at must be non-negative");
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    const std::string payloadStr = dumpCompactJson(canonicalPayload);

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithEditsCorruptRecoveryLocked([&]() {
        // Enforce unique healthy name within (lookup_key, rendition)
        {
            SqliteStmt dupSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 LIMIT 1;");
            dupSt.bindText(1, lookupKey);
            dupSt.bindText(2, rendition);
            dupSt.bindText(3, normalizedName);
            if (dupSt.stepRow(editsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Snapshot '" + normalizedName + "' already exists for this photo and rendition");
            }
        }

        auto idExists = [&](const std::string& cand) -> bool {
            SqliteStmt idSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
            idSt.bindText(1, cand);
            return idSt.stepRow(editsDb_);
        };

        std::string sid;
        if (requestedId.has_value()) {
            if (idExists(*requestedId)) {
                throw StoreError(2, "invalid_argument", "Snapshot id already exists: " + *requestedId);
            }
            sid = *requestedId;
        } else {
            for (int attempt = 0; attempt < 16; ++attempt) {
                const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
                if (isCanonicalUuidLower(cand) && !idExists(cand)) {
                    sid = cand;
                    break;
                }
            }
            if (sid.empty()) {
                throw StoreError(6, "output_io_error", "Failed to allocate unique snapshot UUID");
            }
        }

        {
            SqliteTx tx(editsDb_);
            SqliteStmt insSt(editsDb_,
                "INSERT INTO edit_snapshots("
                "  snapshot_id, photo_key, lookup_key, rendition, name, schema_version, "
                "  payload_json, created_at, updated_at, is_unusable, raw_unusable_blob"
                ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, NULL);");
            insSt.bindText(1, sid);
            insSt.bindText(2, photoKey);
            insSt.bindText(3, lookupKey);
            insSt.bindText(4, rendition);
            insSt.bindText(5, normalizedName);
            insSt.bindInt64(6, schemaVersion);
            insSt.bindText(7, payloadStr);
            insSt.bindInt64(8, createdAt);
            insSt.bindInt64(9, updatedAt);
            insSt.stepDone(editsDb_);
            seq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(snapshotEntryToJson(
            sid, photoKey, rendition, normalizedName, schemaVersion, canonicalPayload, createdAt, updatedAt));
    });

    writeNotifyFileLocked(editsNotifyPath_, seq);
    return outJson;
}

std::string EditStoreSqlite::listEditSnapshotsJson(const std::string& photoKey, const std::string& rendition) {
    requireValidPhotoKey(photoKey);
    if (!rendition.empty() && rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition filter must be 'sdr', 'hdr', or empty");
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::optional<uint64_t> quarantineSeq;
    std::string outJson;
    executeWithEditsCorruptRecoveryLocked([&]() {
        quarantineSeq.reset();
        Json healthy = Json::array();
        Json quarantined = Json::array();

        struct PendingQuarantine {
            int64_t rowid = 0;
            std::string rawBlob;
        };
        std::vector<PendingQuarantine> toQuarantine;

        const char* sql = rendition.empty()
            ? "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
              "created_at, updated_at, is_unusable, raw_unusable_blob "
              "FROM edit_snapshots WHERE lookup_key = ?1 ORDER BY created_at ASC, snapshot_id ASC;"
            : "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
              "created_at, updated_at, is_unusable, raw_unusable_blob "
              "FROM edit_snapshots WHERE lookup_key = ?1 AND rendition = ?2 ORDER BY created_at ASC, snapshot_id ASC;";

        {
            SqliteStmt st(editsDb_, sql);
            st.bindText(1, lookupKey);
            if (!rendition.empty()) {
                st.bindText(2, rendition);
            }
            while (st.stepRow(editsDb_)) {
                const int64_t rowid = st.colInt64(0);
                const std::string sid = st.colText(1);
                const std::string pKey = st.colText(2);
                const std::string lKey = st.colText(3);
                const std::string rend = st.colText(4);
                const std::string name = st.colText(5);
                const int64_t schemaVer = st.colInt64(6);
                const std::string payloadRaw = st.colText(7);
                const int64_t createdAt = st.colInt64(8);
                const int64_t updatedAt = st.colInt64(9);
                const bool isUnusable = st.colInt(10) != 0;
                const bool hasRawBlob = !st.colIsNull(11);
                const std::string existingRawBlob = hasRawBlob ? st.colText(11) : "";
                const std::string expectedLookup = pKey.empty() ? std::string() : makeLookupKey(pKey, platform_);

                Json parsedPayload;
                std::string reason;
                if (validateSnapshotRow(sid, pKey, lKey, expectedLookup, rend, name, schemaVer, payloadRaw,
                                        createdAt, updatedAt, isUnusable, parsedPayload, reason)) {
                    healthy.push_back(snapshotEntryToJson(
                        sid, pKey, rend, name, schemaVer, parsedPayload, createdAt, updatedAt));
                } else {
                    const std::string fallbackBlob = (reason == "corrupt_payload_json")
                        ? payloadRaw
                        : dumpSafeJson(Json{
                            {"reason", reason},
                            {"snapshot_id", sanitizeUtf8StringField(sid)},
                            {"photo_key", sanitizeUtf8StringField(pKey)},
                            {"lookup_key", sanitizeUtf8StringField(lKey)},
                            {"name", sanitizeUtf8StringField(name)},
                            {"schema_version", schemaVer},
                            {"created_at", createdAt},
                            {"updated_at", updatedAt},
                            {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
                        });
                    const std::string effectiveRawBlob = hasRawBlob ? existingRawBlob : fallbackBlob;
                    if (!isUnusable) {
                        toQuarantine.push_back(PendingQuarantine{rowid, fallbackBlob});
                    }
                    quarantined.push_back(Json{
                        {"snapshot_id", sanitizeUtf8StringField(sid)},
                        {"photo_key", sanitizeUtf8StringField(pKey)},
                        {"rendition", sanitizeUtf8StringField(rend)},
                        {"name", sanitizeUtf8StringField(name)},
                        {"reason", reason},
                        {"raw_unusable_blob", safeRawUnusableBlobForJson(effectiveRawBlob)},
                    });
                }
            }
        }

        if (!toQuarantine.empty()) {
            SqliteTx tx(editsDb_);
            SqliteStmt upSt(editsDb_,
                "UPDATE edit_snapshots "
                "SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) "
                "WHERE rowid = ?1;");
            for (const auto& item : toQuarantine) {
                upSt.reset();
                upSt.bindInt64(1, item.rowid);
                upSt.bindText(2, item.rawBlob);
                upSt.stepDone(editsDb_);
            }
            quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }

        outJson = dumpSafeJson(Json{
            {"schema_version", 2},
            {"photo_key", photoKey},
            {"rendition", rendition.empty() ? Json(nullptr) : Json(rendition)},
            {"snapshots", std::move(healthy)},
            {"quarantined", std::move(quarantined)},
        });
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    return outJson;
}

bool EditStoreSqlite::getEditSnapshotJson(const std::string& snapshotId, std::string& outSnapshotJson) {
    if (snapshotId.empty()) {
        throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    }
    requireValidUtf8(snapshotId, "snapshot_id");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool foundHealthy = false;
    bool foundCorrupt = false;
    std::optional<uint64_t> quarantineSeq;

    executeWithEditsCorruptRecoveryLocked([&]() {
        foundHealthy = false;
        foundCorrupt = false;
        quarantineSeq.reset();

        SqliteStmt st(editsDb_,
            "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
            "created_at, updated_at, is_unusable "
            "FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        st.bindText(1, snapshotId);
        if (!st.stepRow(editsDb_)) {
            if (!isCanonicalUuidLower(snapshotId)) {
                throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            }
            return;
        }

        const int64_t rowid = st.colInt64(0);
        const std::string sid = st.colText(1);
        const std::string pKey = st.colText(2);
        const std::string lKey = st.colText(3);
        const std::string rend = st.colText(4);
        const std::string name = st.colText(5);
        const int64_t schemaVer = st.colInt64(6);
        const std::string payloadRaw = st.colText(7);
        const int64_t createdAt = st.colInt64(8);
        const int64_t updatedAt = st.colInt64(9);
        const bool isUnusable = st.colInt(10) != 0;
        const std::string expectedLookup = pKey.empty() ? std::string() : makeLookupKey(pKey, platform_);

        Json parsedPayload;
        std::string reason;
        if (validateSnapshotRow(sid, pKey, lKey, expectedLookup, rend, name, schemaVer, payloadRaw,
                                createdAt, updatedAt, isUnusable, parsedPayload, reason)) {
            outSnapshotJson = dumpCompactJson(snapshotEntryToJson(
                sid, pKey, rend, name, schemaVer, parsedPayload, createdAt, updatedAt));
            foundHealthy = true;
            return;
        }

        if (!isUnusable) {
            const std::string fallbackBlob = (reason == "corrupt_payload_json")
                ? payloadRaw
                : dumpSafeJson(Json{
                    {"reason", reason},
                    {"snapshot_id", sanitizeUtf8StringField(sid)},
                    {"photo_key", sanitizeUtf8StringField(pKey)},
                    {"lookup_key", sanitizeUtf8StringField(lKey)},
                    {"name", sanitizeUtf8StringField(name)},
                    {"schema_version", schemaVer},
                    {"created_at", createdAt},
                    {"updated_at", updatedAt},
                    {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
                });
            SqliteTx tx(editsDb_);
            SqliteStmt upSt(editsDb_,
                "UPDATE edit_snapshots "
                "SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) "
                "WHERE rowid = ?1;");
            upSt.bindInt64(1, rowid);
            upSt.bindText(2, fallbackBlob);
            upSt.stepDone(editsDb_);
            quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
        foundCorrupt = true;
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    if (foundCorrupt) {
        throw StoreError(3, "io_error", "Snapshot is corrupt and quarantined");
    }
    return foundHealthy;
}

std::string EditStoreSqlite::renameEditSnapshotJson(
    const std::string& snapshotId,
    const std::string& newName,
    const PresetCallbacks& callbacks) {
    if (snapshotId.empty()) {
        throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    }
    requireValidUtf8(snapshotId, "snapshot_id");
    const std::string normalizedName = platform::normalizePresetNameUtf8(newName);
    if (normalizedName.empty() || hasControlChars(normalizedName)) {
        throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
    }

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::optional<uint64_t> quarantineSeq;
    bool foundCorrupt = false;
    uint64_t writeSeq = 0;
    std::string outJson;

    executeWithEditsCorruptRecoveryLocked([&]() {
        quarantineSeq.reset();
        foundCorrupt = false;
        writeSeq = 0;

        SqliteStmt st(editsDb_,
            "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
            "created_at, updated_at, is_unusable "
            "FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        st.bindText(1, snapshotId);
        if (!st.stepRow(editsDb_)) {
            if (!isCanonicalUuidLower(snapshotId)) {
                throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            }
            throw StoreError(2, "invalid_argument", "Snapshot not found: " + snapshotId);
        }

        const int64_t rowid = st.colInt64(0);
        const std::string sid = st.colText(1);
        const std::string pKey = st.colText(2);
        const std::string lKey = st.colText(3);
        const std::string rend = st.colText(4);
        const std::string oldName = st.colText(5);
        const int64_t schemaVer = st.colInt64(6);
        const std::string payloadRaw = st.colText(7);
        const int64_t createdAt = st.colInt64(8);
        const int64_t oldUpdatedAt = st.colInt64(9);
        const bool isUnusable = st.colInt(10) != 0;

        const std::string expectedLookup = pKey.empty() ? std::string() : makeLookupKey(pKey, platform_);
        Json parsedPayload;
        std::string reason;
        if (!validateSnapshotRow(sid, pKey, lKey, expectedLookup, rend, oldName, schemaVer, payloadRaw,
                                 createdAt, oldUpdatedAt, isUnusable, parsedPayload, reason)) {
            if (!isUnusable) {
                const std::string fallbackBlob = (reason == "corrupt_payload_json")
                    ? payloadRaw
                    : dumpSafeJson(Json{
                        {"reason", reason},
                        {"snapshot_id", sanitizeUtf8StringField(sid)},
                        {"photo_key", sanitizeUtf8StringField(pKey)},
                        {"lookup_key", sanitizeUtf8StringField(lKey)},
                        {"name", sanitizeUtf8StringField(oldName)},
                        {"schema_version", schemaVer},
                        {"created_at", createdAt},
                        {"updated_at", oldUpdatedAt},
                        {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
                    });
                SqliteTx tx(editsDb_);
                SqliteStmt upSt(editsDb_,
                    "UPDATE edit_snapshots "
                    "SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) "
                    "WHERE rowid = ?1;");
                upSt.bindInt64(1, rowid);
                upSt.bindText(2, fallbackBlob);
                upSt.stepDone(editsDb_);
                quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
                tx.commit();
            }
            foundCorrupt = true;
            return;
        }

        {
            SqliteStmt dupSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 AND snapshot_id != ?4 LIMIT 1;");
            dupSt.bindText(1, lKey);
            dupSt.bindText(2, rend);
            dupSt.bindText(3, normalizedName);
            dupSt.bindText(4, sid);
            if (dupSt.stepRow(editsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Snapshot '" + normalizedName + "' already exists for this photo and rendition");
            }
        }

        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        const int64_t newUpdatedAt = std::max<int64_t>(nowMs, oldUpdatedAt + 1);
        {
            SqliteTx tx(editsDb_);
            SqliteStmt updSt(editsDb_,
                "UPDATE edit_snapshots SET name = ?1, updated_at = ?2 WHERE snapshot_id = ?3;");
            updSt.bindText(1, normalizedName);
            updSt.bindInt64(2, newUpdatedAt);
            updSt.bindText(3, sid);
            updSt.stepDone(editsDb_);
            writeSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(snapshotEntryToJson(
            sid, pKey, rend, normalizedName, schemaVer, parsedPayload, createdAt, newUpdatedAt));
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    if (foundCorrupt) {
        throw StoreError(3, "io_error", "Snapshot is corrupt and quarantined");
    }
    if (writeSeq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, writeSeq);
    }
    return outJson;
}

bool EditStoreSqlite::deleteEditSnapshot(const std::string& snapshotId) {
    if (snapshotId.empty()) {
        throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    }
    requireValidUtf8(snapshotId, "snapshot_id");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool deleted = false;
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        deleted = false;
        seq = 0;
        {
            SqliteStmt findSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
            findSt.bindText(1, snapshotId);
            deleted = findSt.stepRow(editsDb_);
        }
        if (!deleted) {
            if (!isCanonicalUuidLower(snapshotId)) {
                throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            }
            return;
        }
        SqliteTx tx(editsDb_);
        SqliteStmt delSt(editsDb_, "DELETE FROM edit_snapshots WHERE snapshot_id = ?1;");
        delSt.bindText(1, snapshotId);
        delSt.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return deleted;
}

std::string EditStoreSqlite::upsertPresetJson(const std::string& presetJson, const PresetCallbacks& callbacks) {
    const Json req = parseStrictJsonObject(presetJson, 2, "invalid_argument");
    if (!req.contains("name") || !req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires string 'name'");
    }
    if (!req.contains("payload") || !req.at("payload").is_object()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires object 'payload'");
    }
    const std::string normalizedName = platform::normalizePresetNameUtf8(req.at("name").get<std::string>());
    if (normalizedName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset name cannot be empty");
    }
    const bool overwrite = req.value("overwrite", false);
    std::optional<std::string> requestedId;
    if (req.contains("id") && !req.at("id").is_null()) {
        if (!req.at("id").is_string() || !isCanonicalUuidLower(req.at("id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
        }
        requestedId = req.at("id").get<std::string>();
    }

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        // Check normalized name collision against unusable entries (presets.name is NFC-normalized at migration)
        {
            SqliteStmt st(presetsDb_, "SELECT 1 FROM presets WHERE is_unusable = 1 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Preset name conflicts with an unreadable future entry: " + normalizedName);
            }
        }

        // Check existing readable entry by normalized name
        std::optional<std::string> existingId;
        int64_t existingCreatedAt = 0;
        int64_t existingUpdatedAt = 0;
        {
            SqliteStmt st(presetsDb_,
                "SELECT id, created_at, updated_at FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                existingId = st.colText(0);
                existingCreatedAt = st.colInt64(1);
                existingUpdatedAt = st.colInt64(2);
            }
        }

        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        std::string pid;
        std::string action;
        int64_t createdAt = nowMs;
        int64_t updatedAt = nowMs;

        if (existingId.has_value()) {
            if (!overwrite) {
                throw StoreError(2, "invalid_argument",
                    "Preset '" + normalizedName + "' already exists; pass overwrite=true to update");
            }
            pid = *existingId;
            createdAt = existingCreatedAt;
            updatedAt = std::max<int64_t>(nowMs, existingUpdatedAt + 1);
            action = "updated";
        } else {
            auto isIdForbidden = [&](const std::string& cand) -> bool {
                {
                    SqliteStmt rSt(presetsDb_, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
                    rSt.bindText(1, cand);
                    if (rSt.stepRow(presetsDb_)) return true;
                }
                {
                    SqliteStmt pSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
                    pSt.bindText(1, cand);
                    if (pSt.stepRow(presetsDb_)) return true;
                }
                return false;
            };
            if (requestedId.has_value()) {
                if (isIdForbidden(*requestedId)) {
                    throw StoreError(2, "invalid_argument", "Preset id is retired or already in use");
                }
                pid = *requestedId;
            } else {
                for (int attempt = 0; attempt < 16; ++attempt) {
                    const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
                    if (isCanonicalUuidLower(cand) && !isIdForbidden(cand)) {
                        pid = cand;
                        break;
                    }
                }
                if (pid.empty()) {
                    throw StoreError(6, "output_io_error", "Failed to allocate unique preset UUID");
                }
            }
            if (req.contains("created_at")) {
                if (!isStrictIntJson(req.at("created_at"), createdAt) || createdAt < 0) {
                    throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
                }
            }
            if (req.contains("updated_at")) {
                if (!isStrictIntJson(req.at("updated_at"), updatedAt) || updatedAt < createdAt) {
                    throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
                }
            }
            action = "created";
        }

        Json fullEntry = {
            {"id", pid},
            {"name", normalizedName},
            {"created_at", createdAt},
            {"updated_at", updatedAt},
            {"payload", req.at("payload")},
        };
        normalizeNegativeZeroJson(fullEntry);
        if (!isCanonicalPresetEntry(fullEntry)) {
            throw StoreError(2, "invalid_argument", "Preset payload failed canonical validation");
        }

        {
            SqliteTx tx(presetsDb_);
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL) "
                "ON CONFLICT(id) DO UPDATE SET "
                "name=excluded.name, created_at=excluded.created_at, updated_at=excluded.updated_at, "
                "payload_json=excluded.payload_json, is_unusable=0, raw_unusable_json=NULL;");
            st.bindText(1, pid);
            st.bindText(2, normalizedName);
            st.bindInt64(3, createdAt);
            st.bindInt64(4, updatedAt);
            st.bindText(5, dumpCompactJson(fullEntry.at("payload")));
            st.stepDone(presetsDb_);
            seq = bumpNotifySeqInTxLocked(presetsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(Json{
            {"action", action},
            {"id", pid},
            {"name", normalizedName},
            {"created_at", createdAt},
            {"updated_at", updatedAt},
        });
    });
    writeNotifyFileLocked(presetsNotifyPath_, seq);
    return outJson;
}

bool EditStoreSqlite::getPresetJson(const std::string& idOrName, bool byName, std::string& outPresetJson) {
    if (idOrName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset lookup key cannot be empty");
    }
    const std::string key = byName ? platform::normalizePresetNameUtf8(idOrName) : idOrName;
    if (!byName) {
        requireValidUtf8(key, "id");
    }

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    bool found = false;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        SqliteStmt st(presetsDb_,
            byName
                ? "SELECT id, name, created_at, updated_at, payload_json FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;"
                : "SELECT id, name, created_at, updated_at, payload_json FROM presets WHERE is_unusable = 0 AND id = ?1 LIMIT 1;");
        st.bindText(1, key);
        if (!st.stepRow(presetsDb_)) {
            found = false;
            return;
        }

        Json entry = {
            {"id", st.colText(0)},
            {"name", st.colText(1)},
            {"created_at", st.colInt64(2)},
            {"updated_at", st.colInt64(3)},
            {"payload", Json::parse(st.colText(4))},
        };
        outPresetJson = dumpCompactJson(entry);
        found = true;
    });
    return found;
}

std::string EditStoreSqlite::listPresetsJson() {
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    std::string out;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        Json presets = Json::array();
        Json unusable = Json::array();
        Json retired = Json::array();

        {
            SqliteStmt st(presetsDb_,
                "SELECT id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json "
                "FROM presets ORDER BY rowid ASC;");
            while (st.stepRow(presetsDb_)) {
                if (st.colInt(5) != 0) {
                    unusable.push_back(st.colText(6));
                } else {
                    presets.push_back({
                        {"id", st.colText(0)},
                        {"name", st.colText(1)},
                        {"created_at", st.colInt64(2)},
                        {"updated_at", st.colInt64(3)},
                        {"payload", Json::parse(st.colText(4))},
                    });
                }
            }
        }
        {
            SqliteStmt st(presetsDb_, "SELECT id FROM retired_preset_ids ORDER BY id ASC;");
            while (st.stepRow(presetsDb_)) retired.push_back(st.colText(0));
        }

        out = dumpCompactJson(Json{
            {"registry_version", 1},
            {"presets", std::move(presets)},
            {"unusable_raw", std::move(unusable)},
            {"retired_ids", std::move(retired)},
        });
    });
    return out;
}

bool EditStoreSqlite::deletePreset(const std::string& id, bool retireId) {
    if (id.empty()) {
        throw StoreError(2, "invalid_argument", "Preset id cannot be empty");
    }
    requireValidUtf8(id, "id");
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    bool deleted = false;
    uint64_t seq = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        deleted = false;
        seq = 0;
        SqliteTx tx(presetsDb_);
        {
            SqliteStmt findSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
            findSt.bindText(1, id);
            deleted = findSt.stepRow(presetsDb_);
        }
        if (deleted) {
            SqliteStmt delSt(presetsDb_, "DELETE FROM presets WHERE id = ?1;");
            delSt.bindText(1, id);
            delSt.stepDone(presetsDb_);
        }
        if (retireId && isCanonicalUuidLower(id)) {
            SqliteStmt retSt(presetsDb_,
                "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
            retSt.bindText(1, id);
            retSt.stepDone(presetsDb_);
        }
        if (deleted || retireId) {
            seq = bumpNotifySeqInTxLocked(presetsDb_);
        }
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(presetsNotifyPath_, seq);
    }
    return deleted;
}

void EditStoreSqlite::retirePresetId(const std::string& id) {
    if (!isCanonicalUuidLower(id)) {
        throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
    }
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        SqliteTx tx(presetsDb_);
        SqliteStmt st(presetsDb_,
            "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
        st.bindText(1, id);
        st.stepDone(presetsDb_);
        seq = bumpNotifySeqInTxLocked(presetsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(presetsNotifyPath_, seq);
}

// ---------------------------------------------------------------------------
// Wave 4.2 gui_store Bridge Helpers
// ---------------------------------------------------------------------------

void EditStoreSqlite::reconcileExternalPresetsJsonLocked() {
    std::error_code ec;
    if (!std::filesystem::exists(presetsJsonPath_, ec)) {
        return;
    }
    const std::string rawBytes = platform::readFileBytes(presetsJsonPath_, 6, "output_io_error");
    const std::string sha = hash::sha256Bytes(rawBytes.data(), rawBytes.size());
    if (getMetaValue(presetsDb_, "bridge_json_sha256") == sha) {
        return;
    }

    // Re-validate and reconcile external presets.json edits into SQLite
    SqliteTx tx(presetsDb_);
    execSql(presetsDb_, "DELETE FROM presets; DELETE FROM retired_preset_ids;");
    migrateLegacyPresetsInTxLocked();
    tx.commit();
}

EditStoreSqlite::PresetSaveOutcome EditStoreSqlite::savePresetWithJsonBridge(
    const std::string& normalizedName,
    bool overwrite,
    bool isHdr,
    std::optional<int> hdrProcVer,
    bool effectiveIsRaw,
    int procVer,
    const Json& recipeCtx,
    const Json& values,
    const PresetCallbacks& callbacks) {
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    std::string encodedJson;
    PresetSaveOutcome outcome;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        reconcileExternalPresetsJsonLocked();

        // Check collision against unreadable entries (presets.name is NFC-normalized at migration)
        if (!normalizedName.empty()) {
            SqliteStmt st(presetsDb_, "SELECT 1 FROM presets WHERE is_unusable = 1 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Preset name conflicts with an unreadable future entry: " + normalizedName);
            }
        }

        std::optional<std::string> existingId;
        int64_t existingCreatedAt = 0;
        int64_t existingUpdatedAt = 0;
        {
            SqliteStmt st(presetsDb_,
                "SELECT id, created_at, updated_at FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                existingId = st.colText(0);
                existingCreatedAt = st.colInt64(1);
                existingUpdatedAt = st.colInt64(2);
            }
        }

        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        std::string pid;
        std::string action;
        int64_t createdAt = nowMs;
        int64_t updatedAt = nowMs;

        if (existingId.has_value()) {
            if (!overwrite) {
                throw StoreError(2, "invalid_argument",
                    "Preset '" + normalizedName + "' already exists; pass overwrite=true to update");
            }
            pid = *existingId;
            createdAt = existingCreatedAt;
            updatedAt = std::max<int64_t>(nowMs, existingUpdatedAt + 1);
            action = "updated";
        } else {
            auto isIdForbidden = [&](const std::string& cand) -> bool {
                {
                    SqliteStmt rSt(presetsDb_, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
                    rSt.bindText(1, cand);
                    if (rSt.stepRow(presetsDb_)) return true;
                }
                {
                    SqliteStmt pSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
                    pSt.bindText(1, cand);
                    if (pSt.stepRow(presetsDb_)) return true;
                }
                return false;
            };
            for (int attempt = 0; attempt < 16; ++attempt) {
                const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
                if (isCanonicalUuidLower(cand) && !isIdForbidden(cand)) {
                    pid = cand;
                    break;
                }
            }
            if (pid.empty()) {
                throw StoreError(6, "output_io_error", "Failed to allocate unique preset UUID");
            }
            action = "created";
        }

        Json source = {
            {"identifier", "preset:" + pid},
            {"is_raw", effectiveIsRaw},
            {"processing_version", procVer},
            {"recipe", recipeCtx},
        };
        if (hdrProcVer.has_value()) {
            source["hdr_processing_version"] = *hdrProcVer;
        }
        const int payloadVer = isHdr ? 2 : 1;
        Json payload = {
            {"payload_version", payloadVer},
            {"scope_version", payloadVer},
            {"source", std::move(source)},
            {"values", values},
        };
        normalizeNegativeZeroJson(payload);

        {
            SqliteTx tx(presetsDb_);
            SqliteStmt upSt(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL) "
                "ON CONFLICT(id) DO UPDATE SET "
                "name=excluded.name, created_at=excluded.created_at, updated_at=excluded.updated_at, "
                "payload_json=excluded.payload_json, is_unusable=0, raw_unusable_json=NULL;");
            upSt.bindText(1, pid);
            upSt.bindText(2, normalizedName);
            upSt.bindInt64(3, createdAt);
            upSt.bindInt64(4, updatedAt);
            upSt.bindText(5, dumpCompactJson(payload));
            upSt.stepDone(presetsDb_);

            // Project compatible presets.json (readable entries first, unusable entries verbatim at end)
            std::vector<std::string> readableSlices;
            std::vector<std::string> unusableSlices;
            {
                SqliteStmt rdSt(presetsDb_,
                    "SELECT id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json "
                    "FROM presets ORDER BY rowid ASC;");
                while (rdSt.stepRow(presetsDb_)) {
                    if (rdSt.colInt(5) != 0) {
                        unusableSlices.push_back(rdSt.colText(6));
                    } else {
                        Json entry = {
                            {"id", rdSt.colText(0)},
                            {"name", rdSt.colText(1)},
                            {"created_at", rdSt.colInt64(2)},
                            {"updated_at", rdSt.colInt64(3)},
                            {"payload", Json::parse(rdSt.colText(4))},
                        };
                        readableSlices.push_back(dumpCompactJson(entry));
                    }
                }
            }
            std::vector<std::string> retiredIds;
            {
                SqliteStmt retSt(presetsDb_, "SELECT id FROM retired_preset_ids ORDER BY rowid ASC;");
                while (retSt.stepRow(presetsDb_)) retiredIds.push_back(retSt.colText(0));
            }

            encodedJson = "{\"presets\":[";
            bool first = true;
            for (const auto& s : readableSlices) {
                if (!first) encodedJson.push_back(',');
                first = false;
                encodedJson += s;
            }
            for (const auto& s : unusableSlices) {
                if (!first) encodedJson.push_back(',');
                first = false;
                encodedJson += s;
            }
            encodedJson += "],\"registry_version\":1,\"retired_ids\":";
            encodedJson += dumpCompactJson(Json(retiredIds));
            encodedJson.push_back('}');

            setMetaValue(presetsDb_, "bridge_json_sha256", hash::sha256Bytes(encodedJson.data(), encodedJson.size()));
            seq = bumpNotifySeqInTxLocked(presetsDb_);
            tx.commit();
        }
        outcome = PresetSaveOutcome{action, pid, normalizedName, presetsJsonPath_};
    });

    platform::atomicWriteBytes(presetsJsonPath_, encodedJson);
    writeNotifyFileLocked(presetsNotifyPath_, seq);

    return outcome;
}

void EditStoreSqlite::reconcileExternalEditsJsonLocked(bool isWindows) {
    std::error_code ec;
    if (!std::filesystem::exists(editsJsonPath_, ec)) {
        return;
    }
    uint64_t fileSize = 0;
    const std::string statSig = readFileStatSignature(editsJsonPath_, fileSize);
    if (fileSize > kAlwaysHashBridgeThresholdBytes && !statSig.empty() &&
        getMetaValue(editsDb_, "bridge_json_stat") == statSig) {
        return;
    }
    const std::string rawBytes = platform::readFileBytes(editsJsonPath_, 6, "output_io_error");
    const std::string sha = hash::sha256Bytes(rawBytes.data(), rawBytes.size());
    if (getMetaValue(editsDb_, "bridge_json_sha256") == sha) {
        if (fileSize > kAlwaysHashBridgeThresholdBytes && !statSig.empty() &&
            getMetaValue(editsDb_, "bridge_json_stat") != statSig) {
            setMetaValue(editsDb_, "bridge_json_stat", statSig);
        }
        return;
    }

    // Validate expected root schema strictly for target platform (Mac or Windows)
    {
        StrictJsonScanner scanner(rawBytes);
        const JsonNode rootNode = scanner.scanRoot();
        if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Unsupported or corrupt edits.json");
        }
        if (isWindows) {
            const JsonNode* verNode = nullptr;
            const JsonNode* recordsNode = nullptr;
            for (const auto& [k, child] : rootNode.members) {
                if (k == "Version") verNode = &child;
                else if (k == "Records") recordsNode = &child;
            }
            if (!isVersionOneLiteral(verNode) || recordsNode == nullptr ||
                recordsNode->kind != JsonNode::Kind::Object || recordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt Windows edits.json");
            }
        } else {
            const JsonNode* verNode = nullptr;
            const JsonNode* recordsNode = nullptr;
            for (const auto& [k, child] : rootNode.members) {
                if (k == "version") verNode = &child;
                else if (k == "records") recordsNode = &child;
            }
            if (!isVersionOneLiteral(verNode) || recordsNode == nullptr ||
                recordsNode->kind != JsonNode::Kind::Object || recordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt macOS edits.json");
            }
        }
    }

    SqliteTx tx(editsDb_);
    execSql(editsDb_, "DELETE FROM edit_records; DELETE FROM processing_migrations; DELETE FROM store_meta WHERE key='root_unknown_json';");
    migrateLegacyEditsInTxLocked();
    tx.commit();
}

void EditStoreSqlite::syncEditWithJsonBridge(
    bool isWindows,
    const std::string& photoKey,
    const std::function<EditSyncBridgeUpdate(const EditSyncBridgeContext&)>& mutator) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    uint64_t seq = 0;
    std::string encodedJson;
    bool wroteJsonMirror = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        wroteJsonMirror = false;
        encodedJson.clear();
        reconcileExternalEditsJsonLocked(isWindows);

        EditSyncBridgeContext ctx;
        const std::string unkRootStr = getMetaValue(editsDb_, "root_unknown_json");
        if (!unkRootStr.empty()) {
            StrictJsonScanner sc(unkRootStr);
            const JsonNode rn = sc.scanRoot();
            if (rn.kind == JsonNode::Kind::Object) {
                for (const auto& [k, child] : rn.members) {
                    ctx.unknownRootSlices[k] = unkRootStr.substr(child.start, child.end - child.start);
                }
            }
        }

        const std::string lookupKey = makeLookupKey(photoKey, isWindows ? StorePlatform::Windows : StorePlatform::MacOS, isWindows);
        std::string effectivePhotoKey = photoKey;
        {
            SqliteStmt st(editsDb_,
                isWindows
                    ? "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone "
                      "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone "
                      "FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            st.bindText(1, lookupKey);
            if (st.stepRow(editsDb_)) {
                effectivePhotoKey = st.colText(0);
                const bool isTombstone = (st.colInt(5) != 0);
                if (!isTombstone) {
                    if (st.colInt(4) != 0) {
                        throw StoreError(6, "output_io_error", "Corrupt or unsupported record for " + photoKey + " in edits store");
                    }
                    const std::string unkStr = st.colText(1);
                    std::string rawSlice;
                    try {
                        const Json unkJson = Json::parse(unkStr);
                        if (unkJson.is_object() && unkJson.contains("raw_bridge_slice") &&
                            unkJson.at("raw_bridge_slice").is_string()) {
                            rawSlice = unkJson.at("raw_bridge_slice").get<std::string>();
                        }
                    } catch (...) {
                    }
                    if (!rawSlice.empty()) {
                        ctx.existingRecordJson = std::move(rawSlice);
                    } else {
                        const Json idJ = Json::parse(st.colText(3));
                        const Json stJ = Json::parse(st.colText(2));
                        if (isWindows) {
                            ctx.existingRecordJson = dumpCompactJson(buildWindowsFallbackRecordFromCanonical(idJ, stJ));
                        } else {
                            ctx.existingRecordJson = dumpCompactJson(Json{{"identity", idJ}, {"state", stJ}});
                        }
                    }
                }
            }
        }
        {
            SqliteStmt stAllMig(editsDb_, "SELECT count(*) FROM processing_migrations;");
            if (stAllMig.stepRow(editsDb_) && stAllMig.colInt(0) > 0) {
                ctx.hasMigrationMap = true;
            }
        }
        std::string effectiveMigPhotoKey = effectivePhotoKey;
        {
            SqliteStmt stMig(editsDb_,
                isWindows
                    ? "SELECT photo_key, migration_json FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key, migration_json FROM processing_migrations WHERE photo_key = ?1 LIMIT 1;");
            stMig.bindText(1, lookupKey);
            if (stMig.stepRow(editsDb_)) {
                effectiveMigPhotoKey = stMig.colText(0);
                ctx.existingMigrationJson = stMig.colText(1);
            }
        }

        const EditSyncBridgeUpdate update = mutator(ctx);

        Json unkStored = Json::object();
        if (!update.unknownSlicesJson.empty()) {
            try { unkStored = Json::parse(update.unknownSlicesJson); } catch (...) {}
        }
        unkStored["raw_bridge_slice"] = update.rawRecordSlice;

        {
            SqliteTx tx(editsDb_);
            {
                SqliteStmt upSt(editsDb_,
                    "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
                    "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
                    "deleted_tombstone, updated_at_ms) "
                    "VALUES(?1, ?2, ?3, ?4, ?5, ?6, NULL, 0, 0, ?7) "
                    "ON CONFLICT(photo_key) DO UPDATE SET "
                    "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
                    "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
                    "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=NULL, "
                    "is_unusable=0, deleted_tombstone=0, updated_at_ms=excluded.updated_at_ms;");
                upSt.bindText(1, effectivePhotoKey);
                upSt.bindText(2, lookupKey);
                upSt.bindText(3, isWindows ? "windows" : "macos");
                upSt.bindText(4, update.identityJson.empty() ? "{}" : update.identityJson);
                upSt.bindText(5, update.canonicalStateJson.empty() ? "{}" : update.canonicalStateJson);
                upSt.bindText(6, dumpCompactJson(unkStored));
                upSt.bindInt64(7, update.updatedAtMs);
                upSt.stepDone(editsDb_);
            }
            if (update.clearMigration) {
                SqliteStmt delMig(editsDb_,
                    isWindows
                        ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                        : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
                delMig.bindText(1, lookupKey);
                delMig.stepDone(editsDb_);
            } else if (update.updatedMigrationJson.has_value()) {
                SqliteStmt upMig(editsDb_,
                    "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) VALUES(?1, ?2, ?3) "
                    "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");
                upMig.bindText(1, effectiveMigPhotoKey);
                upMig.bindText(2, lookupKey);
                upMig.bindText(3, *update.updatedMigrationJson);
                upMig.stepDone(editsDb_);
            }

            // Bounded O(1) live-row check: project legacy edits.json compatibility mirror only for
            // small stores (<= 128 records). Large stores rely solely on O(1) SQLite WAL + .edits.notify.
            bool projectJsonMirror = false;
            {
                SqliteStmt cntSt(editsDb_,
                    "SELECT count(*) FROM (SELECT 1 FROM edit_records WHERE deleted_tombstone = 0 LIMIT 129);");
                if (cntSt.stepRow(editsDb_)) {
                    projectJsonMirror = (cntSt.colInt(0) <= kJsonBridgeMirrorMaxRecords);
                }
            }
            if (projectJsonMirror) {
                // Project compatible edits.json (preserving both usable raw slices and isolated unusable sibling blobs)
                std::map<std::string, std::string> recordSlices;
                {
                    SqliteStmt rdSt(editsDb_,
                        "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, raw_unusable_blob "
                        "FROM edit_records WHERE deleted_tombstone = 0;");
                    while (rdSt.stepRow(editsDb_)) {
                        const std::string pk = rdSt.colText(0);
                        if (rdSt.colInt(4) != 0) {
                            if (!rdSt.colIsNull(5)) {
                                recordSlices[pk] = rdSt.colText(5);
                            }
                            continue;
                        }
                        std::string slice;
                        try {
                            const Json u = Json::parse(rdSt.colText(1));
                            if (u.is_object() && u.contains("raw_bridge_slice") && u.at("raw_bridge_slice").is_string()) {
                                slice = u.at("raw_bridge_slice").get<std::string>();
                            }
                        } catch (...) {}
                        if (slice.empty()) {
                            const Json idJ = Json::parse(rdSt.colText(3));
                            const Json stJ = Json::parse(rdSt.colText(2));
                            if (isWindows) {
                                slice = dumpCompactJson(buildWindowsFallbackRecordFromCanonical(idJ, stJ));
                            } else {
                                slice = dumpCompactJson(Json{{"identity", idJ}, {"state", stJ}});
                            }
                        }
                        recordSlices[pk] = std::move(slice);
                    }
                }
                std::map<std::string, std::string> migSlices;
                {
                    SqliteStmt mgSt(editsDb_, "SELECT photo_key, migration_json FROM processing_migrations;");
                    while (mgSt.stepRow(editsDb_)) {
                        migSlices[mgSt.colText(0)] = mgSt.colText(1);
                    }
                }

                std::map<std::string, std::string> rootSlices = ctx.unknownRootSlices;
                if (isWindows) {
                    if (!migSlices.empty()) {
                        rootSlices["MigrationReceipts"] = encodeRawMapSorted(migSlices);
                    }
                    rootSlices["Records"] = encodeRawMapSorted(recordSlices);
                    rootSlices["Version"] = "1";
                } else {
                    rootSlices["records"] = encodeRawMapSorted(recordSlices);
                    if (!migSlices.empty()) {
                        rootSlices["processingMigrations"] = encodeRawMapSorted(migSlices);
                    }
                    rootSlices["version"] = "1";
                }
                encodedJson = encodeRawMapSorted(rootSlices);
                setMetaValue(editsDb_, "bridge_json_sha256", hash::sha256Bytes(encodedJson.data(), encodedJson.size()));
                wroteJsonMirror = true;
            }
            seq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
    });

    if (wroteJsonMirror) {
        platform::atomicWriteBytes(editsJsonPath_, encodedJson);
        if (encodedJson.size() > kAlwaysHashBridgeThresholdBytes) {
            uint64_t writtenSize = 0;
            const std::string statSig = readFileStatSignature(editsJsonPath_, writtenSize);
            if (!statSig.empty()) {
                setMetaValue(editsDb_, "bridge_json_stat", statSig);
            }
        }
    }
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

} // namespace store
} // namespace sony2fuji
