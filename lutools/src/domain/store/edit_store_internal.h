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
// JSON 里有没有图像蒙版，或只有图像蒙版才写的字段。
bool mentionsRaster(const Json& node);
// 编辑记录或快照内容里的设置（Settings 或 [state.]settings，与 canonicalizeAndValidateSnapshotPayload 一致），以及其中的蒙版；
// 没有时为空指针。Windows 写入的记录和快照混用两种大小写（settings.LocalMasks），两种都要认。
Json* settingsInEdit(Json& edit);
Json* localMasksInEdit(Json& edit);
// 代理看到的蒙版不含 raster.data，送回时也就没有。true 表示有这样的图像蒙版，要先补齐才能校验。
bool lacksRasterData(const Json& localMasks);
// 照片当前的编辑记录和 localMasks 里都没有图像蒙版时什么也不做，返回 false。
// 否则按图层 id 和组件 id 从编辑记录补齐 data 并返回 true，由调用方再校验；送回的其他 raster 字段必须与那张蒙版一致，
// 找不到唯一对应的蒙版，或图层漏写 components（写成空列表是明确删除）而那里有图像蒙版时抛 StoreError。
// 没有 id 的图层和组件补上空着的 id；同一列表里两项同 id 时也抛 StoreError。
bool fillRasterMaskData(Json& localMasks, const std::string& storedEdit);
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

}
}
