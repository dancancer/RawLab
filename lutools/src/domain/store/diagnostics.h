#pragma once

#include "nlohmann/json.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sony2fuji::diagnostics {

using Json = nlohmann::json;

inline constexpr size_t kMaxBreadcrumbs = 500;
inline constexpr size_t kMaxBreadcrumbBytes = 450000;
inline constexpr size_t kPreservedHeadCount = 10;
inline constexpr size_t kDefaultErrorCapacity = 64;
inline constexpr size_t kSlsMaxChunkBytes = 200000;
inline constexpr size_t kSlsMaxChunks = 4;
inline constexpr size_t kSlsMaxTotalBodyBytes = 950000;

enum class DiagnosticErrorKind {
    InvalidArgument,
    EmptyDiagnostics,
    InvalidEndpoint,
    PayloadTooLarge,
};

struct DiagnosticError : public std::runtime_error {
    DiagnosticErrorKind kind;
    DiagnosticError(DiagnosticErrorKind k, const std::string& msg)
        : std::runtime_error(msg), kind(k) {}
};

struct DiagnosticEnvironment {
    std::string platform = "unknown";
    std::string appVersion = "unknown";
    std::string build = "unknown";
    std::string osVersion = "unknown";
    std::string deviceModel = "unknown";

    Json toJson() const;
    static DiagnosticEnvironment fromJson(const Json& j);
};

struct DiagnosticBreadcrumb {
    std::string timestamp;
    int seq = 0;
    std::string level = "info"; // "info" | "warn" | "error"
    std::string category;
    std::string stage;
    std::string message;
    std::map<std::string, std::string> context;

    Json toJson() const;
    static DiagnosticBreadcrumb fromJson(const Json& j);
};

struct DiagnosticErrorCode {
    std::string domain = "unknown";
    int64_t code = 0;
};

struct DiagnosticErrorEvent {
    std::string timestamp;
    DiagnosticEnvironment environment;
    std::string operation;
    std::string stage;
    std::optional<std::string> attemptId;
    std::string outcome = "failed";
    std::map<std::string, std::string> context;
    bool hasError = true;
    DiagnosticErrorCode error;
    std::optional<int> nativeStatus;
    std::optional<int> nativeReason;
    std::optional<int> nativeField;
    std::vector<DiagnosticErrorCode> underlying;

    Json toJson() const;
};

struct DiagnosticReportBundle {
    std::string reportId;
    Json manifest;
    std::string manifestJson;
    std::string breadcrumbsJsonl;
    std::string recentErrorsJson;
    std::string readmeText;
};

// RL-YYYYMMDD-XXXXXXXX generator & validator
std::string generateReportId(int64_t epochSeconds = -1);
bool isValidReportId(const std::string& value) noexcept;

// Deterministic linear-time redactor (zero std::regex).
struct DiagnosticRedactor {
    static std::string cleanText(
        const std::string& input,
        size_t maxLength = 512,
        const std::vector<std::pair<std::string, std::string>>& extraPaths = {});

    static std::optional<std::string> cleanUserNote(
        const std::optional<std::string>& note,
        const std::vector<std::pair<std::string, std::string>>& extraPaths = {});

    static std::string cleanIdentifier(const std::string& value, const std::string& fallback = "unknown");

    // 33-extension subset (without cube/dcp) matching ErrorDiagnostics.swift
    static std::string allowedExtension(const std::string& suffix);

    // Strips dyn.* and validates extension/declaredType
    static std::map<std::string, std::string> redactedContext(const std::map<std::string, std::string>& values);

    // Applies redactedContext + sorts + truncates to max 24 keys + cleanIdentifier/cleanText
    static std::map<std::string, std::string> cleanContext(
        const std::map<std::string, std::string>& raw,
        const std::vector<std::pair<std::string, std::string>>& extraPaths = {});
};

// Bounded breadcrumb ring buffer + error event store + bundle builder.
class DiagnosticSessionStore {
public:
    explicit DiagnosticSessionStore(
        DiagnosticEnvironment env = {},
        size_t maxBreadcrumbs = kMaxBreadcrumbs,
        size_t maxBreadcrumbBytes = kMaxBreadcrumbBytes,
        size_t errorCapacity = kDefaultErrorCapacity);

    void setEnvironment(DiagnosticEnvironment env) { env_ = std::move(env); }
    const DiagnosticEnvironment& environment() const noexcept { return env_; }
    void setExtraPaths(std::vector<std::pair<std::string, std::string>> paths) { extraPaths_ = std::move(paths); }

    void setSessionMeta(std::string sessionId, std::string startedAtIso, bool recordingActive);
    void setRecordingActive(bool active) noexcept { recordingActive_ = active; }

    void addBreadcrumb(
        const std::string& level,
        const std::string& category,
        const std::string& stage,
        const std::string& message,
        const std::map<std::string, std::string>& context = {},
        const std::string& timestampIso = "");

    void recordError(
        const std::string& operation,
        const std::string& stage,
        const std::string& domain,
        int64_t code,
        const std::map<std::string, std::string>& context = {},
        std::optional<int> nativeStatus = std::nullopt,
        std::optional<int> nativeReason = std::nullopt,
        std::optional<int> nativeField = std::nullopt,
        const std::vector<DiagnosticErrorCode>& underlying = {},
        const std::string& timestampIso = "");

    void clear();

    size_t breadcrumbCount() const noexcept { return breadcrumbs_.size(); }
    int droppedBreadcrumbs() const noexcept { return droppedBreadcrumbs_; }
    size_t errorCount() const noexcept;
    const std::vector<DiagnosticBreadcrumb>& breadcrumbs() const noexcept { return breadcrumbs_; }

    DiagnosticReportBundle buildBundle(
        const std::optional<std::string>& userNote = std::nullopt,
        const std::string& reportIdOverride = "",
        const std::string& createdAtIso = "") const;

private:
    DiagnosticEnvironment env_;
    std::vector<std::pair<std::string, std::string>> extraPaths_;
    size_t maxBreadcrumbs_;
    size_t maxBreadcrumbBytes_;
    size_t errorCapacity_;
    std::string sessionId_;
    std::string sessionStartedAt_;
    bool recordingActive_ = false;
    int nextSeq_ = 1;
    int droppedBreadcrumbs_ = 0;
    std::vector<DiagnosticBreadcrumb> breadcrumbs_;
    std::vector<DiagnosticErrorEvent> errors_;

    void trimBreadcrumbsLocked();
    std::string encodeBreadcrumbsJsonl() const;
};

// SLS WebTracking validation & payload builder
bool isValidSlsEndpoint(const std::string& url, bool allowLoopback = false) noexcept;
std::string validateSlsEndpoint(const std::string& url, bool allowLoopback = false);
Json buildSlsPayload(const DiagnosticReportBundle& bundle);

} // namespace sony2fuji::diagnostics
