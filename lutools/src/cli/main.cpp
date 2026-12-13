#include "sony2fuji/sony2fuji.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "agent_commands.h"
#include <iostream>
#include <string>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <utility>
#if defined(_WIN32)
#include <windows.h>
#endif

using namespace sony2fuji;


void printUsage(const char* programName) {
    std::cout << "Sony to Fuji LUT Tool v" << getVersionString() << "\n\n";
    std::cout << "用法:\n";
    std::cout << "  " << programName << " <输入RAW文件> -o <输出文件> [选项]\n\n";
    std::cout << "  " << programName << " --recipe <编辑JSON文件> [--print-recipe]\n";
    std::cout << "  " << programName << " --capabilities --json\n";
    std::cout << "  --json 输出结构化结果和错误 (与 --recipe 配合)\n";
    std::cout << "  " << programName << " --info <image> --json\n";
    std::cout << "  " << programName << " --recipe <JSON> --preview <PNG> [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --recipe <JSON> --analyze [--sample x,y[,label]] [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --input <image> --analyze [--sample x,y[,label]] [--long-edge <pixels>] --json\n";
    std::cout << "  " << programName << " --recipe <JSON> --print-transfer [--json]\n";
    std::cout << "  " << programName << " --import-xmp <file.xmp> [--output-look <out.cube>] [--save-preset] [--name <name>] [--overwrite] [--json]\n";
    std::cout << "  --print-recipe 校验并输出补全默认值的配方，不处理图片\n\n";
    std::cout << "必需参数:\n";
    std::cout << "  <输入RAW文件>        Sony RAW 文件路径 (.ARW)\n";
    std::cout << "  -o, --output <file>  输出文件路径 (.jpg、.png 或渲染型 .dng)\n\n";
    std::cout << "可选参数:\n";
    std::cout << "  -l, --lut <file>       胶片外观文件路径 (.cube 或 .rlook)\n";
    std::cout << "  --no-lut               不应用 LUT,输出 sRGB 参考图像\n";
    std::cout << "  -q, --quality <1-100>  JPEG 质量 (默认: 95)\n";
    std::cout << "  --auto-wb              使用自动白平衡\n";
    std::cout << "  --camera-wb            使用相机白平衡 (默认)\n";
    std::cout << "  --exposure <EV>        曝光补偿 (默认: 0.0)\n";
    std::cout << "  --raw-exposure <mode>  曝光基准: scene (默认), preview, sensor\n";
    std::cout << "  --gpu <mode>           GPU 模式: auto (默认), off, force\n";
    std::cout << "  --brightness <value>   亮度调整 (默认: 1.0)\n";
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
    std::cout << "Sony to Fuji LUT Tool v" << getVersionString() << "\n";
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
    bool noLut = false;  // 新增：不应用 LUT
    sony2fuji_raw_exposure_mode rawExposure = SONY2FUJI_EXPOSURE_SCENE;
    bool hasGpuMode = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
};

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
        } else if (arg == "--no-lut") {
            options.noLut = true;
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

    // 验证必需参数
    if (options.inputFile.empty() || options.outputFile.empty()) {
        std::cerr << "错误: 缺少必需参数\n";
        return false;
    }

    // 如果不是 --no-lut 模式,则必须提供 LUT 文件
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
        }
    }
    return OutputFormat::JPEG;  // 默认
}

int processRequest(
    const sony2fuji_request& request,
    sony2fuji_raw_exposure_mode exposureMode,
    bool hasGpuMode,
    sony2fuji_gpu_mode gpuMode
) {
    sony2fuji_session* session = nullptr;
    auto status = sony2fuji_session_create(&session);
    if (status == SONY2FUJI_STATUS_OK && hasGpuMode) {
        sony2fuji_gpu_config gpuConfig{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpuConfig), gpuMode};
        status = sony2fuji_session_set_gpu_config(session, &gpuConfig);
    }
    if (status == SONY2FUJI_STATUS_OK) {
        const char* mode = exposureMode == SONY2FUJI_EXPOSURE_PREVIEW ? "preview"
            : exposureMode == SONY2FUJI_EXPOSURE_SENSOR ? "sensor" : "scene";
        const std::string recipeJson = std::string(
            R"({"schema_version":5,"processing":{"family":"rawlab","version":1,"quality":"standard"},"input":{"path":"cli.arw","type":"raw"},"edits":{"exposure":{"mode":")") +
            mode + R"("}},"output":{"path":"cli.jpg","format":"jpeg"}})";
        status = sony2fuji_apply_params(session, recipeJson.c_str());
    }
    if (status == SONY2FUJI_STATUS_OK) status = sony2fuji_process(session, &request, nullptr);
    sony2fuji_session_destroy(session);
    if (status != SONY2FUJI_STATUS_OK) {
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
            arg == "--analyze" || arg == "--print-transfer" || arg == "--sample" ||
            arg == "--import-xmp" ||
            arg == "--save-preset" || arg == "--sync-photo-edit" ||
            arg == "--snapshots-list" || arg == "--snapshots-create" ||
            arg == "--snapshots-get" || arg == "--snapshots-rename" ||
            arg == "--snapshots-delete" || arg == "--request" ||
            arg == "--worker" ||
            (i == 1 && (arg == "--recipe" || arg == "--lens-database" || arg == "--print-recipe" || arg == "--input")))
            return runAgentCommands(argc, argv);
        // Legacy option values may themselves be filenames such as "--json".
        if (arg == "-o" || arg == "--output" || arg == "-l" || arg == "--lut" ||
            arg == "-q" || arg == "--quality" || arg == "--raw-exposure" || arg == "--gpu" ||
            arg == "--exposure" || arg == "--brightness") {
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
    switch (getOutputFormat(options.outputFile)) {
        case OutputFormat::JPEG: request.output_format = SONY2FUJI_OUTPUT_JPEG; break;
        case OutputFormat::PNG: request.output_format = SONY2FUJI_OUTPUT_PNG; break;
        case OutputFormat::DNG: request.output_format = SONY2FUJI_OUTPUT_DNG; break;
    }
    request.jpeg_quality = options.quality;
    return processRequest(request, options.rawExposure, options.hasGpuMode, options.gpuMode);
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
