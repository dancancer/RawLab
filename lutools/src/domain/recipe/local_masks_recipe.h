#pragma once

#include "domain/effects/photo_local_masks.h"
#include "sony2fuji/edit_recipe.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sony2fuji {

inline constexpr uint32_t kLocalMasksSchemaVersion = 22u;
inline constexpr uint32_t kRasterMaskSchemaVersion = 28u;

struct LocalMaskKindSpec {
    MaskComponentKind kind;
    const char* name;        // JSON kind
    const char* variantKey;  // 该类参数所在的 JSON 键
};

// 名称未知时返回 nullptr。
const LocalMaskKindSpec* findLocalMaskKind(const std::string& name) noexcept;
// 枚举越界时抛 std::invalid_argument。
const LocalMaskKindSpec& localMaskKindSpec(EditMaskComponentKind kind);

bool hasRasterMask(const EditLocalMaskStackConfig& stack) noexcept;
bool hasRasterMask(const LocalMaskStackOptions& stack) noexcept;
// 接受任意 JSON；不是 local_masks 形状时返回 false。
bool hasRasterMaskJson(const nlohmann::json& localMasks) noexcept;

// 客户端 settings JSON 写入蒙版/修复后校正版本字段：有蒙版或修复时至少 22，含 raster 时至少 28；
// touched 且内容已不需要该版本时撤回（22 删除字段，28 退回 27）。
void syncLocalMaskSchemaVersion(nlohmann::json& settings, const char* versionKey, const char* localMasksKey,
                                const char* spotHealKey, bool touched);

// 以下解码入口都先向 budget 申请额度再解压；失败抛 std::invalid_argument。
RasterMask rasterMaskFromEdit(const EditRasterMaskConfig& config, const std::string& path, RasterMaskBudget& budget);
EditRasterMaskConfig rasterMaskToEdit(const RasterMask& mask);
RasterMask parseRasterMaskJson(const nlohmann::json& node, const std::string& path, RasterMaskBudget& budget);
nlohmann::json rasterMaskToJson(const EditRasterMaskConfig& config);

// RFB1 LocalMasks 载荷里 kind=6 之后的部分：u32 width, u32 height, f32 feather, 4 x f32 rect,
// label source, u32 dataLen, data。
void appendRasterMaskBlob(std::vector<uint8_t>& out, const RasterMask& mask);
bool decodeRasterMaskBlob(const uint8_t* data, size_t size, size_t& pos, RasterMaskBudget& budget, RasterMask& out);

}
