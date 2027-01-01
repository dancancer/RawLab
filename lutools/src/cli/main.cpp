#include "sony2fuji/sony2fuji.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "agent_commands.h"
#include "agent_commands_internal.h"
#include "version.generated.h"
#include <iostream>
#include <string>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>
#if defined(_WIN32)
#include <windows.h>
#endif

using namespace sony2fuji;


void printUsage(const char* programName) {
    std::cout << cli_version::kRawLabVersionLine << "\n\n";
    std::cout << "用法:\n";
    std::cout << "  " << programName << " <输入RAW文件> -o <输出文件> [选项]\n\n";
    std::cout << "  " << programName << " --recipe <编辑JSON文件> [--print-recipe] [--lens-database <path>]\n";
    std::cout << "      [--ai-denoise <quality|fast> [--ai-strength <0..1>] [--ai-model-dir <dir>] [--ai-cache-dir <dir>]]\n";
    std::cout << "  " << programName << " --capabilities --json\n";
    std::cout << "  --json 输出结构化结果和错误 (与 --recipe 配合)\n";
    std::cout << "  " << programName << " --info <image> --json\n";
    std::cout << "  " << programName << " --recipe <JSON> --preview <PNG> [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --recipe <JSON> --analyze [--sample x,y[,label]] [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --input <image> --analyze [--agent-scopes] [--sample x,y[,label]] [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --auto-adjust <image> [--scene <name>] [--preview <PNG>] [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --recipe <JSON> --print-transfer [--json]\n";
    std::cout << "  " << programName << " --import-xmp <file.xmp> [--output-look <out.cube>] [--save-preset] [--name <name>] [--overwrite] [--json]\n";
    std::cout << "  " << programName << " --probe-input-profile <file.dcp> [--input <raw>] [--json]\n";
    std::cout << "  " << programName << " --list-dng-profiles <file.dng> [--json]\n";
    std::cout << "  --print-recipe 校验并输出补全默认值的配方，不处理图片\n";
    std::cout << "  --ai-denoise <quality|fast>  启用 AI 降噪 (仅支持 SDR RAW; 打开时普通降噪和捕获锐化会让位; 镜头校正请配合 --lens-database)\n";
    std::cout << "  --ai-strength <0..1>         AI 降噪强度 (默认 1.0，需配合 --ai-denoise)\n";
    std::cout << "  --ai-model-dir <dir>         AI 模型目录 (未指定时读取环境变量 RAWLAB_AI_MODEL_DIR)\n";
    std::cout << "  --ai-cache-dir <dir>         AI 推理缓存目录 (默认系统临时目录下的 rawlab-cli-ai-cache)\n\n";
    std::cout << "必需参数:\n";
    std::cout << "  <输入RAW文件>        Sony RAW 文件路径 (.ARW)\n";
    std::cout << "  -o, --output <file>  输出文件路径 (.jpg、.png、渲染型 .dng 或 16-bit .tif/.tiff)\n\n";
    std::cout << "可选参数:\n";
    std::cout << "  -l, --lut <file>       胶片外观文件路径 (.cube 或 .rlook)\n";
    std::cout << "  --no-lut               不应用 LUT,输出 sRGB 参考图像\n";
    std::cout << "  --format <fmt>         输出格式: jpeg, png, dng, tiff, tif (默认按扩展名推断)\n";
    std::cout << "  --tiff-compression <c> TIFF 压缩算法: deflate (默认), zip, lzw\n";
    std::cout << "  --color-space <cs>     导出色彩空间: srgb (默认), display_p3, adobe_rgb, prophoto_rgb\n";
    std::cout << "  -q, --quality <1-100>  JPEG 质量 (默认: 95)\n";
    std::cout << "  --auto-wb              使用自动白平衡\n";
    std::cout << "  --camera-wb            使用相机白平衡 (默认)\n";
    std::cout << "  --exposure <EV>        曝光补偿 (默认: 0.0)\n";
    std::cout << "  --raw-exposure <mode>  曝光基准: scene (默认), preview, sensor\n";
    std::cout << "  --gpu <mode>           GPU 模式: auto (默认), off, force\n";
    std::cout << "  --brightness <value>   亮度调整 (默认: 1.0)\n";
    std::cout << "  --include-location     导出保留 GPS 位置元数据 (默认关闭)\n";
    std::cout << "  --include-serial-numbers 导出保留机身/镜头序列号与所有者元数据 (默认关闭)\n";
    std::cout << "  -h, --help             显示此帮助信息\n";
    std::cout << "  -v, --version          显示版本信息\n\n";
    std::cout << "示例:\n";
    std::cout << "  # 不使用 LUT,输出 sRGB 参考图像\n";
    std::cout << "  " << programName << " DSC00001.ARW -o output.jpg --no-lut\n\n";
    std::cout << "  # 使用 ETERNA LUT 处理图像\n";
    std::cout << "  " << programName << " DSC00001.ARW -l F-Log2/ETERNA_BT709.cube -o output.jpg\n\n";
    std::cout << "  # 使用自定义质量和白平衡\n";
    std::cout << "  " << programName << " DSC00001.ARW -l ETERNA.cube -o output.jpg -q 98 --auto-wb\n\n";
}

void printVersion() {
    std::cout << cli_version::kRawLabVersionLine << "\n";
    std::cout << "Copyright (c) 2026\n";
}

struct Options {
    std::string inputFile;
    std::string lutFile;
    std::string outputFile;
    int quality = 95;
    bool autoWhiteBalance = false;
    bool cameraWhiteBalance = true;
    float exposure = 0.0f;
    float brightness = 1.0f;
    bool noLut = false;
    sony2fuji_raw_exposure_mode rawExposure = SONY2FUJI_EXPOSURE_SCENE;
    bool hasGpuMode = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    bool hasFormat = false;
    OutputFormat outputFormat = OutputFormat::JPEG;
    bool hasTiffCompression = false;
    sony2fuji_tiff_compression tiffCompression = SONY2FUJI_TIFF_COMPRESSION_DEFLATE;
    std::string colorSpace = "srgb";
    bool includeLocation = false;
    bool includeSerialNumbers = false;
};

inline bool isSupportedCliColorSpace(const std::string& cs) {
    return cs == "srgb" || cs == "display_p3" || cs == "adobe_rgb" || cs == "prophoto_rgb";
}

bool parseArguments(int argc, char* argv[], Options& options) {
    if (argc < 2) {
        return false;
    }

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        if (arg == "-h" || arg == "--help") {
            return false;
        } else if (arg == "-v" || arg == "--version") {
            printVersion();
            exit(0);
        } else if (arg == "-l" || arg == "--lut") {
            if (i + 1 < argc) {
                options.lutFile = argv[++i];
            } else {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
        } else if (arg == "-o" || arg == "--output") {
            if (i + 1 < argc) {
                options.outputFile = argv[++i];
            } else {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
        } else if (arg == "-q" || arg == "--quality") {
            if (i + 1 < argc) {
                options.quality = std::stoi(argv[++i]);
                if (options.quality < 1 || options.quality > 100) {
                    std::cerr << "错误: 质量必须在 1-100 之间\n";
                    return false;
                }
            } else {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
        } else if (arg == "--auto-wb") {
            options.autoWhiteBalance = true;
            options.cameraWhiteBalance = false;
        } else if (arg == "--camera-wb") {
            options.cameraWhiteBalance = true;
            options.autoWhiteBalance = false;
        } else if (arg == "--raw-exposure") {
            if (i+1>=argc) return false;
            const std::string mode=argv[++i];
            if (mode=="scene") options.rawExposure=SONY2FUJI_EXPOSURE_SCENE;
            else if (mode=="preview") options.rawExposure=SONY2FUJI_EXPOSURE_PREVIEW;
            else if (mode=="sensor") options.rawExposure=SONY2FUJI_EXPOSURE_SENSOR;
            else { std::cerr << "Invalid RAW exposure mode: " << mode << '\n'; return false; }
        } else if (arg == "--gpu") {
            if (i + 1 >= argc) {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
            const std::string mode = argv[++i];
            if (mode == "off") options.gpuMode = SONY2FUJI_GPU_OFF;
            else if (mode == "auto") options.gpuMode = SONY2FUJI_GPU_AUTO;
            else if (mode == "force") options.gpuMode = SONY2FUJI_GPU_FORCE;
            else { std::cerr << "Invalid GPU mode: " << mode << '\n'; return false; }
            options.hasGpuMode = true;
        } else if (arg == "--exposure") {
            if (i + 1 < argc) {
                options.exposure = std::stof(argv[++i]);
            } else {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
        } else if (arg == "--brightness") {
            if (i + 1 < argc) {
                options.brightness = std::stof(argv[++i]);
            } else {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
        } else if (arg == "--format") {
            if (i + 1 >= argc) {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
            std::string fmt = argv[++i];
            std::transform(fmt.begin(), fmt.end(), fmt.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (fmt == "jpeg" || fmt == "jpg") options.outputFormat = OutputFormat::JPEG;
            else if (fmt == "png") options.outputFormat = OutputFormat::PNG;
            else if (fmt == "dng") options.outputFormat = OutputFormat::DNG;
            else if (fmt == "tiff" || fmt == "tif") options.outputFormat = OutputFormat::TIFF;
            else {
                std::cerr << "错误: 不支持的输出格式 '" << fmt << "' (支持 jpeg, png, dng, tiff, tif)\n";
                return false;
            }
            options.hasFormat = true;
        } else if (arg == "--tiff-compression") {
            if (i + 1 >= argc) {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
            std::string comp = argv[++i];
            std::transform(comp.begin(), comp.end(), comp.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (comp == "deflate" || comp == "zip") {
                options.tiffCompression = SONY2FUJI_TIFF_COMPRESSION_DEFLATE;
            } else if (comp == "lzw") {
                options.tiffCompression = SONY2FUJI_TIFF_COMPRESSION_LZW;
            } else {
                std::cerr << "错误: 不支持的 TIFF 压缩 '" << comp << "' (支持 deflate, zip, lzw)\n";
                return false;
            }
            options.hasTiffCompression = true;
        } else if (arg == "--color-space") {
            if (i + 1 >= argc) {
                std::cerr << "错误: " << arg << " 需要参数\n";
                return false;
            }
            std::string cs = argv[++i];
            std::transform(cs.begin(), cs.end(), cs.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!isSupportedCliColorSpace(cs)) {
                std::cerr << "错误: 不支持的导出色彩空间 '" << cs
                          << "' (支持 srgb, display_p3, adobe_rgb, prophoto_rgb)\n";
                return false;
            }
            options.colorSpace = cs;
        } else if (arg == "--no-lut") {
            options.noLut = true;
        } else if (arg == "--include-location") {
            options.includeLocation = true;
        } else if (arg == "--include-serial-numbers") {
            options.includeSerialNumbers = true;
        } else if (arg[0] != '-') {
            if (options.inputFile.empty()) {
                options.inputFile = arg;
            } else {
                std::cerr << "错误: 意外的参数 '" << arg << "'\n";
                return false;
            }
        } else {
            std::cerr << "错误: 未知选项 '" << arg << "'\n";
            return false;
        }
    }

    if (options.inputFile.empty() || options.outputFile.empty()) {
        std::cerr << "错误: 缺少必需参数\n";
        return false;
    }

    if (!options.noLut && options.lutFile.empty()) {
        std::cerr << "错误: 请提供 LUT 文件 (-l) 或使用 --no-lut 直接输出\n";
        return false;
    }

    return true;
}

OutputFormat getOutputFormat(const std::string& filename) {
    size_t dotPos = filename.find_last_of('.');
    if (dotPos != std::string::npos) {
        std::string ext = filename.substr(dotPos + 1);
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
        if (ext == "jpg" || ext == "jpeg") {
            return OutputFormat::JPEG;
        } else if (ext == "png") {
            return OutputFormat::PNG;
        } else if (ext == "dng") {
            return OutputFormat::DNG;
        } else if (ext == "tif" || ext == "tiff") {
            return OutputFormat::TIFF;
        }
    }
    return OutputFormat::JPEG;
}

bool isRasterTiffByContent(const std::string& inputPath) {
    // 仅按 TIFF 文件头与 IFD 内容区分普通光栅 TIFF 和损坏的 TIFF 类 RAW（如 ARW/NEF/DNG）。
    std::error_code ec;
    const auto fsPath = std::filesystem::u8path(inputPath);
    if (!std::filesystem::is_regular_file(fsPath, ec) || ec) return false;
    const auto fileSize = std::filesystem::file_size(fsPath, ec);
    if (ec || fileSize < 8) return false;
    std::ifstream stream(fsPath, std::ios::binary);
    if (!stream) return false;

    auto readBytes = [&](uint64_t offset, uint8_t* dst, size_t len) -> bool {
        if (offset > fileSize || len > fileSize - offset) return false;
        if (offset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) return false;
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        return static_cast<bool>(stream.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len)));
    };

    uint8_t head[16]{};
    if (!readBytes(0, head, 8)) return false;
    if ((head[0] != 'I' && head[0] != 'M') || head[0] != head[1]) return false;
    const bool little = head[0] == 'I';

    auto readUint = [&](uint64_t offset, size_t width, uint64_t& out) -> bool {
        uint8_t buf[8]{};
        if (width == 0 || width > 8 || !readBytes(offset, buf, width)) return false;
        out = 0;
        for (size_t i = 0; i < width; ++i) {
            out |= static_cast<uint64_t>(buf[i]) << (8u * (little ? i : width - 1u - i));
        }
        return true;
    };

    uint64_t magic = 0;
    if (!readUint(2, 2, magic) || (magic != 42u && magic != 43u)) return false;
    const bool bigTiff = magic == 43u;
    uint64_t ifd0Offset = 0;
    if (bigTiff) {
        uint64_t byteSize = 0, reserved = 0;
        if (!readUint(4, 2, byteSize) || byteSize != 8u ||
            !readUint(6, 2, reserved) || reserved != 0u ||
            !readUint(8, 8, ifd0Offset)) {
            return false;
        }
    } else if (!readUint(4, 4, ifd0Offset)) {
        return false;
    }

    const size_t countBytes = bigTiff ? 8u : 2u;
    const size_t fieldBytes = bigTiff ? 8u : 4u;
    const size_t entryBytes = bigTiff ? 20u : 12u;
    const uint64_t minOffset = bigTiff ? 16u : 8u;
    auto typeWidth = [](uint64_t type) -> size_t {
        if (type == 1u || type == 2u || type == 6u || type == 7u) return 1u;
        if (type == 3u || type == 8u) return 2u;
        if (type == 4u || type == 9u || type == 11u || type == 13u) return 4u;
        if (type == 16u || type == 17u || type == 18u) return 8u;
        return 0u;
    };
    auto isRawPhotometric = [](uint64_t photometric) {
        return photometric == 32803u || photometric == 34892u;
    };

    auto scanIfd = [&](uint64_t offset, uint64_t& width, uint64_t& height,
                       bool& hasPhotometric, uint64_t& photometric,
                       bool& hasRawMarker, std::vector<uint64_t>* subIfds) -> bool {
        uint64_t count = 0;
        if (offset < minOffset || !readUint(offset, countBytes, count) || count == 0 || count > 4096u) {
            return false;
        }
        const uint64_t tableStart = offset + countBytes;
        const uint64_t tableSize = count * entryBytes + fieldBytes;
        if (tableStart > fileSize || tableSize > fileSize - tableStart) return false;
        for (uint64_t i = 0; i < count; ++i) {
            const uint64_t entryOffset = tableStart + i * entryBytes;
            uint64_t tag = 0, type = 0, cnt = 0, rawVal = 0;
            if (!readUint(entryOffset, 2, tag) || !readUint(entryOffset + 2, 2, type) ||
                !readUint(entryOffset + 4, fieldBytes, cnt) ||
                !readUint(entryOffset + 4 + fieldBytes, fieldBytes, rawVal)) {
                return false;
            }
            if (tag == 50706u) {
                hasRawMarker = true;
                return true;
            }
            const size_t w = typeWidth(type);
            if (w == 0 || cnt == 0) continue;
            const uint64_t inlineOffset = entryOffset + 4 + fieldBytes;
            const uint64_t valueOffset = (cnt <= fieldBytes / w) ? inlineOffset : rawVal;
            if (tag == 256u) {
                readUint(valueOffset, w, width);
            } else if (tag == 257u) {
                readUint(valueOffset, w, height);
            } else if (tag == 262u) {
                uint64_t val = 0;
                if (readUint(valueOffset, w, val)) {
                    hasPhotometric = true;
                    photometric = val;
                    if (isRawPhotometric(val)) {
                        hasRawMarker = true;
                        return true;
                    }
                }
            } else if (tag == 330u && subIfds && (w == 4u || w == 8u)) {
                const uint64_t limit = std::min<uint64_t>(cnt, 8u);
                for (uint64_t j = 0; j < limit; ++j) {
                    uint64_t subOffset = 0;
                    if (readUint(valueOffset + j * w, w, subOffset) && subOffset != 0) {
                        subIfds->push_back(subOffset);
                    }
                }
            }
        }
        return true;
    };

    uint64_t width = 0, height = 0, photometric = 2;
    bool hasPhotometric = false, hasRawMarker = false;
    std::vector<uint64_t> subIfds;
    if (!scanIfd(ifd0Offset, width, height, hasPhotometric, photometric, hasRawMarker, &subIfds)) {
        return false;
    }
    if (hasRawMarker || width == 0 || height == 0) return false;
    if (hasPhotometric && photometric != 0u && photometric != 1u && photometric != 2u &&
        photometric != 3u && photometric != 6u && photometric != 8u) {
        return false;
    }
    for (uint64_t subOffset : subIfds) {
        uint64_t subW = 0, subH = 0, subPhoto = 0;
        bool subHasPhoto = false;
        if (!scanIfd(subOffset, subW, subH, subHasPhoto, subPhoto, hasRawMarker, nullptr)) continue;
        if (hasRawMarker) return false;
    }
    return true;
}

bool isRasterPhotoByContent(const char* inputPath) {
    if (!inputPath || !*inputPath) return false;
    const std::string path(inputPath);
    bool rasterCandidate = false;
    bool hdrCandidate = false;
    cli_detail::sniffImageSignature(path, rasterCandidate, hdrCandidate);
    if (!rasterCandidate) return false;

    // 传入中性文件名，只按文件头与内容识别，不受错误扩展名影响。
    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    if (sony2fuji_detect_file_kind(inputPath, "probe.bin", nullptr, &kind, &container) != SONY2FUJI_STATUS_OK) {
        return false;
    }
    if (kind == SONY2FUJI_FILE_KIND_RASTER) return true;
    if (kind == SONY2FUJI_FILE_KIND_RAW) return false;
    return container == SONY2FUJI_FILE_CONTAINER_TIFF && isRasterTiffByContent(path);
}

int processRequest(
    const sony2fuji_request& request,
    sony2fuji_raw_exposure_mode exposureMode,
    bool hasGpuMode,
    sony2fuji_gpu_mode gpuMode,
    sony2fuji_tiff_compression tiffCompression,
    const std::string& colorSpace,
    bool includeLocation,
    bool includeSerialNumbers
) {
    sony2fuji_session* session = nullptr;
    auto status = sony2fuji_session_create(&session);
    if (status == SONY2FUJI_STATUS_OK && hasGpuMode) {
        sony2fuji_gpu_config gpuConfig{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpuConfig), gpuMode};
        status = sony2fuji_session_set_gpu_config(session, &gpuConfig);
    }
    const bool hasPrivacyOptIn = includeLocation || includeSerialNumbers;
    auto escapeJson = [](const char* raw) {
        std::string out;
        if (!raw) return out;
        for (const char* p = raw; *p; ++p) {
            if (*p == '\\' || *p == '"') out.push_back('\\');
            out.push_back(*p);
        }
        return out;
    };
    if (status == SONY2FUJI_STATUS_OK) {
        const char* mode = exposureMode == SONY2FUJI_EXPOSURE_PREVIEW ? "preview"
            : exposureMode == SONY2FUJI_EXPOSURE_SENSOR ? "sensor" : "scene";
        std::string recipeJson;
        if (request.output_format == SONY2FUJI_OUTPUT_TIFF || colorSpace != "srgb" || hasPrivacyOptIn) {
            const char* fmtStr = request.output_format == SONY2FUJI_OUTPUT_TIFF ? "tiff"
                : request.output_format == SONY2FUJI_OUTPUT_PNG ? "png"
                : request.output_format == SONY2FUJI_OUTPUT_DNG ? "dng" : "jpeg";
            const char* csStr = colorSpace.c_str();
            const char* wbStr = request.wb_mode == SONY2FUJI_WB_AUTO ? "auto" : "camera";
            std::string compField;
            if (request.output_format == SONY2FUJI_OUTPUT_TIFF) {
                const char* compStr = tiffCompression == SONY2FUJI_TIFF_COMPRESSION_LZW ? "lzw" : "deflate";
                compField = std::string(R"(,"tiff_compression":")") + compStr + "\"";
            }
            std::string lookField = request.lut_path
                ? (std::string(R"(,"look":{"path":")") + escapeJson(request.lut_path) + R"(","strength":1.0})")
                : "";
            recipeJson = std::string(
                R"({"schema_version":24,"processing":{"family":"rawlab","version":4,"quality":"standard"},"input":{"path":")") +
                escapeJson(request.input_path) + R"(","type":"raw"},"edits":{"exposure":{"mode":")" +
                mode + R"(","ev":)" + std::to_string(request.exposure_ev) +
                R"(,"brightness":)" + std::to_string(request.brightness) +
                R"(},"white_balance":{"mode":")" + wbStr + "\"}" + lookField +
                R"(},"output":{"path":")" + escapeJson(request.output_path) +
                R"(","format":")" + fmtStr + "\"" + compField +
                R"(,"color_space":")" + csStr + R"("}})";
        } else {
            recipeJson = std::string(
                R"({"schema_version":5,"processing":{"family":"rawlab","version":1,"quality":"standard"},"input":{"path":"cli.arw","type":"raw"},"edits":{"exposure":{"mode":")") +
                mode + R"("}},"output":{"path":"cli.jpg","format":"jpeg"}})";
        }
        status = sony2fuji_apply_params(session, recipeJson.c_str());
    }
    if (status == SONY2FUJI_STATUS_OK) {
        if (hasPrivacyOptIn) {
            sony2fuji_render_options_v1 renderOpts{};
            renderOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            renderOpts.struct_size = sizeof(renderOpts);
            renderOpts.input_type = request.input_type;
            renderOpts.input_path = request.input_path;
            renderOpts.intent = request.intent;
            renderOpts.size_mode = request.size_mode;
            renderOpts.output_target = request.output_target;
            renderOpts.output_format = request.output_format;
            renderOpts.output_path = request.output_path;
            renderOpts.jpeg_quality = request.jpeg_quality;
            renderOpts.metadata_privacy_flags =
                (includeLocation ? SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION : 0u) |
                (includeSerialNumbers ? SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS : 0u);
            status = sony2fuji_session_render(session, &renderOpts, nullptr, nullptr, nullptr);
        } else {
            status = sony2fuji_process(session, &request, nullptr);
        }
    }
    sony2fuji_session_destroy(session);
    if (status != SONY2FUJI_STATUS_OK) {
        if ((status == SONY2FUJI_STATUS_UNSUPPORTED ||
             status == SONY2FUJI_STATUS_PROCESSING_ERROR ||
             status == SONY2FUJI_STATUS_IO_ERROR) &&
            isRasterPhotoByContent(request.input_path)) {
            std::cerr << "Error: direct '<input> -o <output>' mode only handles RAW files. "
                         "For regular photos (JPEG, PNG, TIFF, HEIC), use --recipe instead, e.g.:\n"
                         "  sony2fuji --recipe recipe.json\n"
                         "Example recipe.json:\n"
                         R"(  {"schema_version":4,"input":{"path":"photo.jpg","type":"raster"},"edits":{},"output":{"path":"out.jpg","format":"jpeg"}})"
                         "\n";
            return 1;
        }
        std::cerr << "Processing failed: " << sony2fuji_status_message(status) << '\n';
        return 1;
    }
    std::cout << "Saved: " << request.output_path << '\n';
    return 0;
}

static int runMain(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json" || arg == "--capabilities" || arg == "--info" || arg == "--preview" ||
            arg == "--analyze" || arg == "--auto-adjust" || arg == "--print-transfer" || arg == "--sample" ||
            arg == "--import-xmp" ||
            arg == "--probe-input-profile" || arg == "--list-dng-profiles" ||
            arg == "--save-preset" || arg == "--sync-photo-edit" ||
            arg == "--snapshots-list" || arg == "--snapshots-create" ||
            arg == "--snapshots-get" || arg == "--snapshots-rename" ||
            arg == "--snapshots-delete" || arg == "--request" ||
            arg == "--takeover" || arg == "--worker" ||
            arg == "--ai-denoise" || arg == "--ai-strength" ||
            arg == "--ai-model-dir" || arg == "--ai-cache-dir" ||
            (i == 1 && (arg == "--recipe" || arg == "--lens-database" || arg == "--print-recipe" || arg == "--input")))
            return runAgentCommands(argc, argv);
        if (arg == "-o" || arg == "--output" || arg == "-l" || arg == "--lut" ||
            arg == "-q" || arg == "--quality" || arg == "--raw-exposure" || arg == "--gpu" ||
            arg == "--exposure" || arg == "--brightness" ||
            arg == "--format" || arg == "--tiff-compression" || arg == "--color-space") {
            if (i + 1 < argc) ++i;
        }
    }
    Options options;

    if (!parseArguments(argc, argv, options)) {
        printUsage(argv[0]);
        return 1;
    }

    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW;
    request.input_path = options.inputFile.c_str();
    request.lut_path = options.noLut ? nullptr : options.lutFile.c_str();
    request.lut_strength = 1;
    request.wb_mode = options.autoWhiteBalance ? SONY2FUJI_WB_AUTO : SONY2FUJI_WB_CAMERA;
    request.exposure_ev = options.exposure;
    request.brightness = options.brightness;
    request.contrast = request.saturation = 1;
    request.temperature = 6500;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    request.intent = SONY2FUJI_INTENT_FINAL;
    request.output_target = SONY2FUJI_TARGET_FILE;
    request.output_path = options.outputFile.c_str();
    const OutputFormat resolvedFormat = options.hasFormat ? options.outputFormat : getOutputFormat(options.outputFile);
    if (options.hasTiffCompression && resolvedFormat != OutputFormat::TIFF) {
        std::cerr << "错误: --tiff-compression 仅适用于 TIFF 输出\n";
        return 1;
    }
    if (options.colorSpace != "srgb" && resolvedFormat == OutputFormat::DNG) {
        std::cerr << "错误: --color-space 仅支持 jpeg, png, tiff 输出\n";
        return 1;
    }
    switch (resolvedFormat) {
        case OutputFormat::JPEG: request.output_format = SONY2FUJI_OUTPUT_JPEG; break;
        case OutputFormat::PNG: request.output_format = SONY2FUJI_OUTPUT_PNG; break;
        case OutputFormat::DNG: request.output_format = SONY2FUJI_OUTPUT_DNG; break;
        case OutputFormat::TIFF: request.output_format = SONY2FUJI_OUTPUT_TIFF; break;
    }
    request.jpeg_quality = options.quality;
    return processRequest(
        request,
        options.rawExposure,
        options.hasGpuMode,
        options.gpuMode,
        options.tiffCompression,
        options.colorSpace,
        options.includeLocation,
        options.includeSerialNumbers);
}

#if defined(_WIN32)
int wmain(int argc, wchar_t* argv[]) {
    std::vector<std::string> arguments;
    arguments.reserve(argc);
    for (int index = 0; index < argc; ++index) {
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            argv[index], -1, nullptr, 0, nullptr, nullptr);
        if (size <= 0) {
            std::cerr << "Invalid Unicode command-line argument\n";
            return 1;
        }
        std::string value(static_cast<size_t>(size), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[index], -1,
                value.data(), size, nullptr, nullptr) != size) return 1;
        value.pop_back();
        arguments.push_back(std::move(value));
    }
    std::vector<char*> pointers;
    pointers.reserve(static_cast<size_t>(argc) + 1);
    for (auto& argument : arguments) pointers.push_back(argument.data());
    pointers.push_back(nullptr);
    return runMain(argc, pointers.data());
}
#else
int main(int argc, char* argv[]) {
    return runMain(argc, argv);
}
#endif
