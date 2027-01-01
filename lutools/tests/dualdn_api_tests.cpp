#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_auto_adjust.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"
#include "backends/ai/ansel_runtime.h"
#include "backends/ai/dualdn_cache.h"
#include "backends/ai/dualdn_runtime.h"
#include "backends/ai/model_package.h"
#include "backends/ai/network_graph.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "base/cpu_executor.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <nlohmann/json.hpp>

void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }

// 开启 AI 降噪但尚未准备缓存时，自动调整估算必须直接走原始 RAW 并成功返回。
void verifyAutoAdjustWithAiEnabled(sony2fuji_session* session, const char* rawPath) {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.input_path = rawPath;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    constexpr const char* kEditJson =
        "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
        "\"input\":{\"type\":\"raw\"},\"ai_denoise_blend\":0.75,\"ai_denoise_mode\":\"quality\","
        "\"edits\":{\"exposure\":{\"mode\":\"preview_display\"},\"denoise\":{\"raw_level\":0,\"chroma_mode\":0}}}";
    sony2fuji_auto_adjust_result_v1 res{};
    res.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION;
    res.struct_size = sizeof(res);
    require(sony2fuji_session_estimate_auto_adjust_json(
                session, &opts, kEditJson, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) == SONY2FUJI_STATUS_OK,
            "auto-adjust must succeed while AI denoise is enabled without prepared AI cache");
}

int main(int argc, char** argv) {
    sony2fuji_session* session = nullptr;
    try {
        require(argc == 4, "requires RAW, model directory and temporary cache directory");
        std::filesystem::remove_all(std::filesystem::u8path(argv[3]));
        std::filesystem::create_directories(std::filesystem::absolute(std::filesystem::u8path(argv[3])).parent_path());
        require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "session create");
        require(!sony2fuji_session_get_ai_backend(session)[0] && !sony2fuji_session_get_ai_backend(nullptr)[0],
                "unused AI session reported an inference backend");
        bool gpuAvailable = true;
        bool runtimeIdentityAvailable = true;
#if defined(_WIN32) && defined(RAWLAB_TEST_AI)
        bool hardware = true;
        try { sony2fuji::ai::findDirectMLAdapter(); } catch (const std::runtime_error&) { hardware = false; }
        require((sony2fuji_ai_hardware_available() != 0) == hardware, "public GPU probe does not match hardware adapter availability");
        std::cout << "PASS public AI hardware probe=" << hardware << '\n';
        gpuAvailable = hardware;
        runtimeIdentityAvailable = hardware;
#elif defined(__linux__) && !defined(__ANDROID__) && defined(RAWLAB_TEST_AI)
        bool hardware = true;
        try { sony2fuji::ai::findLinuxAiAdapter(); } catch (const std::runtime_error&) { hardware = false; }
        require((sony2fuji_ai_hardware_available() != 0) == hardware, "public Linux GPU probe does not match hardware adapter availability");
        std::cout << "PASS public Linux AI hardware probe=" << hardware << '\n';
        gpuAvailable = hardware;
        runtimeIdentityAvailable = hardware;
#elif defined(__APPLE__) && defined(RAWLAB_TEST_AI)
        gpuAvailable = sony2fuji::ai::CoreMLGraph::available();
#endif
        sony2fuji_ai_denoise_config config{};
        config.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION; config.struct_size = sizeof(config);
        config.backend = SONY2FUJI_AI_CPU; config.model_directory = argv[2]; config.cache_directory = argv[3];
        require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK, "disabled AI config");
        sony2fuji_request request{};
        request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
        request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = argv[1];
        request.wb_mode = SONY2FUJI_WB_CAMERA; request.temperature = 6500;
        request.brightness = 1; request.saturation = 1;
        request.wb_mul[0] = request.wb_mul[1] = request.wb_mul[2] = request.wb_mul[3] = 1;
        request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGB8;
        request.intent = SONY2FUJI_INTENT_FINAL; request.size_mode = SONY2FUJI_SIZE_NATIVE;
        sony2fuji_buffer buffer{};
        require(sony2fuji_process(session, &request, &buffer) == SONY2FUJI_STATUS_OK && buffer.data, "AI-off render changed");
        const auto* firstBytes = static_cast<const uint8_t*>(buffer.data);
        const std::vector<uint8_t> original(firstBytes,firstBytes+buffer.size_bytes);
        sony2fuji_release_buffer(&buffer);
        config.enabled = 1;
        require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_UNSUPPORTED,
                "CPU AI mode must be unsupported");
#ifdef _WIN32
        config.backend = SONY2FUJI_AI_DIRECTML;
#elif defined(__linux__) && !defined(__ANDROID__)
        config.backend = SONY2FUJI_AI_AUTO;
#else
        config.backend = SONY2FUJI_AI_COREML;
#endif
        if (!sony2fuji_ai_available()) {
            require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_UNSUPPORTED, "unsupported build accepted AI");
        } else {
            require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK, "enabled AI config");
            verifyAutoAdjustWithAiEnabled(session, argv[1]);
            request.wb_mode = SONY2FUJI_WB_AUTO;
            require(sony2fuji_process(session, &request, &buffer) == SONY2FUJI_STATUS_UNSUPPORTED,
                    "unsupported AI auto WB misreported as cache miss");
            request.wb_mode = SONY2FUJI_WB_CAMERA;
            const auto missingResultStatus = runtimeIdentityAvailable ? SONY2FUJI_STATUS_AI_NOT_READY : SONY2FUJI_STATUS_PROCESSING_ERROR;
            require(sony2fuji_process(session, &request, &buffer) == missingResultStatus && !buffer.data,
                    "missing AI result did not report cache readiness or unavailable GPU hardware");
            require(sony2fuji_session_get_ai_error(session)[0], "missing AI result has no error detail");
            auto cancel = [](void*, int32_t, uint64_t, uint64_t) -> int32_t { return 0; };
            require(sony2fuji_session_prepare_ai(session, &request, cancel, nullptr) == SONY2FUJI_STATUS_CANCELLED,
                    "cancelled AI preparation did not stop");
            require(!std::filesystem::exists(argv[3]), "cancelled AI preparation wrote cache");
            struct ForeignProgressException {};
            auto foreignProgress = [](void*, int32_t, uint64_t, uint64_t) -> int32_t {
                throw ForeignProgressException{};
            };
            require(sony2fuji_session_prepare_ai(session, &request, foreignProgress, nullptr) == SONY2FUJI_STATUS_PROCESSING_ERROR &&
                    sony2fuji_session_get_ai_error(session)[0] && !std::filesystem::exists(argv[3]),
                    "non-std::exception in AI progress callback escaped or skipped AI failure diagnostics");
            auto cancelInference = [](void*,int32_t phase,uint64_t,uint64_t) -> int32_t { return phase < 2; };
            const auto preparation = sony2fuji_session_prepare_ai(session,&request,cancelInference,nullptr);
            require(gpuAvailable ? preparation == SONY2FUJI_STATUS_CANCELLED :
                    preparation == SONY2FUJI_STATUS_PROCESSING_ERROR && sony2fuji_session_get_ai_error(session)[0],
                    "model preparation neither cancelled nor rejected missing GPU hardware");
            if (!gpuAvailable) std::cout << "PASS unavailable GPU rejected; hardware inference NOT REACHED\n";
            require(!std::filesystem::exists(argv[3]), "cancelled inference wrote a partial cache");
            auto cancelOnSaved = [](void*,int32_t phase,uint64_t completed,uint64_t) -> int32_t {
                return !(phase == 4 && completed >= 1);
            };
            const auto savingStatus = sony2fuji_session_prepare_ai(session,&request,cancelOnSaved,nullptr);
            if (gpuAvailable) {
                require(savingStatus == SONY2FUJI_STATUS_CANCELLED,
                        "Saving-phase cancellation did not stop AI preparation");
                const std::filesystem::path cacheDirectory = std::filesystem::u8path(argv[3]);
                std::error_code present;
                bool finalCachePublished = false;
                if (std::filesystem::is_directory(cacheDirectory, present))
                    for (const auto& entry : std::filesystem::directory_iterator(cacheDirectory)) {
                        const auto name = entry.path().filename().string();
                        const auto tail = [&](const char* suffix) {
                            const size_t length = std::string(suffix).size();
                            return name.size() >= length && name.compare(name.size() - length, length, suffix) == 0;
                        };
                        if (tail(".rgbcache") || tail(".scenecache")) finalCachePublished = true;
                    }
                require(!finalCachePublished, "Saving-phase cancellation published the final AI cache before returning CANCELLED");
                std::filesystem::remove_all(cacheDirectory);
                std::cout << "PASS Saving-phase cancellation publishes no final AI cache\n";
            } else {
                require(savingStatus == SONY2FUJI_STATUS_PROCESSING_ERROR,
                        "Saving-phase prepare without GPU hardware did not fail as model rejection");
            }
            const auto missingModel = std::string(argv[2])+"-missing";
            config.model_directory = missingModel.c_str();
            require(sony2fuji_session_set_ai_denoise(session,&config) == SONY2FUJI_STATUS_OK, "missing package configuration");
            require(sony2fuji_process(session,&request,&buffer) == SONY2FUJI_STATUS_PROCESSING_ERROR && !buffer.data,
                    "missing model was treated as a retryable cache miss");
            auto diagnostic=nlohmann::json::parse(sony2fuji_session_get_ai_diagnostics(session));
            require(diagnostic.at("native_status") == SONY2FUJI_STATUS_PROCESSING_ERROR &&
                    diagnostic.at("operation") == "render" && !diagnostic.at("native_error").get<std::string>().empty(),
                    "Render failure lost its native diagnostic context");
            float exposure=0;
            require(sony2fuji_session_estimate_auto_exposure(session,&request,&exposure)==SONY2FUJI_STATUS_PROCESSING_ERROR,
                    "Auto exposure silently accepted an invalid AI model");
            diagnostic=nlohmann::json::parse(sony2fuji_session_get_ai_diagnostics(session));
            require(diagnostic.at("native_status") == SONY2FUJI_STATUS_PROCESSING_ERROR && diagnostic.at("operation") == "auto_exposure",
                    "Auto exposure failure retained another operation's diagnostics");
            sony2fuji_hsl_probe* probe=nullptr;
            require(sony2fuji_session_create_hsl_probe(session,&request,1,1,&probe)==SONY2FUJI_STATUS_PROCESSING_ERROR && !probe,
                    "HSL probe silently accepted an invalid AI model");
            diagnostic=nlohmann::json::parse(sony2fuji_session_get_ai_diagnostics(session));
            require(diagnostic.at("operation")=="hsl_probe" && diagnostic.at("native_status")==SONY2FUJI_STATUS_PROCESSING_ERROR,
                    "HSL probe lost its AI diagnostic context");
            config.model_directory = argv[2];
            require(sony2fuji_session_set_ai_denoise(session,&config) == SONY2FUJI_STATUS_OK, "restored model configuration");
            const auto invalidSource = std::string(argv[3])+"-invalid.raw";
            {
                std::ofstream file(std::filesystem::u8path(invalidSource),std::ios::binary);
                file << std::string(4096,'x'); file.close();
                require(bool(file), "Cannot create invalid RAW fixture");
            }
            request.input_path = invalidSource.c_str();
            const auto invalidStatus = sony2fuji_session_prepare_ai(session,&request,nullptr,nullptr);
            request.input_path = argv[1]; std::filesystem::remove(std::filesystem::u8path(invalidSource));
            require(invalidStatus == (runtimeIdentityAvailable ? SONY2FUJI_STATUS_UNSUPPORTED : SONY2FUJI_STATUS_PROCESSING_ERROR),
                    "invalid RAW preparation lost decode or unavailable-GPU failure classification");
#ifdef RAWLAB_TEST_AI
            using namespace sony2fuji;
            using namespace sony2fuji::ai;
            RAWProcessor decoder; ImageData source; RAWProcessOptions options;
            require(decoder.loadFile(argv[1]) == ErrorCode::Success && decoder.process(options, source) == ErrorCode::Success,
                    "synthetic cache source");
            const auto package = loadModelPackage(argv[2]);
            const auto runtimeIdentity = package.digest + ":" + NetworkGraph::runtimeVersion(static_cast<Backend>(config.backend));
            const auto identity = sha256Bytes(runtimeIdentity.data(), runtimeIdentity.size());
            const auto rawKey = rawCacheKey(argv[1], identity, static_cast<int>(config.backend),
                sony2fuji::usesLegacySonyCrop(sony2fuji::ProcessingVersion::Legacy),
                package.isV2() ? "scene" : "");
            DenoiseCache cache(argv[3]);
            const auto sceneKey = sceneRGBCacheKey(rawKey,options);
            std::vector<float> zero(source.pixels.size()*3,0);
            cache.store(sceneKey,CacheKind::SceneRGB,source.width,source.height,zero.data(),zero.size(),{},"test-identity");
            const auto cachedStatus = sony2fuji_process(session,&request,&buffer);
            if (runtimeIdentityAvailable) {
                require(cachedStatus == SONY2FUJI_STATUS_OK && buffer.data,"complete generic RGB cache did not render");
                require(buffer.size_bytes == original.size() &&
                        std::equal(original.begin(),original.end(),static_cast<const uint8_t*>(buffer.data)),
                        "generic RGB identity changed the original render");
                require(std::string(sony2fuji_session_get_ai_backend(session)) == "SceneRGB=test-identity", "generic cache lost producer");
            } else {
                require(cachedStatus == SONY2FUJI_STATUS_PROCESSING_ERROR && !buffer.data,
                        "generic RGB cache bypassed unavailable GPU hardware");
            }
            sony2fuji_release_buffer(&buffer);
            request.wb_mode = SONY2FUJI_WB_TEMPERATURE; request.temperature = 4500;
            require(sony2fuji_process(session,&request,&buffer) == missingResultStatus && !buffer.data,
                    "white balance reused an incompatible generic cache");
            sony2fuji_release_buffer(&buffer);

            request.wb_mode = SONY2FUJI_WB_CAMERA; request.temperature = 6500;
            require(sony2fuji_session_set_ai_denoise_blend(session, -0.1f) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                    "negative AI blend accepted");
            require(sony2fuji_session_set_ai_denoise_blend(session, 1.1f) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                    "AI blend > 1 accepted");
            if (runtimeIdentityAvailable) {
                request.contrast = 1;
                config.enabled = 0;
                require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK, "AI off baseline for blend");
                require(sony2fuji_process(session, &request, &buffer) == SONY2FUJI_STATUS_OK && buffer.data, "AI off baseline render");
                const auto* offPtr = static_cast<const uint8_t*>(buffer.data);
                const std::vector<uint8_t> blendBaseline(offPtr, offPtr + buffer.size_bytes);
                sony2fuji_release_buffer(&buffer);
                config.enabled = 1;
                require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK, "AI re-enable for blend");

                std::vector<float> nonZero(source.pixels.size() * 3, 0.25f);
                cache.store(sceneKey, CacheKind::SceneRGB, source.width, source.height, nonZero.data(), nonZero.size(), {}, "test-blend");
                auto renderBlend = [&](float blendVal) {
                    require(sony2fuji_session_set_ai_denoise_blend(session, blendVal) == SONY2FUJI_STATUS_OK, "set AI blend");
                    sony2fuji_buffer out{};
                    require(sony2fuji_process(session, &request, &out) == SONY2FUJI_STATUS_OK && out.data,
                            "blend slider adjustment must hit cached AI result with zero re-inference");
                    const auto* ptr = static_cast<const uint8_t*>(out.data);
                    std::vector<uint8_t> bytes(ptr, ptr + out.size_bytes);
                    sony2fuji_release_buffer(&out);
                    return bytes;
                };
                const auto b100 = renderBlend(1.0f);
                const auto b50 = renderBlend(0.5f);
                const auto b25 = renderBlend(0.25f);
                const auto b0 = renderBlend(0.0f);
                const auto b75 = renderBlend(0.75f);
                require(b0 == blendBaseline, "AI blend=0.0 must be bit-identical to AI OFF");
                require(b100 != blendBaseline, "AI blend=1.0 must differ from AI OFF");
                require(b50 != b100, "AI blend=0.5 must differ from 1.0");
                require(b25 != b50, "AI blend=0.25 must differ from 0.5");
                require(b75 != b50, "AI blend=0.75 must differ from 0.5");
                require(sony2fuji_session_set_ai_denoise_blend(session, 1.0f) == SONY2FUJI_STATUS_OK, "restore AI blend");
                request.contrast = 0;
            }
            if (gpuAvailable) {
                sony2fuji::RAWBayerSource synth;
                synth.width = 768;
                synth.height = 512;
                synth.pattern = {0, 1, 3, 2};
                synth.black = {64.0f, 64.0f, 64.0f, 64.0f};
                synth.white = 4095.0f;
                synth.whiteBalance = {2.0f, 1.0f, 1.5f, 1.0f};
                synth.cameraCalibration = {{{0.7f, 0.2f, 0.1f}, {0.15f, 0.75f, 0.1f}, {0.04f, 0.2f, 0.76f}}};
                synth.pixels.resize(size_t(synth.width) * synth.height);
                for (int y = 0; y < synth.height; ++y) {
                    for (int x = 0; x < synth.width; ++x) {
                        const uint32_t v = uint32_t((y * 13 + x * 7) % 1200) + (((x ^ y) & 3) * 40);
                        synth.pixels[size_t(y) * synth.width + x] = uint16_t(128 + v);
                    }
                }
                const NoiseParameters noise{0.0003f, 1e-6f};
                RuntimeReport reportSingle, reportMulti;
                sony2fuji::RAWBayerOverride rawSingle, rawMulti;
                Tensor rgbSingle, rgbMulti;
                if (package.isV2()) {
                    sony2fuji::RAWBayerOverride anselSingle, anselMulti;
                    {
                        sony2fuji::CpuExecutor::ScopedMaxThreads limit(1);
                        rawSingle = denoiseRaw(synth, package, noise, Backend::Auto, reportSingle);
                        anselSingle = denoiseAnsel(synth, package, noise, Backend::Auto, reportSingle);
                    }
                    {
                        sony2fuji::CpuExecutor::ScopedMaxThreads limit(4);
                        rawMulti = denoiseRaw(synth, package, noise, Backend::Auto, reportMulti);
                        anselMulti = denoiseAnsel(synth, package, noise, Backend::Auto, reportMulti);
                    }
                    require((reportMulti.backend.find("CoreML") != std::string::npos ||
                             reportMulti.backend.find("DirectML") != std::string::npos ||
                             isLinuxGpuProducerName(reportMulti.backend)) &&
                            reportMulti.fallbackReason.empty(),
                            "heterogeneous v2 GPU runtime fell back to CPU");
                    require(rawSingle.normalizedMosaic.size() == rawMulti.normalizedMosaic.size() &&
                            !rawMulti.normalizedMosaic.empty(), "denoiseRaw output size mismatch");
                    double rawMax = 0.0, rawSum = 0.0;
                    for (size_t i = 0; i < rawSingle.normalizedMosaic.size(); ++i) {
                        const double d = std::abs(double(rawMulti.normalizedMosaic[i]) - rawSingle.normalizedMosaic[i]);
                        rawMax = std::max(rawMax, d); rawSum += d;
                    }
                    require(rawMax <= 1e-4 && rawSum / rawSingle.normalizedMosaic.size() <= 1e-5,
                            "heterogeneous v2 denoiseRaw parity exceeded threshold");
                    require(anselSingle.normalizedMosaic.size() == anselMulti.normalizedMosaic.size() &&
                            !anselMulti.normalizedMosaic.empty(), "denoiseAnsel output size mismatch");
                    double anselMax = 0.0, anselSum = 0.0;
                    for (size_t i = 0; i < anselSingle.normalizedMosaic.size(); ++i) {
                        require(std::isfinite(anselMulti.normalizedMosaic[i]), "denoiseAnsel produced nonfinite value");
                        const double d = std::abs(double(anselMulti.normalizedMosaic[i]) - anselSingle.normalizedMosaic[i]);
                        anselMax = std::max(anselMax, d); anselSum += d;
                    }
                    require(anselMax <= 1e-4 && anselSum / anselSingle.normalizedMosaic.size() <= 1e-5,
                            "heterogeneous denoiseAnsel parity exceeded threshold");
                    std::cout << "heterogeneous v2 denoiseRaw max_abs=" << rawMax
                              << " denoiseAnsel max_abs=" << anselMax
                              << " backend=" << reportMulti.backend << '\n';
                } else {
                {
                    sony2fuji::CpuExecutor::ScopedMaxThreads limit(1);
                    rawSingle = denoiseRaw(synth, package, noise, Backend::Auto, reportSingle);
                    rgbSingle = denoiseRgb(synth, rawSingle, package, noise, Backend::Auto,
                                           RGBOutput::CameraCorrection, reportSingle);
                }
                {
                    sony2fuji::CpuExecutor::ScopedMaxThreads limit(4);
                    rawMulti = denoiseRaw(synth, package, noise, Backend::Auto, reportMulti);
                    rgbMulti = denoiseRgb(synth, rawMulti, package, noise, Backend::Auto,
                                          RGBOutput::CameraCorrection, reportMulti);
                }
                require((reportMulti.backend.find("CoreML") != std::string::npos ||
                         reportMulti.backend.find("DirectML") != std::string::npos ||
                         isLinuxGpuProducerName(reportMulti.backend)) &&
                        reportMulti.fallbackReason.empty(),
                        "heterogeneous GPU runtime fell back to CPU");
                require(rawSingle.normalizedMosaic.size() == rawMulti.normalizedMosaic.size() &&
                        !rawMulti.normalizedMosaic.empty(), "denoiseRaw output size mismatch");
                double rawMax = 0.0, rawSum = 0.0;
                for (size_t i = 0; i < rawSingle.normalizedMosaic.size(); ++i) {
                    const double d = std::abs(double(rawMulti.normalizedMosaic[i]) - rawSingle.normalizedMosaic[i]);
                    rawMax = std::max(rawMax, d);
                    rawSum += d;
                }
                require(rawMax <= 1e-4 && rawSum / rawSingle.normalizedMosaic.size() <= 1e-5,
                        "heterogeneous denoiseRaw parity exceeded threshold");
                require(rgbSingle.values.size() == rgbMulti.values.size() && !rgbMulti.values.empty(),
                        "denoiseRgb output size mismatch");
                double rgbMax = 0.0, rgbSum = 0.0;
                for (size_t i = 0; i < rgbSingle.values.size(); ++i) {
                    require(std::isfinite(rgbMulti.values[i]), "denoiseRgb produced nonfinite value");
                    const double d = std::abs(double(rgbMulti.values[i]) - rgbSingle.values[i]);
                    rgbMax = std::max(rgbMax, d);
                    rgbSum += d;
                }
                require(rgbMax <= 1e-4 && rgbSum / rgbSingle.values.size() <= 1e-5,
                        "heterogeneous denoiseRgb parity exceeded threshold");
                std::cout << "heterogeneous denoiseRaw max_abs=" << rawMax
                          << " denoiseRgb max_abs=" << rgbMax
                          << " backend=" << reportMulti.backend << '\n';
                }
            }
            std::filesystem::remove_all(argv[3]);
#endif
        }
        config.enabled = 0;
        require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK &&
            sony2fuji_process(session, &request, &buffer) == SONY2FUJI_STATUS_OK, "AI disable did not restore rendering");
        sony2fuji_release_buffer(&buffer); sony2fuji_session_destroy(session);
        std::cout << "PASS AI C ABI default-off, not-ready, cancellation and unsupported input\n";
        return 0;
    } catch (const std::exception& error) {
        sony2fuji_session_destroy(session); std::cerr << error.what() << '\n'; return 1;
    }
}
