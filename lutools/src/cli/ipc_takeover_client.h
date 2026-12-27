#pragma once

#include "nlohmann/json.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace sony2fuji {
namespace cli_ipc {

using Json = nlohmann::json;

inline constexpr std::size_t kMaxFrameBytes = 16u * 1024u * 1024u;
inline constexpr std::size_t kMinTokenLength = 32u;

struct WindowDiscovery {
    int pid = 0;
    std::string endpoint;
    std::string token;
    std::string windowId;
    std::optional<std::string> activePhotoPath;
    int64_t startedAtMs = 0;
    std::filesystem::path discoveryPath;
};

struct IpcCallResult {
    bool ok = false;
    std::string errorCode;
    std::string errorMessage;
    Json result = nullptr;
    Json errorData = nullptr;
};

#if defined(_WIN32)
inline std::string readEnvUtf8(const wchar_t* name) {
    const wchar_t* wide = _wgetenv(name);
    if (!wide || !*wide) return {};
    const int size = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(static_cast<size_t>(size - 1), '\0');
    if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out.data(), size, nullptr, nullptr) <= 1) {
        return {};
    }
    return out;
}
#endif

inline std::string expandUserHome(const std::string& raw) {
    if (raw.empty() || raw[0] != '~') return raw;
    if (raw.size() > 1 && raw[1] != '/' && raw[1] != '\\') return raw;
#if defined(_WIN32)
    const std::string home = readEnvUtf8(L"USERPROFILE");
    if (home.empty()) return raw;
    return home + raw.substr(1);
#else
    const char* home = std::getenv("HOME");
    if (!home || !*home) return raw;
    return std::string(home) + raw.substr(1);
#endif
}

inline std::filesystem::path defaultIpcDir(const std::string& overrideDir = "") {
    if (!overrideDir.empty()) {
        return std::filesystem::u8path(expandUserHome(overrideDir));
    }
#if defined(_WIN32)
    if (const std::string envDir = readEnvUtf8(L"RAWLAB_AGENT_IPC_DIR"); !envDir.empty()) {
        return std::filesystem::u8path(expandUserHome(envDir));
    }
    if (const std::string localApp = readEnvUtf8(L"LOCALAPPDATA"); !localApp.empty()) {
        return std::filesystem::u8path(localApp) / "RawLab" / "Agent";
    }
    const std::string profile = readEnvUtf8(L"USERPROFILE");
    const std::filesystem::path base = !profile.empty() ? std::filesystem::u8path(profile) : std::filesystem::path();
    return base / "AppData" / "Local" / "RawLab" / "Agent";
#else
    if (const char* envDir = std::getenv("RAWLAB_AGENT_IPC_DIR"); envDir && *envDir) {
        return std::filesystem::u8path(expandUserHome(envDir));
    }
#if defined(__APPLE__)
    const char* home = std::getenv("HOME");
    const std::filesystem::path base = home && *home ? std::filesystem::u8path(home) : std::filesystem::path();
    return base / "Library" / "Application Support" / "RawLab" / "Agent";
#else
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        return std::filesystem::u8path(xdg) / "RawLab" / "Agent";
    }
    const char* home = std::getenv("HOME");
    const std::filesystem::path base = home && *home ? std::filesystem::u8path(home) : std::filesystem::path();
    return base / ".local" / "share" / "RawLab" / "Agent";
#endif
#endif
}

inline bool isValidWindowId(const std::string& id) {
    if (id.empty()) return false;
    if (id == "." || id == "..") return false;
    if (id.find('\0') != std::string::npos || id.find('/') != std::string::npos ||
        id.find('\\') != std::string::npos || id.find("..") != std::string::npos) {
        return false;
    }
    return true;
}

inline bool checkPosixPrivateDir(const std::filesystem::path& dir, std::string& errCode, std::string& errMsg) {
#if !defined(_WIN32)
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0) {
        if (errno == ENOENT) {
            errCode = "window_not_found";
            errMsg = "No live RawLab desktop window found (IPC discovery directory missing)";
            return false;
        }
        errCode = "permission_denied";
        errMsg = "Cannot inspect IPC discovery directory";
        return false;
    }
    if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        errCode = "permission_denied";
        errMsg = "IPC discovery directory must not be a symbolic link";
        return false;
    }
    if (st.st_uid != ::getuid()) {
        errCode = "permission_denied";
        errMsg = "IPC discovery directory is not owned by the current user";
        return false;
    }
    if ((st.st_mode & 0077) != 0) {
        errCode = "permission_denied";
        errMsg = "IPC discovery directory permissions must be 0700";
        return false;
    }
#else
    (void)dir;
    (void)errCode;
    (void)errMsg;
#endif
    return true;
}

inline bool checkPosixPrivateFile(
    const std::filesystem::path& path,
    bool allowSocket,
    std::string& errCode,
    std::string& errMsg
) {
#if !defined(_WIN32)
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        errCode = errno == ENOENT ? "window_not_found" : "permission_denied";
        errMsg = "Cannot inspect IPC file: " + path.u8string();
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        errCode = "permission_denied";
        errMsg = "IPC path must not be a symbolic link: " + path.u8string();
        return false;
    }
    if (allowSocket) {
        if (!S_ISSOCK(st.st_mode)) {
            errCode = "permission_denied";
            errMsg = "IPC endpoint is not a Unix domain socket";
            return false;
        }
    } else if (!S_ISREG(st.st_mode)) {
        errCode = "permission_denied";
        errMsg = "IPC discovery path must be a regular file";
        return false;
    }
    if (st.st_uid != ::getuid()) {
        errCode = "permission_denied";
        errMsg = "IPC file is not owned by the current user";
        return false;
    }
    if ((st.st_mode & 0077) != 0) {
        errCode = "permission_denied";
        errMsg = "IPC file permissions must be 0600";
        return false;
    }
#else
    (void)path;
    (void)allowSocket;
    (void)errCode;
    (void)errMsg;
#endif
    return true;
}

inline bool isPidAlive(int pid) {
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!proc) return false;
    DWORD exitCode = 0;
    const BOOL ok = ::GetExitCodeProcess(proc, &exitCode);
    ::CloseHandle(proc);
    return ok && exitCode == STILL_ACTIVE;
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM;
#endif
}

inline bool probeEndpoint(const std::string& endpoint) {
#if defined(_WIN32)
    if (endpoint.rfind("\\\\.\\pipe\\", 0) != 0) return false;
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, endpoint.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return false;
    std::wstring wpipe(static_cast<size_t>(wlen), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, endpoint.c_str(), -1, wpipe.data(), wlen);
    return ::WaitNamedPipeW(wpipe.c_str(), 500) != 0;
#else
    if (endpoint.empty() || endpoint.size() >= sizeof(sockaddr_un::sun_path)) return false;
    std::string code, msg;
    if (!checkPosixPrivateFile(std::filesystem::u8path(endpoint), true, code, msg)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, endpoint.data(), endpoint.size());
    addr.sun_path[endpoint.size()] = '\0';
    const bool ok = (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    ::close(fd);
    return ok;
#endif
}

inline std::optional<WindowDiscovery> parseDiscoveryFile(
    const std::filesystem::path& filePath,
    std::string& errCode,
    std::string& errMsg
) {
    if (!checkPosixPrivateFile(filePath, false, errCode, errMsg)) {
        return std::nullopt;
    }
    std::ifstream in(filePath, std::ios::binary);
    if (!in) return std::nullopt;
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Json doc = Json::parse(raw, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    for (const char* k : {"version", "pid", "endpoint", "token", "window_id", "active_photo_path", "started_at_ms"}) {
        if (!doc.contains(k)) return std::nullopt;
    }
    if (!doc.at("version").is_number_integer() || doc.at("version").get<int>() != 1) return std::nullopt;
    if (!doc.at("pid").is_number_integer() || doc.at("pid").get<int>() <= 0) return std::nullopt;
    if (!doc.at("endpoint").is_string() || doc.at("endpoint").get<std::string>().empty()) return std::nullopt;
    if (!doc.at("token").is_string() || doc.at("token").get<std::string>().size() < kMinTokenLength) return std::nullopt;
    if (!doc.at("window_id").is_string() || !isValidWindowId(doc.at("window_id").get<std::string>())) return std::nullopt;
    if (!doc.at("active_photo_path").is_null() && !doc.at("active_photo_path").is_string()) return std::nullopt;
    if (!doc.at("started_at_ms").is_number_integer() || doc.at("started_at_ms").get<int64_t>() < 0) return std::nullopt;

    WindowDiscovery out;
    out.pid = doc.at("pid").get<int>();
    out.endpoint = expandUserHome(doc.at("endpoint").get<std::string>());
    out.token = doc.at("token").get<std::string>();
    out.windowId = doc.at("window_id").get<std::string>();
    if (doc.at("active_photo_path").is_string()) {
        out.activePhotoPath = doc.at("active_photo_path").get<std::string>();
    }
    out.startedAtMs = doc.at("started_at_ms").get<int64_t>();
    out.discoveryPath = filePath;
    return out;
}

inline void unlinkStale(
    const std::filesystem::path& filePath,
    const std::optional<WindowDiscovery>& disc,
    const std::filesystem::path& baseDir
) {
    std::error_code ec;
    if (!std::filesystem::is_symlink(filePath, ec)) {
        std::filesystem::remove(filePath, ec);
    }
#if !defined(_WIN32)
    if (disc.has_value() && !disc->endpoint.empty()) {
        const auto sockPath = std::filesystem::u8path(disc->endpoint);
        const auto baseCanon = std::filesystem::weakly_canonical(baseDir, ec);
        const auto sockParentCanon = std::filesystem::weakly_canonical(sockPath.parent_path(), ec);
        if (!ec && sockParentCanon == baseCanon && !std::filesystem::is_symlink(sockPath, ec)) {
            std::filesystem::remove(sockPath, ec);
        }
    }
#else
    (void)baseDir;
#endif
}

inline std::vector<std::filesystem::path> iterDiscoveryFiles(const std::filesystem::path& baseDir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (std::filesystem::is_directory(baseDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(baseDir, ec)) {
            const std::string name = entry.path().filename().u8string();
            if (name.rfind("window-", 0) == 0 && entry.path().extension() == ".json") {
                files.push_back(entry.path());
            }
        }
        const auto sessionsDir = baseDir / "ipc-sessions";
        if (std::filesystem::is_directory(sessionsDir, ec) && !std::filesystem::is_symlink(sessionsDir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(sessionsDir, ec)) {
                if (entry.path().extension() == ".json") {
                    files.push_back(entry.path());
                }
            }
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

inline bool discoverWindowSession(
    const std::string& windowId,
    const std::string& ipcDirOverride,
    WindowDiscovery& outDiscovery,
    std::string& errCode,
    std::string& errMsg
) {
    const auto baseDir = defaultIpcDir(ipcDirOverride);
    if (!checkPosixPrivateDir(baseDir, errCode, errMsg)) return false;

    auto isLive = [](const WindowDiscovery& d) {
        return isPidAlive(d.pid) && probeEndpoint(d.endpoint);
    };

    if (!windowId.empty()) {
        if (!isValidWindowId(windowId)) {
            errCode = "invalid_argument";
            errMsg = "Invalid --window-id value";
            return false;
        }
        const auto candidate = baseDir / ("window-" + windowId + ".json");
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec) || std::filesystem::is_symlink(candidate, ec)) {
            std::string pCode, pMsg;
            auto disc = parseDiscoveryFile(candidate, pCode, pMsg);
            if (!pCode.empty() && pCode == "permission_denied") {
                errCode = pCode;
                errMsg = pMsg;
                return false;
            }
            if (disc.has_value() && disc->windowId == windowId && isLive(*disc)) {
                outDiscovery = std::move(*disc);
                return true;
            }
            unlinkStale(candidate, disc, baseDir);
            errCode = "window_not_found";
            errMsg = "RawLab window '" + windowId + "' is not running (stale discovery cleaned)";
            return false;
        }
        for (const auto& f : iterDiscoveryFiles(baseDir)) {
            std::string pCode, pMsg;
            auto disc = parseDiscoveryFile(f, pCode, pMsg);
            if (disc.has_value() && disc->windowId == windowId) {
                if (isLive(*disc)) {
                    outDiscovery = std::move(*disc);
                    return true;
                }
                unlinkStale(f, disc, baseDir);
            }
        }
        errCode = "window_not_found";
        errMsg = "RawLab window '" + windowId + "' not found";
        return false;
    }

    for (const char* activeName : {"active.json", "ipc-active.json"}) {
        const auto activePath = baseDir / activeName;
        std::error_code ec;
        if (std::filesystem::exists(activePath, ec) || std::filesystem::is_symlink(activePath, ec)) {
            std::string pCode, pMsg;
            auto disc = parseDiscoveryFile(activePath, pCode, pMsg);
            if (!pCode.empty() && pCode == "permission_denied") {
                errCode = pCode;
                errMsg = pMsg;
                return false;
            }
            if (disc.has_value() && isLive(*disc)) {
                outDiscovery = std::move(*disc);
                return true;
            }
            unlinkStale(activePath, disc, baseDir);
        }
    }

    std::vector<WindowDiscovery> live;
    std::set<std::string> seenIds;
    for (const auto& f : iterDiscoveryFiles(baseDir)) {
        std::string pCode, pMsg;
        auto disc = parseDiscoveryFile(f, pCode, pMsg);
        if (!pCode.empty() && pCode == "permission_denied") {
            errCode = pCode;
            errMsg = pMsg;
            return false;
        }
        if (!disc.has_value() || !isLive(*disc)) {
            unlinkStale(f, disc, baseDir);
            continue;
        }
        if (seenIds.insert(disc->windowId).second) {
            live.push_back(std::move(*disc));
        }
    }

    if (live.empty()) {
        errCode = "window_not_found";
        errMsg = "No live RawLab desktop window found";
        return false;
    }
    if (live.size() == 1) {
        outDiscovery = std::move(live.front());
        return true;
    }
    errCode = "ambiguous_window";
    errMsg = "Multiple live RawLab windows found; specify --window-id";
    return false;
}

inline std::string mapJsonRpcErrorCode(int rpcCode, const Json& errObj) {
    std::string reason;
    if (errObj.contains("data") && errObj.at("data").is_object() &&
        errObj.at("data").contains("reason") && errObj.at("data").at("reason").is_string()) {
        reason = errObj.at("data").at("reason").get<std::string>();
    }
    if (rpcCode == -32010 || reason == "user_revoked") return "user_revoked";
    if (rpcCode == -32011 || reason == "permission_denied") return "permission_denied";
    if (rpcCode == -32012 || reason == "unsupported") return "unsupported";
    if (rpcCode == -32013 || reason == "jump_confirmation_required") return "jump_confirmation_required";
    if (rpcCode == -32014 || reason == "user_declined_jump") return "user_declined_jump";
    if (rpcCode == -32015 || reason == "busy") return "busy";
    if (rpcCode == -32004) {
        return (reason == "ambiguous_window" || reason == "window_not_found") ? reason : "window_not_found";
    }
    if (rpcCode == -32601) return "method_not_found";
    if (rpcCode == -32602) return "invalid_params";
    return "processing_error";
}

inline bool sendNdjsonRequest(
    const std::string& endpoint,
    const std::string& frame,
    std::string& outLine,
    std::string& errCode,
    std::string& errMsg
) {
    if (frame.size() > kMaxFrameBytes) {
        errCode = "invalid_argument";
        errMsg = "IPC request exceeds max_frame_bytes";
        return false;
    }
#if defined(_WIN32)
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, endpoint.c_str(), -1, nullptr, 0);
    if (wlen <= 0) {
        errCode = "invalid_argument";
        errMsg = "Invalid named pipe endpoint";
        return false;
    }
    std::wstring wpipe(static_cast<size_t>(wlen), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, endpoint.c_str(), -1, wpipe.data(), wlen);
    if (!::WaitNamedPipeW(wpipe.c_str(), 5000)) {
        errCode = "window_not_found";
        errMsg = "Named pipe unavailable";
        return false;
    }
    HANDLE hPipe = ::CreateFileW(
        wpipe.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
        nullptr
    );
    if (hPipe == INVALID_HANDLE_VALUE) {
        errCode = "permission_denied";
        errMsg = "Cannot open desktop IPC named pipe";
        return false;
    }
    DWORD written = 0;
    const BOOL writeOk = ::WriteFile(hPipe, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr);
    if (!writeOk || written != frame.size()) {
        ::CloseHandle(hPipe);
        errCode = "processing_error";
        errMsg = "Failed writing IPC request";
        return false;
    }
    std::string buf;
    char chunk[65536];
    DWORD readBytes = 0;
    while (true) {
        const BOOL ok = ::ReadFile(hPipe, chunk, sizeof(chunk), &readBytes, nullptr);
        if (readBytes > 0) {
            buf.append(chunk, readBytes);
            if (buf.size() > kMaxFrameBytes) {
                ::CloseHandle(hPipe);
                errCode = "processing_error";
                errMsg = "IPC response exceeds max_frame_bytes";
                return false;
            }
            const auto nl = buf.find('\n');
            if (nl != std::string::npos) {
                outLine = buf.substr(0, nl);
                ::CloseHandle(hPipe);
                return true;
            }
        }
        if (!ok || readBytes == 0) break;
    }
    ::CloseHandle(hPipe);
    if (buf.empty()) {
        errCode = "processing_error";
        errMsg = "IPC peer closed connection without response";
        return false;
    }
    outLine = std::move(buf);
    return true;
#else
    if (!checkPosixPrivateFile(std::filesystem::u8path(endpoint), true, errCode, errMsg)) {
        return false;
    }
    if (endpoint.size() >= sizeof(sockaddr_un::sun_path)) {
        errCode = "invalid_argument";
        errMsg = "IPC UDS path exceeds maximum length";
        return false;
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        errCode = "processing_error";
        errMsg = "Failed to create Unix domain socket";
        return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, endpoint.data(), endpoint.size());
    addr.sun_path[endpoint.size()] = '\0';
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        errCode = "window_not_found";
        errMsg = "Failed connecting to desktop IPC socket";
        return false;
    }
    std::size_t totalSent = 0;
    while (totalSent < frame.size()) {
        const ssize_t sent = ::send(fd, frame.data() + totalSent, frame.size() - totalSent, 0);
        if (sent <= 0) {
            ::close(fd);
            errCode = "processing_error";
            errMsg = "Failed sending IPC request";
            return false;
        }
        totalSent += static_cast<std::size_t>(sent);
    }
    std::string buf;
    char chunk[65536];
    while (true) {
        pollfd pfd{fd, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, 30000);
        if (pr <= 0) {
            ::close(fd);
            errCode = "processing_error";
            errMsg = pr == 0 ? "IPC request timed out" : "IPC poll failed";
            return false;
        }
        const ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        buf.append(chunk, static_cast<std::size_t>(n));
        if (buf.size() > kMaxFrameBytes) {
            ::close(fd);
            errCode = "processing_error";
            errMsg = "IPC response exceeds max_frame_bytes";
            return false;
        }
        const auto nl = buf.find('\n');
        if (nl != std::string::npos) {
            outLine = buf.substr(0, nl);
            ::close(fd);
            return true;
        }
    }
    ::close(fd);
    if (buf.empty()) {
        errCode = "processing_error";
        errMsg = "IPC peer closed connection without response";
        return false;
    }
    outLine = std::move(buf);
    return true;
#endif
}

inline IpcCallResult callWindowTakeover(
    const std::string& method,
    const Json& paramsIn,
    const std::string& windowId,
    const std::string& ipcDirOverride
) {
    IpcCallResult out;
    static const std::set<std::string> kAllowedMethods = {
        "capabilities", "get_state", "apply_edits", "render_preview", "get_scopes", "release", "stop"
    };
    if (kAllowedMethods.find(method) == kAllowedMethods.end()) {
        out.errorCode = "unsupported";
        out.errorMessage = "Unsupported IPC takeover method: " + method;
        return out;
    }
    WindowDiscovery disc;
    if (!discoverWindowSession(windowId, ipcDirOverride, disc, out.errorCode, out.errorMessage)) {
        return out;
    }
    Json params = paramsIn.is_object() ? paramsIn : Json::object();
    params["_auth"] = Json{{"token", disc.token}};
    if (!params.contains("window_id")) {
        params["window_id"] = disc.windowId;
    }
    const Json req = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", method},
        {"params", std::move(params)},
    };
    const std::string frame = req.dump(-1, ' ', false, Json::error_handler_t::strict) + "\n";
    std::string rawLine;
    if (!sendNdjsonRequest(disc.endpoint, frame, rawLine, out.errorCode, out.errorMessage)) {
        return out;
    }
    Json resp = Json::parse(rawLine, nullptr, false);
    if (resp.is_discarded() || !resp.is_object() ||
        resp.value("jsonrpc", std::string{}) != "2.0" ||
        !resp.contains("id") || !resp.at("id").is_number_integer() || resp.at("id").get<int>() != 1) {
        out.errorCode = "processing_error";
        out.errorMessage = "Invalid JSON-RPC 2.0 response from desktop IPC";
        return out;
    }
    if (resp.contains("error") && !resp.at("error").is_null()) {
        const Json& errObj = resp.at("error");
        if (!errObj.is_object()) {
            out.errorCode = "processing_error";
            out.errorMessage = "Malformed JSON-RPC error object";
            return out;
        }
        const int rpcCode = errObj.contains("code") && errObj.at("code").is_number_integer()
            ? errObj.at("code").get<int>()
            : -32603;
        out.errorCode = mapJsonRpcErrorCode(rpcCode, errObj);
        out.errorMessage = errObj.value("message", std::string("Local IPC RPC failed"));
        if (errObj.contains("data")) out.errorData = errObj.at("data");
        return out;
    }
    if (!resp.contains("result") || !resp.at("result").is_object()) {
        out.errorCode = "processing_error";
        out.errorMessage = "JSON-RPC result must be an object";
        return out;
    }
    out.ok = true;
    out.result = resp.at("result");
    return out;
}

}
}
