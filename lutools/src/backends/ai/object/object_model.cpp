#include "backends/ai/object/object_networks.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

namespace sony2fuji::ai {
namespace {

namespace fs = std::filesystem;

// 只比大小：校验和在安装时查过，每次打开都算一遍太慢。
bool sameSize(const fs::path& file, const nlohmann::json& record) {
    return fs::is_regular_file(file) && fs::file_size(file) == record.at("bytes").get<uint64_t>();
}

// 与别的 AI 模型包写法相同：一个文件写 file，编译好的 Core ML 文件夹写 directory 加 files。对不上返回空串。
std::string findPart(const fs::path& root, const nlohmann::json& part) {
    const auto child = [](const fs::path& parent, const nlohmann::json& name) { return parent / fs::u8path(name.get<std::string>()); };
    if (part.contains("file")) {
        const fs::path file = child(root, part.at("file"));
        return sameSize(file, part) ? file.u8string() : std::string();
    }
    const fs::path directory = child(root, part.at("directory"));
    for (const auto& record : part.at("files"))
        if (!sameSize(child(directory, record.at("path")), record)) return {};
    return directory.u8string();
}

}

std::optional<ObjectModel> findObjectModel(const std::string& directory, const std::string& form) {
    if (directory.empty()) return std::nullopt;
    try {
        const fs::path root = fs::u8path(directory);
        std::ifstream stream(root / "manifest.json", std::ios::binary);
        const auto manifest = nlohmann::json::parse(stream);
        if (manifest.at("protocol") != "rawlab-object-mask-v1" || manifest.at("form") != form ||
            manifest.at("input_size") != object::kNetworkSize) return std::nullopt;
        ObjectModel model{findPart(root, manifest.at("encoder")), findPart(root, manifest.at("decoder"))};
        if (model.encoder.empty() || model.decoder.empty()) return std::nullopt;
        return model;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}
}
