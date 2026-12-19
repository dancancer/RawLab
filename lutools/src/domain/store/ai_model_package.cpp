#include "domain/store/ai_model_package.h"

#include "domain/store/edit_store_sqlite.h"
#include "base/sha256.h"
#include "platform/file_lock.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace sony2fuji::ai_models {
namespace {

namespace fs = std::filesystem;

bool startsWithPrefix(const std::string& s, const char* prefix) noexcept {
    const size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

fs::path nearestExistingDirectory(const fs::path& target) {
    fs::path cur = target;
    std::error_code ec;
    while (!cur.empty()) {
        if (fs::exists(cur, ec)) {
            if (fs::is_directory(cur, ec)) return cur;
            return cur.parent_path();
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return fs::current_path(ec);
}

} // namespace

bool isValidSha256Hex(const std::string& value) noexcept {
    if (value.size() != 64) return false;
    for (unsigned char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool isSafeRelativePath(const std::string& path) noexcept {
    if (path.empty() || path.front() == '/' || path.back() == '/' ||
        path.find('\\') != std::string::npos || path.find(':') != std::string::npos) {
        return false;
    }
    for (unsigned char c : path) {
        if (c < 0x20 || c == 0x7F) return false;
    }
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        const std::string part = (slash == std::string::npos)
            ? path.substr(start)
            : path.substr(start, slash - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool isLoopbackHost(const std::string& host) noexcept {
    const std::string lower = store::asciiLower(host);
    return lower == "127.0.0.1" || lower == "localhost" || lower == "::1" || lower == "[::1]";
}

void AIModelPackageDescriptor::validateDownloadUrl(bool allowLoopbackHttp) const {
    if (url.empty()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Empty download URL");
    }
    const auto schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) {
        throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Malformed download URL");
    }
    const std::string scheme = store::asciiLower(url.substr(0, schemeEnd));
    const size_t authStart = schemeEnd + 3;
    const size_t pathStart = url.find_first_of("/?#", authStart);
    const std::string authority = (pathStart == std::string::npos)
        ? url.substr(authStart)
        : url.substr(authStart, pathStart - authStart);
    if (authority.empty() || authority.find('@') != std::string::npos) {
        throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "URL contains empty host or userinfo");
    }
    std::string host = authority;
    if (host.front() == '[') {
        auto closeBracket = host.find(']');
        if (closeBracket == std::string::npos) {
            throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Malformed IPv6 host");
        }
        host = host.substr(0, closeBracket + 1);
    } else {
        auto colon = host.find(':');
        if (colon != std::string::npos) {
            const std::string portStr = host.substr(colon + 1);
            if (portStr.empty()) {
                throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Empty port in URL");
            }
            for (unsigned char c : portStr) {
                if (!std::isdigit(c)) {
                    throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Invalid port in URL");
                }
            }
            host = host.substr(0, colon);
        }
    }
    if (host.empty()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Missing host in URL");
    }
    if (scheme == "https") return;
    if (allowLoopbackHttp && scheme == "http" && isLoopbackHost(host)) return;
    throw AIModelPackageError(AIModelPackageErrorKind::InsecureUrl, "Insecure model download URL: " + url);
}

AIModelArchiveEntry AIModelArchiveEntry::fromJson(const Json& j) {
    if (!j.is_object()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Catalog entry must be object");
    }
    if (!j.contains("path") || !j.at("path").is_string() ||
        !j.contains("kind") || !j.at("kind").is_string() ||
        !j.contains("bytes")) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Catalog entry missing path, kind, or bytes");
    }
    int64_t b = -1;
    if (!store::isStrictIntJson(j.at("bytes"), b) || b < 0) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Catalog entry bytes must be non-negative integer");
    }
    AIModelArchiveEntry e;
    e.path = j.at("path").get<std::string>();
    const std::string kindStr = j.at("kind").get<std::string>();
    if (kindStr == "file") e.kind = AIModelEntryKind::File;
    else if (kindStr == "directory") e.kind = AIModelEntryKind::Directory;
    else throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Unknown catalog entry kind: " + kindStr);

    e.bytes = static_cast<uint64_t>(b);
    if (j.contains("sha256") && !j.at("sha256").is_null()) {
        if (!j.at("sha256").is_string()) {
            throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "sha256 must be string");
        }
        e.sha256 = j.at("sha256").get<std::string>();
    }
    return e;
}

Json AIModelArchiveEntry::toJson() const {
    Json out = {
        {"path", path},
        {"kind", kind == AIModelEntryKind::Directory ? "directory" : "file"},
        {"bytes", bytes},
    };
    if (sha256.has_value()) out["sha256"] = *sha256;
    return out;
}

void AIModelPackageDescriptor::validate(bool allowLoopbackHttp) const {
    if (schemaVersion != 1) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Unsupported descriptor schemaVersion");
    }
    if (platform.empty()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Missing platform");
    }
    validateDownloadUrl(allowLoopbackHttp);
    if (archiveName.empty() || archiveName.find('/') != std::string::npos ||
        archiveName.find('\\') != std::string::npos || archiveName == "." || archiveName == "..") {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Invalid archiveName: " + archiveName);
    }
    if (!isValidSha256Hex(archiveSha256)) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Invalid archiveSha256");
    }
    if (!isValidSha256Hex(manifestSha256)) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Invalid manifestSha256");
    }
    if (archiveBytes == 0 || unpackedBytes == 0 || entries.empty()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Invalid sizes or empty entries");
    }

    std::unordered_set<std::string> seenExact;
    std::unordered_set<std::string> seenLower;
    uint64_t totalFileBytes = 0;
    const AIModelArchiveEntry* manifestEntry = nullptr;

    for (const auto& entry : entries) {
        if (!isSafeRelativePath(entry.path)) {
            throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Unsafe catalog entry path: " + entry.path);
        }
        if (!seenExact.insert(entry.path).second) {
            throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Duplicate catalog entry: " + entry.path);
        }
        if (!seenLower.insert(store::asciiLower(entry.path)).second) {
            throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Case-colliding catalog entry: " + entry.path);
        }
        if (entry.kind == AIModelEntryKind::Directory) {
            if (entry.bytes != 0 || entry.sha256.has_value()) {
                throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Invalid directory entry: " + entry.path);
            }
        } else {
            if (!entry.sha256.has_value() || !isValidSha256Hex(*entry.sha256)) {
                throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Missing or invalid file sha256: " + entry.path);
            }
            if (entry.bytes > std::numeric_limits<uint64_t>::max() - totalFileBytes) {
                throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Unpacked byte count overflow");
            }
            totalFileBytes += entry.bytes;
            if (entry.path == "manifest.json") {
                manifestEntry = &entry;
            }
        }
    }

    if (totalFileBytes != unpackedBytes) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Unpacked byte sum mismatch");
    }
    if (!manifestEntry || manifestEntry->sha256 != manifestSha256) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "manifest.json entry does not match manifestSha256");
    }
}

AIModelPackageDescriptor AIModelPackageDescriptor::fromJson(const Json& j) {
    if (!j.is_object()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Descriptor must be object");
    }
    int64_t sv = 0, ab = 0, ub = 0;
    if (!j.contains("schemaVersion") || !store::isStrictIntJson(j.at("schemaVersion"), sv) ||
        !j.contains("archiveBytes") || !store::isStrictIntJson(j.at("archiveBytes"), ab) || ab < 0 ||
        !j.contains("unpackedBytes") || !store::isStrictIntJson(j.at("unpackedBytes"), ub) || ub < 0 ||
        !j.contains("entries") || !j.at("entries").is_array()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Descriptor missing or invalid required numeric/array fields");
    }
    AIModelPackageDescriptor d;
    d.schemaVersion = static_cast<int>(sv);
    d.platform = j.value("platform", std::string(""));
    d.url = j.value("url", std::string(""));
    d.archiveName = j.value("archiveName", std::string(""));
    d.archiveSha256 = j.value("archiveSha256", std::string(""));
    d.archiveBytes = static_cast<uint64_t>(ab);
    d.manifestSha256 = j.value("manifestSha256", std::string(""));
    d.unpackedBytes = static_cast<uint64_t>(ub);
    for (const auto& ej : j.at("entries")) {
        d.entries.push_back(AIModelArchiveEntry::fromJson(ej));
    }
    return d;
}

Json AIModelPackageDescriptor::toJson() const {
    Json arr = Json::array();
    for (const auto& e : entries) arr.push_back(e.toJson());
    return {
        {"schemaVersion", schemaVersion},
        {"platform", platform},
        {"url", url},
        {"archiveName", archiveName},
        {"archiveSha256", archiveSha256},
        {"archiveBytes", archiveBytes},
        {"manifestSha256", manifestSha256},
        {"unpackedBytes", unpackedBytes},
        {"entries", std::move(arr)},
    };
}

AIModelCatalog AIModelCatalog::parseAndValidateJson(const std::string& jsonText, bool allowLoopbackHttp) {
    Json j;
    try {
        j = Json::parse(jsonText);
    } catch (const std::exception& e) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, std::string("Invalid catalog JSON: ") + e.what());
    }
    return parseAndValidate(j, allowLoopbackHttp);
}

AIModelCatalog AIModelCatalog::parseAndValidate(const Json& j, bool allowLoopbackHttp) {
    if (!j.is_object() || !j.contains("schemaVersion") || !j.contains("platforms") || !j.at("platforms").is_object()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Catalog must contain schemaVersion and platforms");
    }
    int64_t sv = 0;
    if (!store::isStrictIntJson(j.at("schemaVersion"), sv) || sv != 1) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Unsupported catalog schemaVersion");
    }
    AIModelCatalog cat;
    cat.schemaVersion = static_cast<int>(sv);
    for (const auto& [key, val] : j.at("platforms").items()) {
        AIModelPackageDescriptor desc = AIModelPackageDescriptor::fromJson(val);
        if (desc.platform != key) {
            throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Platform key mismatch: " + key);
        }
        desc.validate(allowLoopbackHttp);
        cat.platforms.emplace(key, std::move(desc));
    }
    if (cat.platforms.empty()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Catalog has no platforms");
    }
    return cat;
}

const AIModelPackageDescriptor& AIModelCatalog::descriptorFor(const std::string& platform, bool allowLoopbackHttp) const {
    auto it = platforms.find(platform);
    if (it == platforms.end()) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Missing platform descriptor: " + platform);
    }
    if (it->second.platform != platform) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Platform key mismatch");
    }
    it->second.validate(allowLoopbackHttp);
    return it->second;
}

void verifyArchiveFile(const fs::path& archivePath, const AIModelPackageDescriptor& descriptor) {
    descriptor.validate(true);
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(archivePath, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Archive is missing or not a regular file");
    }
    const uint64_t actualSize = fs::file_size(archivePath, ec);
    if (ec || actualSize != descriptor.archiveBytes) {
        throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Archive size mismatch");
    }
    const std::string actualDigest = sony2fuji::hash::sha256File(platform::pathToUtf8(archivePath));
    if (actualDigest != descriptor.archiveSha256) {
        throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Archive SHA-256 mismatch");
    }
}

void verifyPackageDirectory(
    const fs::path& packageDir,
    const AIModelPackageDescriptor& descriptor,
    bool verifySha256Hashes) {
    descriptor.validate(true);
    std::error_code ec;
    const fs::file_status rootSt = fs::symlink_status(packageDir, ec);
    if (ec || fs::is_symlink(rootSt) || !fs::is_directory(rootSt)) {
        throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Package directory missing or invalid");
    }

    std::unordered_map<std::string, const AIModelArchiveEntry*> expected;
    for (const auto& e : descriptor.entries) expected[e.path] = &e;
    std::unordered_set<std::string> visited;

    std::function<void(const fs::path&, const std::string&)> walk = [&](const fs::path& dir, const std::string& prefix) {
        std::vector<fs::path> children;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec) throw AIModelPackageError(AIModelPackageErrorKind::IoError, "Unable to iterate package directory");
            children.push_back(entry.path());
        }
        std::sort(children.begin(), children.end());
        for (const auto& child : children) {
            const std::string name = platform::pathToUtf8(child.filename());
            const std::string rel = prefix.empty() ? name : (prefix + "/" + name);
            const fs::file_status st = fs::symlink_status(child, ec);
            if (ec) {
                throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Unable to stat package member: " + rel);
            }
            if (fs::is_symlink(st)) {
                throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Package contains symlink: " + rel);
            }
            auto it = expected.find(rel);
            if (it == expected.end()) {
                throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Unexpected item in package: " + rel);
            }
            if (!visited.insert(rel).second) {
                throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Duplicate item in package: " + rel);
            }
            const AIModelArchiveEntry* spec = it->second;
            if (spec->kind == AIModelEntryKind::Directory) {
                if (!fs::is_directory(st)) {
                    throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Expected directory at " + rel);
                }
                walk(child, rel);
            } else {
                if (!fs::is_regular_file(st)) {
                    throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Expected regular file at " + rel);
                }
                if (fs::hard_link_count(child, ec) != 1) {
                    throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "File has multiple hard links: " + rel);
                }
                const uint64_t actualSize = fs::file_size(child, ec);
                if (ec || actualSize != spec->bytes) {
                    throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "File size mismatch at " + rel);
                }
                if (verifySha256Hashes) {
                    const std::string actualDigest = sony2fuji::hash::sha256File(platform::pathToUtf8(child));
                    if (actualDigest != *spec->sha256) {
                        throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "File SHA-256 mismatch at " + rel);
                    }
                }
            }
        }
    };

    walk(packageDir, "");
    if (visited.size() != expected.size()) {
        throw AIModelPackageError(AIModelPackageErrorKind::VerificationFailed, "Missing expected items in package directory");
    }
}

DiskSpaceCheckResult checkDiskSpace(
    const fs::path& storageRoot,
    const AIModelPackageDescriptor& descriptor,
    uint64_t marginBytes) {
    if (descriptor.archiveBytes > std::numeric_limits<uint64_t>::max() - descriptor.unpackedBytes) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Required disk space overflow");
    }
    const uint64_t sum = descriptor.archiveBytes + descriptor.unpackedBytes;
    if (sum > std::numeric_limits<uint64_t>::max() - marginBytes) {
        throw AIModelPackageError(AIModelPackageErrorKind::InvalidCatalog, "Required disk space overflow");
    }
    const uint64_t required = sum + marginBytes;
    const fs::path probe = nearestExistingDirectory(storageRoot);
    std::error_code ec;
    const fs::space_info info = fs::space(probe, ec);
    if (ec) {
        throw AIModelPackageError(AIModelPackageErrorKind::IoError, "Unable to query filesystem free space");
    }
    return DiskSpaceCheckResult{info.available >= required, required, info.available};
}

std::vector<std::string> cleanupStaleTempItems(const fs::path& storageRoot) {
    std::vector<std::string> removed;
    std::error_code ec;
    if (!fs::is_directory(storageRoot, ec)) return removed;
    for (const auto& entry : fs::directory_iterator(storageRoot, ec)) {
        if (ec) break;
        const std::string name = platform::pathToUtf8(entry.path().filename());
        if (startsWithPrefix(name, ".download-") ||
            startsWithPrefix(name, ".staging-") ||
            startsWithPrefix(name, ".replacing-") ||
            startsWithPrefix(name, ".removing-") ||
            startsWithPrefix(name, ".tmp-")) {
            std::error_code rmEc;
            fs::remove_all(entry.path(), rmEc);
            if (!rmEc) {
                removed.push_back(name);
            }
        }
    }
    std::sort(removed.begin(), removed.end());
    return removed;
}

} // namespace sony2fuji::ai_models
