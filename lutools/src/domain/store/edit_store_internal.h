#pragma once

#include "domain/store/edit_store_sqlite.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace store {

// Android edits.properties helpers (edit_store_android_props.cpp)
struct ParsedProperties {
    std::map<std::string, std::string> entries;
    std::map<std::string, std::string> malformedEntries;
};

bool decodeBase64UrlNoPad(const std::string& input, std::string& outBytes);
std::string encodeBase64UrlNoPad(const std::string& bytes);
bool isValidUtf8Strict(const std::string& s);
void appendUtf8Codepoint(std::string& out, uint32_t cp);
void requireValidUtf8(const std::string& s, const char* fieldName);
void requireValidPhotoKey(const std::string& photoKey);
std::vector<std::string> splitPreserveEmpty(const std::string& s, char delim);
double parseStrictFiniteDouble(const std::string& tok, const char* errMsg);
int64_t parseStrictInt64(const std::string& tok, const char* errMsg);
ParsedProperties parseJavaPropertiesLatin1(const std::string& bytes);

// Legacy canonicalization & snapshot helpers (edit_store_legacy_canon.cpp)
std::optional<int64_t> parseUpdatedAtMs(const Json& stateObj);
bool isSupportedMacOrIosSettings(const Json& settings);
bool isSupportedWindowsSettings(const Json& settings);
std::pair<Json, Json> canonicalizeAppleState(const Json& stateObj, bool isIos, Json* outUnknownSettings = nullptr);
std::pair<Json, Json> canonicalizeWindowsRecord(const Json& recObj);
std::pair<Json, Json> canonicalizeAndroidPropertiesRecord(const std::unordered_map<std::string, std::string>& fields);
Json buildWindowsFallbackRecordFromCanonical(const Json& idJ, const Json& stJ);
void stripKnownWave2UnknownSettings(Json& unknownSlices, bool isWindows);
void mergeUnknownSlices(Json& dst, const Json& src);
std::string sanitizeUtf8StringField(const std::string& s);
std::string safeRawUnusableBlobForJson(const std::string& rawBytes);
std::string dumpSafeJson(const Json& j);
Json canonicalizeAndValidateSnapshotPayload(const Json& rawPayload, const std::string& rendition, bool isIos);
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
    std::string& outReason);
Json snapshotEntryToJson(
    const std::string& snapshotId,
    const std::string& photoKey,
    const std::string& rendition,
    const std::string& name,
    int64_t schemaVersion,
    const Json& payload,
    int64_t createdAt,
    int64_t updatedAt);

} // namespace store
} // namespace sony2fuji
