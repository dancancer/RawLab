#include "domain/recipe/adjustment_transfer.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/edit_recipe_transfer.h"
#include "sony2fuji/processing_version.h"
#include "nlohmann/json.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace sony2fuji;
using Json = nlohmann::json;

static void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

int main() {
    try {
        Json document = {{"schema_version", 5}, {"processing", {{"family", "rawlab"}, {"version", 2}, {"quality", "standard"}}},
            {"input", {{"path", "input.dng"}}}, {"edits", {{"exposure", {{"mode", "sensor"}}}}},
            {"output", {{"path", "output.png"}, {"format", "png"}}}};
        EditRecipe recipe;
        std::string error;
        require(parseEditRecipe(document.dump(), recipe, error), "v5 processing recipe: " + error);
        require(Json::parse(serializeEditRecipe(recipe)).at("processing") == document.at("processing"),
                "processing identity survives normalization");
        require(recipe.processingVersion == SONY2FUJI_PROCESSING_C5_V2, "v5 selects current core");
        document["processing"]["version"] = 3;
        require(parseEditRecipe(document.dump(), recipe, error) &&
                recipe.processingVersion == SONY2FUJI_PROCESSING_BASIC_V3, "v5 selects basic controls v3");
        require(Json::parse(serializeEditRecipe(recipe)).at("processing") == document.at("processing"),
                "v3 identity survives normalization");
        document["processing"]["version"] = 4;
        require(parseEditRecipe(document.dump(), recipe, error) &&
                recipe.processingVersion == SONY2FUJI_PROCESSING_FRONTEND_V4, "v5 selects front end v4: " + error);
        require(Json::parse(serializeEditRecipe(recipe)).at("processing") == document.at("processing"),
                "v4 identity survives normalization");
        {
            require(recipeToTransferPayload(recipe).at("source").at("processing_version") == 4,
                    "a v4 recipe transfers as v4");
            auto detailOff = recipe;
            detailOff.rawDetail = false;
            const Json offPayload = recipeToTransferPayload(detailOff);
            require(offPayload.at("source").at("processing_version") == 4 && offPayload.dump().find("raw_detail") ==
                        std::string::npos,
                    "transfer payloads never carry raw_detail");
            auto v5 = recipe;
            v5.processingVersion = SONY2FUJI_PROCESSING_BASIC_V5;
            require(recipeToTransferPayload(v5).at("source").at("processing_version") == 5,
                    "a v5 recipe transfers as v5");
            bool refused = false;
            auto v6 = recipe;
            v6.processingVersion = static_cast<decltype(v6.processingVersion)>(6);
            try {
                recipeToTransferPayload(v6);
            } catch (const transfer::TransferError& error) {
                refused = error.reason == transfer::TransferErrorReason::UnsupportedVersion;
            }
            require(refused, "transfer payload refuses v6 as an unsupported version instead of downgrading it");
            auto v3 = recipe;
            v3.processingVersion = SONY2FUJI_PROCESSING_BASIC_V3;
            require(recipeToTransferPayload(v3).at("source").at("processing_version") == 3,
                    "the same recipe at v3 still transfers");
            sony2fuji_blob payload{}, failure{};
            const auto status = sony2fuji_edit_recipe_to_transfer_payload_json(document.dump().c_str(), &payload,
                                                                              &failure);
            const auto transferred = status == SONY2FUJI_STATUS_OK
                ? Json::parse(std::string(static_cast<const char*>(payload.data), payload.size_bytes))
                : Json();
            sony2fuji_release_blob(&payload);
            sony2fuji_release_blob(&failure);
            require(status == SONY2FUJI_STATUS_OK && transferred.at("source").at("processing_version") == 4,
                    "C ABI transfers a v4 recipe");
            Json parsedPayload = recipeToTransferPayload(recipe);
            require(transfer::TransferPayload::parseAndValidate(parsedPayload).source.processingVersion == 4,
                    "a v4 transfer payload validates");
            parsedPayload["source"]["processing_version"] = 5;
            require(transfer::TransferPayload::parseAndValidate(parsedPayload).source.processingVersion == 5,
                    "a v5 transfer payload validates");
            parsedPayload["source"]["processing_version"] = 6;
            bool rejected = false;
            try {
                (void)transfer::TransferPayload::parseAndValidate(parsedPayload);
            } catch (const transfer::TransferError&) {
                rejected = true;
            }
            require(rejected, "a v6 transfer payload is rejected");
            static_assert(kMaxProcessingVersion == static_cast<int>(SONY2FUJI_PROCESSING_BASIC_V5),
                          "kMaxProcessingVersion must match C ABI max processing version");

            // 导出的转移参数只保留文件名，不含目录分隔符、用户名或盘符（支持 POSIX、Windows 反斜杠、中文与表情符号）。
            struct PathCase { const char* input; const char* expected; };
            const std::vector<PathCase> pathCases = {
                {"/Users/alice_secret/Photos/DSC06271.ARW", "DSC06271.ARW"},
                {"/Users/小王/旅行照片/摄影样片_🌅.ARW", "摄影样片_🌅.ARW"},
                {"C:\\Users\\bob_secret\\照片\\日落🌅.DNG", "日落🌅.DNG"},
                {"D:sample.ARW", "sample.ARW"},
                {"\\\\server\\share\\shot.ARW", "shot.ARW"},
                {"C:\\", "photo"},
                {"/", "photo"},
                {"..", "photo"},
            };
            for (const auto& pc : pathCases) {
                auto fullRecipe = recipe;
                fullRecipe.inputPath = pc.input;
                auto bareRecipe = recipe;
                bareRecipe.inputPath = pc.expected;
                const Json fullOut = recipeToTransferPayload(fullRecipe);
                const Json bareOut = recipeToTransferPayload(bareRecipe);
                require(fullOut.at("source").at("identifier") == pc.expected,
                        std::string("SDR recipeToTransferPayload strips path to filename for ") + pc.input);
                require(fullOut == bareOut,
                        std::string("SDR recipeToTransferPayload matches bare filename byte-for-byte for ") + pc.input);
                const std::string dumped = fullOut.dump();
                require(dumped.find("alice_secret") == std::string::npos &&
                        dumped.find("bob_secret") == std::string::npos &&
                        dumped.find("C:") == std::string::npos &&
                        dumped.find("D:") == std::string::npos,
                        std::string("SDR transfer JSON leaks path metadata for ") + pc.input);
            }
            // HDR recipeToTransferPayload 同样剥离路径。
            EditRecipe hdrFull = recipe;
            hdrFull.hdr = HDRRecipeSettings{};
            hdrFull.hdr->processingVersion = 10;
            hdrFull.hdr->inputType = "raw";
            hdrFull.inputPath = "C:\\Users\\hdr_secret\\照片\\日落🌅.DNG";
            EditRecipe hdrBare = hdrFull;
            hdrBare.inputPath = "日落🌅.DNG";
            const Json hdrOut = recipeToTransferPayload(hdrFull);
            require(hdrOut.at("source").at("identifier") == "日落🌅.DNG",
                    "HDR recipeToTransferPayload strips path to filename");
            require(hdrOut == recipeToTransferPayload(hdrBare),
                    "HDR recipeToTransferPayload matches bare filename");
        }
        document["processing"]["version"] = 5;
        require(parseEditRecipe(document.dump(), recipe, error) &&
                recipe.processingVersion == SONY2FUJI_PROCESSING_BASIC_V5, "v5 selects basic v5: " + error);
        require(Json::parse(serializeEditRecipe(recipe)).at("processing") == document.at("processing"),
                "v5 identity survives normalization");
        document["processing"]["version"] = 3;
        require(parseEditRecipe(document.dump(), recipe, error), "back to v3");
        const auto unchanged = serializeEditRecipe(recipe);
        for (const Json& invalid : std::vector<Json>{nullptr, Json::array(), 2,
                 {{"family", "other"}, {"version", 1}, {"quality", "standard"}},
                 {{"family", "rawlab"}, {"version", 0}, {"quality", "standard"}},
                 {{"family", "rawlab"}, {"version", 6}, {"quality", "standard"}},
                 {{"family", "rawlab"}, {"version", true}, {"quality", "standard"}},
                 {{"family", "rawlab"}, {"version", 1.0}, {"quality", "standard"}},
                 {{"family", "rawlab"}, {"version", 1}, {"quality", "fast"}},
                 {{"family", "rawlab"}, {"version", 1}},
                 {{"family", "rawlab"}, {"version", 1}, {"quality", "standard"}, {"extra", 0}}}) {
            auto bad = document;
            bad["processing"] = invalid;
            require(!parseEditRecipe(bad.dump(), recipe, error) && !error.empty(), "unsupported processing rejected");
            require(serializeEditRecipe(recipe) == unchanged, "invalid processing preserves destination");
        }
        auto missing = document;
        missing.erase("processing");
        require(!parseEditRecipe(missing.dump(), recipe, error), "v5 requires processing");
        for (uint32_t version = 1; version <= 4; ++version) {
            auto old = missing;
            old["schema_version"] = version;
            require(parseEditRecipe(old.dump(), recipe, error), "old schema accepted");
            require(recipe.processingVersion == SONY2FUJI_PROCESSING_LEGACY &&
                    !Json::parse(serializeEditRecipe(recipe)).contains("processing"), "old schema remains legacy");
            old["processing"] = document.at("processing");
            require(!parseEditRecipe(old.dump(), recipe, error), "old schema rejects new field");
            for (const auto current : {SONY2FUJI_PROCESSING_C5_V2, SONY2FUJI_PROCESSING_FRONTEND_V4,
                                       SONY2FUJI_PROCESSING_BASIC_V5}) {
                recipe.processingVersion = current;
                bool rejected = false;
                try { serializeEditRecipe(recipe); } catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "old schema cannot silently discard current processing");
            }
        }
        document["processing"]["version"] = 1;
        require(parseEditRecipe(document.dump(), recipe, error) &&
                recipe.processingVersion == SONY2FUJI_PROCESSING_LEGACY, "v5 can explicitly preserve legacy");
        recipe.processingVersion = static_cast<sony2fuji_processing_version>(99);
        bool rejected = false;
        try { serializeEditRecipe(recipe); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "serializer rejects unsupported processing");

        // Wavelet transfer payload preset naming depends only on (luma, chroma, coarse),
        // never on enabled: (0,46,50)->detail, (10,72,100)->clean, everything else -> custom.
        {
            struct WaveletCase { bool enabled; float luma; float chroma; float coarse; const char* expected; };
            const std::vector<WaveletCase> cases{
                {true,  0.0f, 46.0f,  50.0f, "detail"},
                {true, 10.0f, 72.0f, 100.0f, "clean"},
                {true,  0.0f, 10.0f,   0.0f, "custom"},
                {true, 20.0f, 30.0f,  40.0f, "custom"},
                {false, 0.0f, 46.0f,  50.0f, "detail"},
                {false,10.0f, 72.0f, 100.0f, "clean"},
                {false, 0.0f, 10.0f,   0.0f, "custom"},
            };
            for (const auto& c : cases) {
                EditRecipe wRecipe{};
                wRecipe.schemaVersion = 27;
                wRecipe.inputPath = "photo.arw";
                wRecipe.processingVersion = SONY2FUJI_PROCESSING_BASIC_V5;
                wRecipe.wavelet.enabled = c.enabled;
                wRecipe.wavelet.luma = c.luma;
                wRecipe.wavelet.chroma = c.chroma;
                wRecipe.wavelet.coarse = c.coarse;
                const Json payload = recipeToTransferPayload(wRecipe);
                const std::string got = payload.at("values").at("detail.denoise.wavelet").at("preset").get<std::string>();
                require(got == c.expected,
                        std::string("wavelet transfer preset mismatch: expected ") + c.expected + ", got " + got);
            }
        }
        std::cout << "Processing recipe checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
