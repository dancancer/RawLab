#include "domain/recipe/local_masks_recipe.h"

#include "domain/effects/raster_mask_codec.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace sony2fuji {
namespace {

using Json = nlohmann::json;

constexpr LocalMaskKindSpec kKinds[] = {
    {MaskComponentKind::LinearGradient, "linear_gradient", "linear"},
    {MaskComponentKind::RadialGradient, "radial_gradient", "radial"},
    {MaskComponentKind::Brush, "brush", "brush"},
    {MaskComponentKind::LuminanceRange, "luminance_range", "luminance_range"},
    {MaskComponentKind::ColorRange, "color_range", "color_range"},
    {MaskComponentKind::LowSatProtect, "low_sat_protect", "low_sat_protect"},
    {MaskComponentKind::Raster, "raster", "raster"},
};

void writeU32LE(std::vector<uint8_t>& out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

bool readU32LE(const uint8_t* data, size_t size, size_t& pos, uint32_t& out) noexcept {
    if (size - pos < 4u) return false;
    out = 0u;
    for (int shift = 0; shift < 32; shift += 8) out |= static_cast<uint32_t>(data[pos++]) << shift;
    return true;
}

void writeF32LE(std::vector<uint8_t>& out, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    writeU32LE(out, bits);
}

bool readF32LE(const uint8_t* data, size_t size, size_t& pos, float& out) noexcept {
    uint32_t bits = 0;
    if (!readU32LE(data, size, pos, bits)) return false;
    std::memcpy(&out, &bits, sizeof(out));
    return true;
}

bool readText(const uint8_t* data, size_t size, size_t& pos, size_t maxBytes, std::string& out) {
    uint32_t length = 0;
    if (!readU32LE(data, size, pos, length) || length > maxBytes || size - pos < length) return false;
    out.assign(reinterpret_cast<const char*>(data + pos), length);
    pos += length;
    return true;
}

void appendText(std::vector<uint8_t>& out, const std::string& text) {
    writeU32LE(out, static_cast<uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

uint32_t readDimension(const Json& node, const char* key, const std::string& path) {
    if (!node.contains(key)) throw std::invalid_argument(path + "." + key + " is required");
    const Json& value = node.at(key);
    if (!value.is_number_integer()) throw std::invalid_argument(path + "." + key + " must be an integer");
    const double number = value.get<double>();
    if (number < 1.0 || number > static_cast<double>(kRasterMaskMaxDimension)) {
        throw std::invalid_argument(path + "." + key + " is out of range");
    }
    return static_cast<uint32_t>(number);
}

std::string readString(const Json& node, const char* key, const std::string& path) {
    if (!node.contains(key)) throw std::invalid_argument(path + "." + key + " is required");
    if (!node.at(key).is_string()) throw std::invalid_argument(path + "." + key + " must be a string");
    return node.at(key).get<std::string>();
}

std::array<float, 4> readRect(const Json& value, const std::string& path) {
    std::array<float, 4> rect{};
    const bool numbers = value.is_array() && value.size() == rect.size() &&
        std::all_of(value.begin(), value.end(), [](const Json& edge) {
            return edge.is_number() && edge.get<double>() >= 0.0 && edge.get<double>() <= 1.0;
        });
    if (!numbers) throw std::invalid_argument(path + ".rect must be four numbers within 0..1");
    std::transform(value.begin(), value.end(), rect.begin(), [](const Json& edge) { return edge.get<float>(); });
    return rect;
}

template <typename Stack, typename Kind>
bool stackHasKind(const Stack& stack, Kind kind) noexcept {
    return std::any_of(stack.layers.begin(), stack.layers.end(), [&](const auto& layer) {
        return std::any_of(layer.components.begin(), layer.components.end(),
                           [&](const auto& component) { return component.kind == kind; });
    });
}

}

const LocalMaskKindSpec* findLocalMaskKind(const std::string& name) noexcept {
    const auto it = std::find_if(std::begin(kKinds), std::end(kKinds), [&](const auto& spec) { return name == spec.name; });
    return it == std::end(kKinds) ? nullptr : &*it;
}

const LocalMaskKindSpec& localMaskKindSpec(EditMaskComponentKind kind) {
    const auto it = std::find_if(std::begin(kKinds), std::end(kKinds), [&](const auto& spec) {
        return static_cast<uint32_t>(spec.kind) == static_cast<uint32_t>(kind);
    });
    if (it == std::end(kKinds)) throw std::invalid_argument("Invalid local mask component kind");
    return *it;
}

bool hasRasterMask(const EditLocalMaskStackConfig& stack) noexcept {
    return stackHasKind(stack, EditMaskComponentKind::Raster);
}

bool hasRasterMask(const LocalMaskStackOptions& stack) noexcept {
    return stackHasKind(stack, MaskComponentKind::Raster);
}

bool hasRasterMaskJson(const Json& localMasks) noexcept {
    const auto arrayAt = [](const Json& node, const char* key) -> const Json* {
        if (!node.is_object()) return nullptr;
        const auto it = node.find(key);
        return it != node.end() && it->is_array() ? &*it : nullptr;
    };
    const Json* layers = arrayAt(localMasks, "layers");
    if (!layers) return false;
    for (const Json& layer : *layers) {
        const Json* components = arrayAt(layer, "components");
        if (!components) continue;
        for (const Json& component : *components) {
            if (!component.is_object()) continue;
            const auto kind = component.find("kind");
            if (kind != component.end() && kind->is_string() && *kind == "raster") return true;
        }
    }
    return false;
}

void syncLocalMaskSchemaVersion(Json& settings, const char* versionKey, const char* localMasksKey,
                                const char* spotHealKey, bool touched) {
    const auto masks = settings.find(localMasksKey);
    const bool hasRaster = masks != settings.end() && hasRasterMaskJson(*masks);
    const auto version = settings.find(versionKey);
    const bool numeric = version != settings.end() && version->is_number_integer();
    if (touched && !hasRaster && numeric && *version == kRasterMaskSchemaVersion) {
        *version = kRasterMaskSchemaVersion - 1u;
        return;
    }
    if (masks != settings.end() || settings.contains(spotHealKey)) {
        const uint32_t required = hasRaster ? kRasterMaskSchemaVersion : kLocalMasksSchemaVersion;
        if (version == settings.end() || (numeric && version->get<int>() < static_cast<int>(required))) {
            settings[versionKey] = required;
        }
    } else if (touched && numeric && *version == kLocalMasksSchemaVersion) {
        settings.erase(version);
    }
}

RasterMask rasterMaskFromEdit(const EditRasterMaskConfig& config, const std::string& path, RasterMaskBudget& budget) {
    if (!RasterMask::validSource(config.source)) {
        throw std::invalid_argument(path + ".source must be at most 64 printable ASCII characters");
    }
    if (!budget.admit(config.width, config.height, config.data.size())) {
        throw std::invalid_argument(path + " exceeds raster mask size limits");
    }
    const char* error = nullptr;
    RasterMask mask;
    mask.image = decodeRasterMask(config.width, config.height, config.data, &error, config.feather, config.rect);
    if (!mask.image) throw std::invalid_argument(path + "." + error);
    mask.source = config.source;
    return mask;
}

EditRasterMaskConfig rasterMaskToEdit(const RasterMask& mask) {
    EditRasterMaskConfig out;
    if (mask.image) {
        out.width = mask.image->width;
        out.height = mask.image->height;
        out.data = mask.image->data;
        out.feather = mask.image->feather;
        out.rect = mask.image->rect;
    }
    out.source = mask.source;
    return out;
}

RasterMask parseRasterMaskJson(const Json& node, const std::string& path, RasterMaskBudget& budget) {
    if (!node.is_object()) throw std::invalid_argument(path + " must be an object");
    for (const auto& item : node.items()) {
        const std::string& key = item.key();
        if (key != "width" && key != "height" && key != "encoding" && key != "data" && key != "source" &&
            key != "feather" && key != "rect") {
            throw std::invalid_argument(path + "." + key + " is unsupported");
        }
    }
    EditRasterMaskConfig config;
    config.width = readDimension(node, "width", path);
    config.height = readDimension(node, "height", path);
    if (readString(node, "encoding", path) != kRasterMaskEncoding) {
        throw std::invalid_argument(path + ".encoding must be zlib-r8");
    }
    config.data = readString(node, "data", path);
    if (node.contains("source")) config.source = readString(node, "source", path);
    if (node.contains("feather")) {
        if (!node.at("feather").is_number()) throw std::invalid_argument(path + ".feather must be a number");
        config.feather = node.at("feather").get<float>();
    }
    if (node.contains("rect")) config.rect = readRect(node.at("rect"), path);
    return rasterMaskFromEdit(config, path, budget);
}

Json rasterMaskToJson(const EditRasterMaskConfig& config) {
    Json out = {
        {"width", config.width},
        {"height", config.height},
        {"encoding", kRasterMaskEncoding},
        {"data", config.data},
    };
    if (!config.source.empty()) out["source"] = config.source;
    if (config.feather != 0.0f) out["feather"] = config.feather;
    if (config.rect != kRasterMaskWholePhoto) out["rect"] = config.rect;
    return out;
}

void appendRasterMaskBlob(std::vector<uint8_t>& out, const RasterMask& mask) {
    const EditRasterMaskConfig config = rasterMaskToEdit(mask);
    writeU32LE(out, config.width);
    writeU32LE(out, config.height);
    writeF32LE(out, config.feather);
    for (const float edge : config.rect) writeF32LE(out, edge);
    appendText(out, config.source);
    appendText(out, config.data);
}

bool decodeRasterMaskBlob(const uint8_t* data, size_t size, size_t& pos, RasterMaskBudget& budget, RasterMask& out) {
    EditRasterMaskConfig config;
    if (!readU32LE(data, size, pos, config.width) || !readU32LE(data, size, pos, config.height) ||
        !readF32LE(data, size, pos, config.feather) ||
        !std::all_of(config.rect.begin(), config.rect.end(), [&](float& edge) { return readF32LE(data, size, pos, edge); }) ||
        !readText(data, size, pos, kRasterMaskMaxSourceBytes, config.source) ||
        !readText(data, size, pos, kRasterMaskMaxDataChars, config.data) ||
        !RasterMask::validSource(config.source) ||
        !budget.admit(config.width, config.height, config.data.size())) {
        return false;
    }
    out.image = decodeRasterMask(config.width, config.height, std::move(config.data), nullptr, config.feather, config.rect);
    out.source = std::move(config.source);
    return out.image != nullptr;
}

}
