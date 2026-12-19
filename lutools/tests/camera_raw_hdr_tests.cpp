#include "test_harness.h"
#include "codecs/hdr/hdr_jpeg.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "codecs/raw/raw_processor_roi.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "codecs/hdr/hdr_image.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "sony2fuji/raw_processor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
template<class T> T init() {
    T value{};
    value.version = 1;
    value.struct_size = sizeof(T);
    return value;
}
using rawlab::test::require;
struct Session {
    sony2fuji_session* value = nullptr;
    Session() { require(sony2fuji_session_create(&value) == SONY2FUJI_STATUS_OK, "session creation failed"); }
    ~Session() { sony2fuji_session_destroy(value); }
};
using Clock = std::chrono::steady_clock;
long long elapsed(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("rawlab-camera-hdr-" + std::to_string(Clock::now().time_since_epoch().count()));
    TemporaryDirectory() { require(std::filesystem::create_directory(path), "cannot create test output directory"); }
    ~TemporaryDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
};
struct Pair {
    sony2fuji_hdr_image_pair_v1 value = init<sony2fuji_hdr_image_pair_v1>();
    ~Pair() { sony2fuji_hdr_release_pair(&value); }
};

void unavailableTemperatureWB(const std::string& fixture) {
    TemporaryDirectory directory;
    std::ifstream input(fixture, std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    const auto integer = [&](size_t offset, int count) {
        uint32_t value = 0;
        for (int i = 0; i < count; ++i) value |= uint32_t(bytes.at(offset + i)) << (i * 8);
        return value;
    };
    require(bytes.at(0) == 'I' && bytes.at(1) == 'I', "WB fixture must use little-endian TIFF");
    const size_t ifd = integer(4, 4);
    bool changed = false;
    for (uint32_t i = 0; i < integer(ifd, 2); ++i) {
        const size_t entry = ifd + 2 + i * 12;
        if (integer(entry, 2) != 50728) continue;
        require(integer(entry + 2, 2) == 5 && integer(entry + 4, 4) == 3, "Unexpected AsShotNeutral layout");
        const size_t offset = integer(entry + 8, 4);
        // 保留可显影的正增益，但让拍摄中性色落到相机色温模型之外。
        for (int c = 0; c < 3; ++c) for (int part = 0; part < 2; ++part) {
            const uint32_t value = c == 0 && part == 0 ? 1000 : 1;
            for (int byte = 0; byte < 4; ++byte) bytes.at(offset + c * 8 + part * 4 + byte) = uint8_t(value >> (byte * 8));
        }
        changed = true;
    }
    require(changed, "WB fixture has no AsShotNeutral");
    const auto path = (directory.path / "uncalibrated-wb.dng").u8string();
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    output.close();
    sony2fuji::RAWProcessor processor;
    int width = 0, height = 0;
    uint64_t pixels = 0;
    float temperature = 0, tint = 0;
    require(processor.inspectCameraHDR(path, width, height, pixels) == sony2fuji::ErrorCode::Success &&
        !processor.getAsShotWhiteBalance(temperature, tint), "WB fixture did not reproduce unavailable calibration");
    auto info = init<sony2fuji_hdr_source_info_v1>();
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    require(sony2fuji_hdr_probe_camera_raw(path.c_str(), &info, &diagnostic) == SONY2FUJI_STATUS_OK,
        "Unavailable custom WB must not reject a source that supports as-shot development");
    auto options = init<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_PREVIEW; options.long_edge = 32;
    Pair asShot;
    require(sony2fuji_hdr_decode_camera_raw(nullptr, path.c_str(), &options, &asShot.value, &diagnostic) == SONY2FUJI_STATUS_OK,
        "Unavailable custom WB disabled as-shot HDR development");
    auto development = init<sony2fuji_hdr_camera_development_v1>();
    development.white_balance = SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE; development.temperature = 5000;
    Pair rejected;
    require(sony2fuji_hdr_decode_camera_raw_with_development(nullptr, path.c_str(), &options, &development,
        &rejected.value, &diagnostic) == SONY2FUJI_STATUS_UNSUPPORTED &&
        diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_DEVELOPMENT &&
        diagnostic.field == SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT && !rejected.value.owner_token,
        "Unavailable custom WB was reported as an unsupported RAW instead of camera development");
    const std::string model = "RawLab synthetic Bayer";
    std::vector<uint8_t> profile{'R','L','O','O','K','H','D','R'};
    const auto append = [&](uint64_t value, int count) {
        for (int i = 0; i < count; ++i) profile.push_back(uint8_t(value >> (i * 8)));
    };
    append(1, 4); append(model.size(), 4);
    const double forward[]{.7976749, .1351917, .0313534, .2880402, .7118741, .0000857, 0, 0, .8252100};
    for (int matrix = 0; matrix < 2; ++matrix) for (int i = 0; i < 9; ++i) {
        const double value = matrix == 0 ? (i % 4 == 0 ? 1 : 0) : forward[i];
        uint64_t bits = 0; std::memcpy(&bits, &value, sizeof(bits)); append(bits, 8);
    }
    profile.insert(profile.end(), model.begin(), model.end());
    const auto profilePath = (directory.path / "identity.rlook").u8string();
    std::ofstream resource(profilePath, std::ios::binary);
    resource.write(reinterpret_cast<const char*>(profile.data()), profile.size()); resource.close();
    auto profileInfo = init<sony2fuji_hdr_camera_profile_info_v1>();
    require(sony2fuji_hdr_probe_camera_profile(profilePath.c_str(), &profileInfo, &diagnostic) == SONY2FUJI_STATUS_OK,
        "Synthetic D65 profile is invalid");
    sony2fuji_hdr_camera_development_v2 profiled{};
    profiled.base = development; profiled.base.version = 2; profiled.base.struct_size = sizeof(profiled);
    profiled.profile_path = profilePath.c_str(); std::copy_n(profileInfo.sha256, 65, profiled.profile_sha256);
    Pair calibrated;
    require(sony2fuji_hdr_decode_camera_raw_with_development(nullptr, path.c_str(), &options, &profiled.base,
        &calibrated.value, &diagnostic) == SONY2FUJI_STATUS_OK && calibrated.value.owner_token && calibrated.value.hdr.data,
        "A supplied D65 profile was blocked by the source's unavailable camera white balance");

    // v4 + D65 camera profile runs capture sharpening using balancedToSrgb (raw_detail on != off),
    // while v3 keeps Legacy AHD without sharpening.
    auto fullOpts = init<sony2fuji_hdr_decode_options_v1>();
    fullOpts.intent = SONY2FUJI_INTENT_FINAL;
    auto jsonEscape = [](const std::string& value) {
        std::string escaped;
        escaped.reserve(value.size() + 8);
        for (char c : value) {
            if (c == '\\' || c == '"') escaped.push_back('\\');
            escaped.push_back(c);
        }
        return escaped;
    };
    require(jsonEscape("C:\\a\\\"b") == "C:\\\\a\\\\\\\"b", "jsonEscape handles Windows separators and quotes");
    auto decodeProfileJson = [&](int pv, const char* rawDetail) {
        std::string json = "{\"camera_development\":{\"processing_version\":" + std::to_string(pv) +
            ",\"camera_profile_path\":\"" + jsonEscape(profilePath) + "\",\"camera_profile_sha256\":\"" +
            std::string(profileInfo.sha256) + "\"";
        if (rawDetail) json += std::string(",\"raw_detail\":\"") + rawDetail + "\"";
        json += "}}";
        Pair p;
        require(sony2fuji_hdr_decode_camera_raw_json(nullptr, path.c_str(), &fullOpts, json.c_str(),
                    &p.value, &diagnostic) == SONY2FUJI_STATUS_OK,
                "D65 camera profile HDR JSON decode failed");
        const auto* bytes = static_cast<const uint8_t*>(p.value.hdr.data);
        return std::vector<uint8_t>(bytes, bytes + p.value.hdr.size_bytes);
    };
    const auto v3Prof = decodeProfileJson(3, nullptr);
    const auto v4ProfOn = decodeProfileJson(4, "on");
    const auto v4ProfOff = decodeProfileJson(4, "off");
    require(v4ProfOn != v4ProfOff, "HDR v4 with D65 camera profile must run capture sharpening when raw_detail=on");
    require(v4ProfOff != v3Prof, "HDR v4 with D65 camera profile must run DualAAHDVNG");
}

void verifyHEIFRenditions(const sony2fuji_hdr_image_pair_v1& expected,
                         const sony2fuji_hdr_image_pair_v1& actual) {
    require(actual.orientation_applied == 1 && actual.hdr.width == expected.hdr.width &&
          actual.hdr.height == expected.hdr.height && actual.sdr.width == expected.sdr.width &&
          actual.sdr.height == expected.sdr.height, "HEIF readback changed the oriented canvas");
    auto pixel = [](const sony2fuji_hdr_buffer_v1& image, uint32_t x, uint32_t y) {
        const auto* row = static_cast<const uint8_t*>(image.data) + y * image.stride_bytes;
        return reinterpret_cast<const float*>(row) + x * 3;
    };
    auto luminance = [](const float* p) { return .2126*p[0] + .7152*p[1] + .0722*p[2]; };
    auto code = [](double linear) {
        linear = std::clamp(linear,0.0,1.0);
        return 255 * (linear <= .0031308 ? 12.92*linear : 1.055*std::pow(linear,1/2.4)-.055);
    };
    auto percentile = [](std::vector<double>& values,double fraction) {
        require(!values.empty(),"HEIF fixture has no comparison values");
        const auto position = values.begin() + size_t(std::ceil(fraction * values.size()) - 1);
        std::nth_element(values.begin(),position,values.end());
        return *position;
    };
    std::vector<double> ev, base;
    double peak = 0;
    for (uint32_t y = 0; y < expected.hdr.height; ++y) for (uint32_t x = 0; x < expected.hdr.width; ++x) {
        const double reference = luminance(pixel(expected.hdr,x,y));
        const double decoded = luminance(pixel(actual.hdr,x,y));
        peak = std::max(peak,decoded);
        if (reference >= .01) ev.push_back(std::abs(std::log2(std::max(1e-6,decoded)/reference)));
        const auto* expectedBase = pixel(expected.sdr,x,y);
        const auto* decodedBase = pixel(actual.sdr,x,y);
        for (int c = 0; c < 3; ++c) base.push_back(std::abs(code(decodedBase[c])-code(expectedBase[c])));
    }
    const double p95 = percentile(ev,.95), mae = std::accumulate(base.begin(),base.end(),0.0)/base.size(), p99 = percentile(base,.99);
    std::cout << "HEIF HDR P95 EV " << p95 << ", SDR MAE " << mae << ", SDR P99 " << p99 << ", peak " << peak << '\n';
    // 这张去马赛克夹具处处是纹理，没有 A08 要求的平坦色块；整图 SDR P99 反映的是系统 HEVC 编码器在纹理上的损失
    // （arm64 约 7.8、x86_64 约 8.2），只记录不设门槛。A08 的 P99 由 numeric_acceptance.h 的色块样本检查 HEIF。
    require(p95 <= .10 && mae <= 2,"HEIF readback exceeded HDR/SDR numeric tolerances");
    if (expected.hdr.content_headroom > 1.05f) require(peak > 1.05,"HEIF readback lost its super-white luminance");
}

void cameraDevelopment(const char* path, const sony2fuji_hdr_image_pair_v1& baseline) {
    auto options = init<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_FINAL;
    auto config = init<sony2fuji_hdr_camera_development_v1>();
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    auto decode = [&](Pair& pair) {
        return sony2fuji_hdr_decode_camera_raw_with_development(nullptr,path,&options,&config,&pair.value,&diagnostic);
    };
    Pair unchanged;
    require(decode(unchanged) == SONY2FUJI_STATUS_OK &&
          unchanged.value.hdr.size_bytes == baseline.hdr.size_bytes &&
          std::memcmp(unchanged.value.hdr.data,baseline.hdr.data,baseline.hdr.size_bytes) == 0 &&
          std::memcmp(unchanged.value.sdr.data,baseline.sdr.data,baseline.sdr.size_bytes) == 0,
          "Explicit default camera development changed old HDR pixels");
    config.white_balance = SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE;
    config.temperature = 9000;
    config.tint = 28;
    Pair customWhiteBalance;
    require(decode(customWhiteBalance) == SONY2FUJI_STATUS_OK &&
          customWhiteBalance.value.hdr.size_bytes == baseline.hdr.size_bytes &&
          std::memcmp(customWhiteBalance.value.hdr.data,baseline.hdr.data,baseline.hdr.size_bytes) != 0 &&
          std::memcmp(customWhiteBalance.value.sdr.data,baseline.sdr.data,baseline.sdr.size_bytes) != 0,
          "Camera-space white balance did not reach both planes");
    config = init<sony2fuji_hdr_camera_development_v1>();
    config.fbdd_level = 2;
    Pair denoised;
    require(decode(denoised) == SONY2FUJI_STATUS_OK && denoised.value.hdr.size_bytes == baseline.hdr.size_bytes &&
          std::memcmp(denoised.value.hdr.data,baseline.hdr.data,baseline.hdr.size_bytes) != 0,
          "Full Bayer FBDD did not change the HDR decode");
    options.intent = SONY2FUJI_INTENT_PREVIEW;
    options.long_edge = 32;
    Pair preview;
    require(decode(preview) == SONY2FUJI_STATUS_OK && preview.value.is_proxy &&
          std::max(preview.value.hdr.width,preview.value.hdr.height) == 32 &&
          std::memcmp(preview.value.source_sha256,baseline.source_sha256,32) == 0,
          "Bayer FBDD preview lost its bounded size or source identity");
    config.fbdd_level = 3;
    Pair rejected;
    require(decode(rejected) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          diagnostic.field == SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT && !rejected.value.owner_token,
          "Invalid camera development published pixels");
    config.fbdd_level = 0;
    config.lens_flags = SONY2FUJI_HDR_CAMERA_LENS_DISTORTION;
    require(decode(rejected) == SONY2FUJI_STATUS_UNSUPPORTED &&
          diagnostic.field == SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT && !rejected.value.owner_token,
          "Missing lens calibration was silently ignored");
}

void calibratedDevelopment(const char* path, const char* database, float baselineEV) {
    Session session;
    if (database) {
        require(sony2fuji_session_set_lens_database(session.value,database) == SONY2FUJI_STATUS_OK,
              "Could not load the reference Lensfun database");
    }
    auto options = init<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_PREVIEW;
    options.long_edge = 768;
    auto config = init<sony2fuji_hdr_camera_development_v1>();
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    auto decode = [&](Pair& pair) {
        auto status = sony2fuji_hdr_decode_camera_raw_with_development(session.value,path,&options,&config,&pair.value,&diagnostic);
        if (status != SONY2FUJI_STATUS_OK)
            throw std::runtime_error("Calibrated RAW decode failed: " + std::to_string(status) + "/" + std::to_string(diagnostic.reason));
    };
    Pair metadata, sensor, corrected;
    decode(metadata);
    config.exposure_reference = SONY2FUJI_HDR_CAMERA_EXPOSURE_SENSOR;
    decode(sensor);
    const auto* original = static_cast<const float*>(metadata.value.hdr.data);
    const auto* unadjusted = static_cast<const float*>(sensor.value.hdr.data);
    const float scale = std::exp2(baselineEV);
    require(metadata.value.hdr.size_bytes == sensor.value.hdr.size_bytes &&
          std::equal(original, original + metadata.value.hdr.size_bytes / sizeof(float), unadjusted,
                     [&](float a, float b) { return std::abs(a - b * scale) <= 4e-6f * std::max(1.0f,std::abs(a)); }),
          "Exposure reference did not apply exactly the DNG baseline EV");
    std::cout << "PASS camera RAW exposure reference " << baselineEV << " EV\n";
    if (!database) return;
    config.lens_flags = SONY2FUJI_HDR_CAMERA_LENS_DISTORTION | SONY2FUJI_HDR_CAMERA_LENS_TCA | SONY2FUJI_HDR_CAMERA_LENS_AUTO_CROP;
    decode(corrected);
    require(corrected.value.hdr.width == sensor.value.hdr.width && corrected.value.hdr.height == sensor.value.hdr.height &&
          std::memcmp(corrected.value.hdr.data,sensor.value.hdr.data,sensor.value.hdr.size_bytes) != 0 &&
          std::memcmp(corrected.value.sdr.data,sensor.value.sdr.data,sensor.value.sdr.size_bytes) != 0,
          "Matched RAW optics did not change both planes at the same dimensions");
    std::cout << "PASS camera RAW sensor baseline and applied lens calibration\n";
}
}

static void calibratedAI(const char* input, const char* model, const std::string& producer) {
    TemporaryDirectory cache;
    const auto cachePath = cache.path.u8string();
    Session preparation, renderer;
    auto config = init<sony2fuji_ai_denoise_config>();
    config.enabled = 1;
    config.backend = producer == "CoreML" ? SONY2FUJI_AI_COREML : SONY2FUJI_AI_DIRECTML;
    config.model_directory = model;
    config.cache_directory = cachePath.c_str();
    require(sony2fuji_hdr_camera_ai_available() == 1, "requested HDR AI GPU is unavailable");
    for (auto session : {preparation.value, renderer.value})
        require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK, "HDR AI configuration failed");

    auto options = init<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_PREVIEW;
    options.long_edge = 1536;
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    Pair absent;
    auto decodeAI = [&](const char* file, Pair& result, const sony2fuji_hdr_camera_development_v1* development = nullptr) {
        return sony2fuji_hdr_decode_camera_raw_with_ai(renderer.value, file, &options, development, &result.value, &diagnostic);
    };
    require(decodeAI(input, absent) == SONY2FUJI_STATUS_AI_NOT_READY && !absent.value.owner_token,
          "HDR AI decode started inference or returned ordinary pixels before preparation");
    const auto fixture = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    require(sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, fixture.c_str(), nullptr, nullptr, &diagnostic)
              == SONY2FUJI_STATUS_UNSUPPORTED && diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_AI,
          "uncalibrated DNG used the HDR Bayer AI model");
    auto fbdd = init<sony2fuji_hdr_camera_development_v1>();
    fbdd.fbdd_level = 1;
    require(decodeAI(input, absent, &fbdd) == SONY2FUJI_STATUS_INVALID_ARGUMENT && !absent.value.owner_token,
          "HDR AI accepted simultaneous FBDD");
    require(sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, input,
              [](void*, int32_t phase, uint64_t, uint64_t) -> int32_t { return phase != 2; }, nullptr, &diagnostic)
              == SONY2FUJI_STATUS_CANCELLED && std::filesystem::is_empty(cache.path), "cancelled HDR AI published a cache");
    require(sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, input,
              [](void*, int32_t phase, uint64_t done, uint64_t) -> int32_t { return phase != 4 || done == 0; },
              nullptr, &diagnostic) == SONY2FUJI_STATUS_CANCELLED && std::filesystem::is_empty(cache.path) &&
              decodeAI(input, absent) == SONY2FUJI_STATUS_AI_NOT_READY,
          "HDR AI cancelled at the save boundary published a cache");
    struct ForeignHDRProgressException {};
    require(sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, input,
              [](void*, int32_t, uint64_t, uint64_t) -> int32_t { throw ForeignHDRProgressException{}; },
              nullptr, &diagnostic) == SONY2FUJI_STATUS_PROCESSING_ERROR &&
              diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_AI &&
              sony2fuji_session_get_ai_error(preparation.value)[0] != '\0',
          "non-std::exception in HDR AI progress callback bypassed CAMERA_AI diagnostics");

    Pair ordinaryPreview;
    require(sony2fuji_hdr_decode_camera_raw(renderer.value, input, &options, &ordinaryPreview.value, &diagnostic)
              == SONY2FUJI_STATUS_OK, "ordinary preview was unavailable with a configured AI session");
    const auto start = Clock::now();
    const auto status = sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, input, nullptr, nullptr, &diagnostic);
    if (status != SONY2FUJI_STATUS_OK)
        throw std::runtime_error(std::string("HDR Bayer AI preparation failed: ") + sony2fuji_session_get_ai_error(preparation.value));
    require(producer == sony2fuji_session_get_ai_backend(preparation.value), "HDR AI did not report the requested hardware producer");
    std::cout << "HDR Bayer AI preparation " << producer << ", " << elapsed(start) << " ms\n";
    require(sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, input,
              [](void*, int32_t phase, uint64_t, uint64_t total) -> int32_t { return phase != 2 || total == 1; },
              nullptr, &diagnostic) == SONY2FUJI_STATUS_OK, "HDR Bayer AI did not reuse its prepared cache");

    Pair plainAgain, aiPreview;
    require(sony2fuji_hdr_decode_camera_raw(renderer.value, input, &options, &plainAgain.value, &diagnostic)
              == SONY2FUJI_STATUS_OK && plainAgain.value.hdr.size_bytes == ordinaryPreview.value.hdr.size_bytes &&
              std::memcmp(plainAgain.value.hdr.data, ordinaryPreview.value.hdr.data, ordinaryPreview.value.hdr.size_bytes) == 0,
          "prepared HDR AI altered the original decode entry point");
    require(decodeAI(input, aiPreview) == SONY2FUJI_STATUS_OK && aiPreview.value.is_proxy &&
          aiPreview.value.hdr.width == ordinaryPreview.value.hdr.width &&
          aiPreview.value.native_width == ordinaryPreview.value.native_width &&
          std::memcmp(aiPreview.value.source_sha256, ordinaryPreview.value.source_sha256, 32) == 0 &&
          producer == sony2fuji_session_get_ai_backend(renderer.value), "HDR AI preview could not reuse a prepared result from another session");

    options.intent = SONY2FUJI_INTENT_FINAL;
    options.long_edge = 0;
    Pair ordinary, processed;
    require(sony2fuji_hdr_decode_camera_raw(renderer.value, input, &options, &ordinary.value, &diagnostic) == SONY2FUJI_STATUS_OK &&
          decodeAI(input, processed) == SONY2FUJI_STATUS_OK, "full-size HDR development failed");
    require(processed.value.hdr.width == ordinary.value.hdr.width && processed.value.hdr.height == ordinary.value.hdr.height &&
          processed.value.source_headroom > 1 && processed.value.source_headroom == ordinary.value.source_headroom,
          "HDR AI changed native geometry or clipped the measured highlight range");
    std::vector<double> highlightDelta;
    size_t changed = 0;
    for (uint32_t y = 0; y < ordinary.value.hdr.height; y += 7) {
        const auto* a = reinterpret_cast<const float*>(static_cast<const uint8_t*>(ordinary.value.hdr.data) + y * ordinary.value.hdr.stride_bytes);
        const auto* b = reinterpret_cast<const float*>(static_cast<const uint8_t*>(processed.value.hdr.data) + y * processed.value.hdr.stride_bytes);
        for (uint32_t x = 0; x < ordinary.value.hdr.width; x += 7) {
            const auto offset = x * 3;
            const double before = .2126 * a[offset] + .7152 * a[offset + 1] + .0722 * a[offset + 2];
            const double after = .2126 * b[offset] + .7152 * b[offset + 1] + .0722 * b[offset + 2];
            if (std::max({a[offset], a[offset + 1], a[offset + 2]}) >= 1)
                require(std::memcmp(a + offset, b + offset, 3 * sizeof(float)) == 0, "HDR Bayer AI changed a super-white pixel");
            changed += std::abs(after - before) > 1e-5;
            if (before >= 1) highlightDelta.push_back(std::abs(std::log2(std::max(1e-6, after) / before)));
        }
    }
    require(changed > 100 && highlightDelta.size() > 100, "sample did not exercise denoised pixels and HDR highlights");
    auto p95 = highlightDelta.begin() + highlightDelta.size() * 95 / 100;
    std::nth_element(highlightDelta.begin(), p95, highlightDelta.end());
    std::cout << "HDR Bayer highlight P95 delta " << *p95 << " EV, peaks "
              << ordinary.value.source_headroom << " / " << processed.value.source_headroom << ", changed " << changed << '\n';
    require(*p95 == 0, "HDR Bayer AI changed highlight luminance");

    auto output = cache.path / "HDR AI.jpg";
    auto exportConfig = init<sony2fuji_hdr_export_config_v1>();
    exportConfig.base_color = SONY2FUJI_HDR_COLOR_SRGB;
    exportConfig.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    exportConfig.jpeg_quality = 90;
    const auto outputPath = output.u8string();
    sony2fuji_hdr_release_pair(&ordinary.value);
    require(sony2fuji_hdr_export_jpeg(&processed.value, &exportConfig, outputPath.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
          "HDR Bayer AI final output could not export gain-map JPEG");
    sony2fuji_hdr_release_pair(&processed.value);
    auto info = init<sony2fuji_hdr_source_info_v1>();
    require(sony2fuji_hdr_probe(outputPath.c_str(), &info, &diagnostic) == SONY2FUJI_STATUS_OK &&
          info.protocol == SONY2FUJI_HDR_PROTOCOL_ISO_XMP, "HDR Bayer AI export could not be read back as gain-map JPEG");

    const auto rawCache = std::filesystem::directory_iterator(cache.path);
    std::filesystem::path artifact;
    for (const auto& entry : rawCache)
        if (entry.path() != output) {
            require(artifact.empty(), "HDR AI emitted extra artifacts");
            artifact = entry.path();
        }
    require(!artifact.empty(), "HDR Bayer AI cache artifact was missing");
    const auto backup = cache.path / "backup";
    std::filesystem::rename(artifact, backup);
    { std::ofstream corrupted(artifact); corrupted << "corrupt"; }
    options.intent = SONY2FUJI_INTENT_PREVIEW;
    options.long_edge = 1536;
    require(decodeAI(input, absent) == SONY2FUJI_STATUS_AI_NOT_READY && !absent.value.owner_token,
          "HDR AI accepted a corrupt cache");
    std::filesystem::remove(artifact);
    std::filesystem::rename(backup, artifact);
    require(decodeAI(input, absent) == SONY2FUJI_STATUS_OK, "HDR AI failed to recover after restoring a valid result");
    std::cout << "PASS calibrated HDR Bayer GPU, cache recovery, native geometry, highlights and JPEG readback\n";
}

static void unavailableDirectML(const char* model) {
    const auto fixture = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    TemporaryDirectory cache;
    const auto cachePath = cache.path.u8string();
    Session session;
    auto config = init<sony2fuji_ai_denoise_config>();
    config.enabled = 1;
    config.backend = SONY2FUJI_AI_DIRECTML;
    config.model_directory = model;
    config.cache_directory = cachePath.c_str();
    require(sony2fuji_session_set_ai_denoise(session.value, &config) == SONY2FUJI_STATUS_OK,
          "could not configure the DirectML model");
    require(sony2fuji_hdr_camera_ai_available() == 0, "this check requires an environment without a hardware GPU");
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    auto unavailable = [&](sony2fuji_status status) {
        return status == SONY2FUJI_STATUS_UNSUPPORTED && diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_AI &&
            diagnostic.field == SONY2FUJI_HDR_FIELD_SESSION;
    };
    require(unavailable(sony2fuji_hdr_prepare_camera_raw_ai(session.value, fixture.c_str(), nullptr, nullptr, &diagnostic)),
          "HDR AI preparation failed to reject the unavailable GPU");
    auto options = init<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_PREVIEW;
    options.long_edge = 64;
    Pair preview;
    require(unavailable(sony2fuji_hdr_decode_camera_raw_with_ai(session.value, fixture.c_str(), &options,
          nullptr, &preview.value, &diagnostic)) && !preview.value.owner_token && std::filesystem::is_empty(cache.path),
          "unavailable HDR AI published pixels or a cache");
    require(sony2fuji_hdr_decode_camera_raw(session.value, fixture.c_str(), &options, &preview.value, &diagnostic) ==
          SONY2FUJI_STATUS_OK && sony2fuji_session_get_last_backend(session.value) == SONY2FUJI_BACKEND_CPU,
          "ordinary HDR RAW failed after the DirectML rejection");
    std::cout << "PASS HDR DirectML unavailable, no HDR AI output/cache, ordinary CPU decode passed\n";
}

static std::vector<uint16_t> writeSyntheticBayerDng(const std::filesystem::path& path, int width, int height,
                                                    bool withHighlightSpot) {
    struct IfdEntry {
        uint16_t tag;
        uint16_t type;
        uint32_t count;
        uint32_t valueOrOffset;
        std::vector<uint8_t> extra;
    };
    auto appendU16 = [](std::vector<uint8_t>& buf, uint16_t v) {
        buf.push_back(uint8_t(v & 0xff));
        buf.push_back(uint8_t((v >> 8) & 0xff));
    };
    auto appendU32 = [](std::vector<uint8_t>& buf, uint32_t v) {
        for (int i = 0; i < 4; ++i) buf.push_back(uint8_t((v >> (i * 8)) & 0xff));
    };
    auto appendI32 = [&](std::vector<uint8_t>& buf, int32_t v) {
        appendU32(buf, static_cast<uint32_t>(v));
    };
    auto packBytes4 = [](uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
        return uint32_t(a) | (uint32_t(b) << 8) | (uint32_t(c) << 16) | (uint32_t(d) << 24);
    };
    auto makeAscii = [](const char* s) {
        std::vector<uint8_t> out(s, s + std::strlen(s) + 1);
        while (out.size() < 4) out.push_back(0);
        return out;
    };

    const uint32_t stripBytes = uint32_t(width) * uint32_t(height) * 2u;
    std::vector<uint16_t> pixels(size_t(width) * height, 550);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint16_t grad = uint16_t(540 + ((x * 3 + y * 5) % 50));
            pixels[size_t(y) * width + x] = grad;
        }
    }
    if (withHighlightSpot) {
        // Localized highlight patch in [300..396, 180..276] peaking near saturation (16383).
        for (int y = 180; y < 276; ++y) {
            for (int x = 300; x < 396; ++x) {
                const int dy = std::abs(y - 228);
                const int dx = std::abs(x - 348);
                const float r = std::sqrt(float(dx * dx + dy * dy)) / 48.0f;
                const uint16_t val = uint16_t(std::clamp(16383.0f - r * 14000.0f, 900.0f, 16383.0f));
                pixels[size_t(y) * width + x] = std::max(pixels[size_t(y) * width + x], val);
            }
        }
    }

    std::vector<uint8_t> cmBytes;
    // Identity-like XYZ->camera 3x3 matrix * 10000 as SRATIONAL
    const int32_t cm[9] = {10000, 0, 0, 0, 10000, 0, 0, 0, 10000};
    for (int i = 0; i < 9; ++i) {
        appendI32(cmBytes, cm[i]);
        appendI32(cmBytes, 10000);
    }
    std::vector<uint8_t> wbBytes;
    const uint32_t wbRat[6] = {500, 1000, 1000, 1000, 700, 1000}; // AsShotNeutral -> WB ~ {2.0, 1.0, 1.43}
    for (uint32_t v : wbRat) appendU32(wbBytes, v);

    std::vector<IfdEntry> entries{
        {254, 4, 1, 0, {}},
        {256, 4, 1, uint32_t(width), {}},
        {257, 4, 1, uint32_t(height), {}},
        {258, 3, 1, 16, {}},
        {259, 3, 1, 1, {}},
        {262, 3, 1, 32803, {}},
        {271, 2, 5, 0, makeAscii("Test")},
        {272, 2, 10, 0, makeAscii("TestBayer")},
        {273, 4, 1, 0, {}}, // StripOffsets patched below
        {277, 3, 1, 1, {}},
        {278, 4, 1, uint32_t(height), {}},
        {279, 4, 1, stripBytes, {}},
        {284, 3, 1, 1, {}},
        {33421, 3, 2, uint32_t(2) | (uint32_t(2) << 16), {}},
        {33422, 1, 4, packBytes4(0, 1, 1, 2), {}},
        {50706, 1, 4, packBytes4(1, 4, 0, 0), {}},
        {50714, 3, 1, 512, {}},
        {50717, 4, 1, 16383, {}},
        {50721, 10, 9, 0, std::move(cmBytes)},
        {50728, 5, 3, 0, std::move(wbBytes)},
        {50778, 3, 1, 21, {}},
    };

    const uint32_t ifdOffset = 8;
    const uint32_t ifdSize = 2 + uint32_t(entries.size()) * 12 + 4;
    uint32_t cursor = ifdOffset + ifdSize;
    for (auto& e : entries) {
        if (!e.extra.empty()) {
            e.valueOrOffset = cursor;
            cursor += uint32_t(e.extra.size());
        }
    }
    const uint32_t pixelOffset = cursor;
    for (auto& e : entries) {
        if (e.tag == 273) e.valueOrOffset = pixelOffset;
    }

    std::vector<uint8_t> out;
    out.reserve(pixelOffset + stripBytes);
    out.push_back('I');
    out.push_back('I');
    appendU16(out, 42);
    appendU32(out, ifdOffset);
    appendU16(out, uint16_t(entries.size()));
    for (const auto& e : entries) {
        appendU16(out, e.tag);
        appendU16(out, e.type);
        appendU32(out, e.count);
        appendU32(out, e.valueOrOffset);
    }
    appendU32(out, 0);
    for (const auto& e : entries) {
        out.insert(out.end(), e.extra.begin(), e.extra.end());
    }
    for (uint16_t px : pixels) appendU16(out, px);

    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(out.data()), out.size());
    require(bool(stream), "failed to write synthetic Bayer DNG");
    return pixels;
}

static void singleDemosaicHighlightRoiRegression() {
    TemporaryDirectory dir;
    const auto darkPath = dir.path / "synthetic-dark.dng";
    const auto highlightPath = dir.path / "synthetic-highlight.dng";
    constexpr int kWidth = 512, kHeight = 384;
    const auto darkPixels = writeSyntheticBayerDng(darkPath, kWidth, kHeight, false);
    const auto hlPixels = writeSyntheticBayerDng(highlightPath, kWidth, kHeight, true);

    auto makeOverrideFn = [](const std::vector<uint16_t>& pixels) {
        return [&pixels](const std::string&, const sony2fuji::RAWBayerSource& src) {
            sony2fuji::RAWBayerOverride ov;
            ov.width = src.width;
            ov.height = src.height;
            ov.protectSensorHighlights = true;
            ov.blend = 1.0f;
            ov.normalizedMosaic.resize(size_t(src.width) * src.height);
            for (int y = 0; y < src.height; ++y) {
                for (int x = 0; x < src.width; ++x) {
                    const int color = src.pattern[(y % 2) * 2 + (x % 2)];
                    const float black = src.black[color];
                    const float norm = std::max((float(pixels[size_t(y) * src.width + x]) - black) /
                                                    (src.white - black),
                                                1e-8f);
                    // Mild synthetic denoising: perturb dark/mid values slightly so override measurably modifies non-highlights.
                    ov.normalizedMosaic[size_t(y) * src.width + x] = norm * 0.92f;
                }
            }
            return ov;
        };
    };

    // 1. All-dark frame: conservative raw upper bound is below 0.5f, so reference demosaic MUST be skipped entirely.
    {
        sony2fuji::hdr::CameraRawDevelopmentSpec aiSpec;
        aiSpec.useAi = true;
        aiSpec.aiKeyForFile = [](const char*) { return std::string("dark-key"); };
        aiSpec.loadAiOverride = makeOverrideFn(darkPixels);
        const auto darkResult = sony2fuji::hdr::decodeCameraRaw(darkPath.u8string().c_str(), aiSpec);
        require(darkResult.pixels.hdr.width == kWidth && darkResult.pixels.hdr.height == kHeight,
                "synthetic dark HDR decode geometry mismatch");
        const auto stats = sony2fuji::detail::lastCameraAIHighlightProtectionStats();
        require(!stats.ranReference && stats.activeBlocks == 0 && stats.roiPixels == 0,
                "dark frame unexpectedly ran a reference demosaic");
    }

    // 2. Localized highlight frame: ROI reference demosaic runs on sub-frame highlight block ONLY and yields exact parity.
    {
        sony2fuji::hdr::CameraRawDevelopmentSpec ordSpec;
        const auto ordinary = sony2fuji::hdr::decodeCameraRaw(highlightPath.u8string().c_str(), ordSpec);

        sony2fuji::hdr::CameraRawDevelopmentSpec aiSpec;
        aiSpec.useAi = true;
        aiSpec.aiKeyForFile = [](const char*) { return std::string("hl-key"); };
        aiSpec.loadAiOverride = makeOverrideFn(hlPixels);
        const auto ai = sony2fuji::hdr::decodeCameraRaw(highlightPath.u8string().c_str(), aiSpec);
        const auto stats = sony2fuji::detail::lastCameraAIHighlightProtectionStats();
        require(stats.ranReference && stats.activeBlocks > 0 && stats.activeBlocks < stats.totalBlocks,
                "localized highlight frame did not take ROI-scoped reference demosaic path");
        require(stats.roiPixels > 0 && stats.roiPixels < uint64_t(kWidth) * kHeight,
                "localized highlight ROI demosaiced the full frame");

        // Under HDR v4 + useAi, capture sharpening is skipped (rawDetail on == off bit-for-bit)
        // and highlight-protection ROI succeeds cleanly.
        {
            sony2fuji::hdr::CameraRawDevelopmentSpec v4AiOn = aiSpec;
            v4AiOn.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
            v4AiOn.legacySonyCrop = false;
            v4AiOn.rawDetail = true;
            sony2fuji::hdr::CameraRawDevelopmentSpec v4AiOff = v4AiOn;
            v4AiOff.rawDetail = false;
            const auto outOn = sony2fuji::hdr::decodeCameraRaw(highlightPath.u8string().c_str(), v4AiOn);
            const auto outOff = sony2fuji::hdr::decodeCameraRaw(highlightPath.u8string().c_str(), v4AiOff);
            require(outOn.pixels.hdr.pixels.size() == outOff.pixels.hdr.pixels.size() &&
                    std::memcmp(outOn.pixels.hdr.pixels.data(), outOff.pixels.hdr.pixels.data(),
                                outOn.pixels.hdr.pixels.size() * sizeof(sony2fuji::RGB)) == 0,
                    "HDR v4 with useAi must skip capture sharpening (rawDetail on == off)");
        }

        std::vector<double> highlightDelta;
        size_t superWhiteChecked = 0, darkChanged = 0;
        require(ordinary.pixels.hdr.width == kWidth && ordinary.pixels.hdr.height == kHeight &&
                    ai.pixels.hdr.width == kWidth && ai.pixels.hdr.height == kHeight &&
                    ordinary.pixels.hdr.pixels.size() == ai.pixels.hdr.pixels.size(),
                "synthetic highlight output shape mismatch");
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const size_t idx = size_t(y) * kWidth + x;
                const auto& a = ordinary.pixels.hdr.pixels[idx];
                const auto& b = ai.pixels.hdr.pixels[idx];
                const float peak = std::max({a.r, a.g, a.b});
                if (peak >= 1.0f) {
                    require(std::memcmp(&a, &b, sizeof(sony2fuji::RGB)) == 0,
                            "single-demosaic ROI highlight protection diverged on peak >= 1.0f pixel");
                    ++superWhiteChecked;
                }
                const double la = 0.2126 * a.r + 0.7152 * a.g + 0.0722 * a.b;
                const double lb = 0.2126 * b.r + 0.7152 * b.g + 0.0722 * b.b;
                if (std::abs(lb - la) > 1e-4) ++darkChanged;
                if (la >= 1.0) highlightDelta.push_back(std::abs(std::log2(std::max(1e-6, lb) / la)));
            }
        }
        require(superWhiteChecked > 100 && darkChanged > 1000 && highlightDelta.size() > 100,
                "synthetic highlight fixture did not exercise both super-white and dark pixels");
        auto p95 = highlightDelta.begin() + highlightDelta.size() * 95 / 100;
        std::nth_element(highlightDelta.begin(), p95, highlightDelta.end());
        require(*p95 == 0.0, "single-demosaic ROI highlight protection non-zero P95 delta");
        std::cout << "PASS Camera RAW HDR single-demosaic highlight ROI: activeBlocks="
                  << stats.activeBlocks << '/' << stats.totalBlocks
                  << " roiPixels=" << stats.roiPixels << '/' << (uint64_t(kWidth) * kHeight)
                  << " superWhiteChecked=" << superWhiteChecked << '\n';
    }
}

static void lazySdrAndSinglePlaneExportTests(const char* input) {
    using sony2fuji::hdr::PairSnapshot;
    using sony2fuji::hdr::BufferViewDescriptor;
    auto toSnapshot = [](const sony2fuji_hdr_image_pair_v1& p) {
        auto toBuf = [](const sony2fuji_hdr_buffer_v1& b) {
            BufferViewDescriptor d;
            d.version = b.version;
            d.structSize = b.struct_size;
            d.data = b.data;
            d.sizeBytes = b.size_bytes;
            d.width = b.width;
            d.height = b.height;
            d.strideBytes = b.stride_bytes;
            d.pixelFormat = b.pixel_format;
            d.colorEncoding = b.color_encoding;
            d.isLinearFloat = (b.pixel_format == SONY2FUJI_HDR_RGB32F_LINEAR &&
                               b.color_encoding == SONY2FUJI_HDR_LINEAR_SRGB);
            d.isDisplaySrgb8 = false;
            d.contentHeadroom = b.content_headroom;
            d.headroomKind = b.headroom_kind;
            return d;
        };
        PairSnapshot s;
        s.ownerToken = p.owner_token;
        s.hdr = toBuf(p.hdr);
        s.sdr = toBuf(p.sdr);
        s.identity.nativeWidth = p.native_width;
        s.identity.nativeHeight = p.native_height;
        s.identity.outputNativeWidth = p.output_native_width;
        s.identity.outputNativeHeight = p.output_native_height;
        s.identity.orientationApplied = p.orientation_applied;
        s.identity.sourceIntent = p.source_intent;
        s.identity.renderIntent = p.render_intent;
        s.identity.isProxy = p.is_proxy;
        s.identity.decodeRevision = p.decode_revision;
        s.identity.sourceHeadroom = p.source_headroom;
        s.identity.sourceHeadroomKind = p.source_headroom_kind;
        std::copy_n(p.source_sha256, 32, s.sourceSha256.begin());
        return s;
    };
    auto readFileBytes = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        require(bool(f), "cannot read test output file");
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
    };

    TemporaryDirectory dir;
    Session session;
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    auto decodeOpts = init<sony2fuji_hdr_decode_options_v1>();
    decodeOpts.intent = SONY2FUJI_INTENT_FINAL;

    // (a) Lazy camera RAW decode defers SDR allocation while matching eager HDR byte-for-byte.
    Pair eager, lazy;
    require(sony2fuji_hdr_decode_camera_raw_json(session.value, input, &decodeOpts, nullptr, &eager.value, &diagnostic)
                == SONY2FUJI_STATUS_OK, "eager camera RAW decode failed");
    require(sony2fuji_hdr_decode_camera_raw_lazy_json(session.value, input, &decodeOpts, nullptr, &lazy.value, &diagnostic)
                == SONY2FUJI_STATUS_OK, "lazy camera RAW decode failed");
    require(lazy.value.hdr.data != nullptr && lazy.value.hdr.size_bytes == eager.value.hdr.size_bytes,
            "lazy camera RAW decode returned invalid HDR buffer");
    require(lazy.value.sdr.data == nullptr && lazy.value.sdr.size_bytes == 0 &&
                lazy.value.sdr.width == 0 && lazy.value.sdr.height == 0,
            "lazy camera RAW decode eagerly populated sdr descriptor");
    require(std::memcmp(lazy.value.hdr.data, eager.value.hdr.data, eager.value.hdr.size_bytes) == 0,
            "lazy camera RAW HDR plane differed from eager decode");
    {
        auto owned = sony2fuji::hdr::acquirePairRecord(toSnapshot(lazy.value));
        require(owned->pixels.derivedSdr && owned->pixels.sdr.pixels.empty() && owned->materializedSdr.pixels.empty(),
                "lazy camera RAW decode eagerly allocated SDR pixels in OwnedPairRecord");
    }

    // Operations that do not need SDR leave lazy's materializedSdr empty.
    float autoEvEager = 0.0f, autoEvLazy = 0.0f;
    require(sony2fuji_hdr_estimate_auto_exposure(&eager.value, 6500.0f, 0.0f, &autoEvEager, &diagnostic) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_estimate_auto_exposure(&lazy.value, 6500.0f, 0.0f, &autoEvLazy, &diagnostic) == SONY2FUJI_STATUS_OK &&
            autoEvEager == autoEvLazy,
            "auto exposure differed between eager and lazy sources");

    auto previewOpts = init<sony2fuji_hdr_render_options_v1>();
    previewOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    previewOpts.long_edge = 64;
    sony2fuji_hsl_probe* probe = nullptr;
    require(sony2fuji_hdr_create_hsl_probe_json(session.value, &lazy.value, &previewOpts, nullptr, 1, 1, &probe, &diagnostic)
                == SONY2FUJI_STATUS_OK && probe != nullptr,
            "create_hsl_probe_json failed on lazy camera RAW source");
    sony2fuji_hsl_probe_destroy(probe);

    const std::string simpleEdit = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{"exposure":{"ev":-0.5},"tone":{"contrast":1.12,"highlights":-0.15,"shadows":0.18,"saturation":1.08}}})";
    const std::string richEdit = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{"exposure":{"ev":-0.35},"white_balance":{"mode":"relative","relative_temperature":6800,"relative_tint":8},"tone":{"contrast":1.15,"highlights":-0.2,"shadows":0.12,"saturation":1.06},"color":{"vibrance":0.12},"effects":{"vignette_amount":-12,"grain_amount":8,"grain_size":37},"detail":{"sharpening":0.4,"clarity":0.14,"dehaze":0.1,"denoise":0.0},"geometry":{"crop":{"x":0.05,"y":0.05,"width":0.85,"height":0.85},"quarter_turns":1}},"output":{"output_sharpening":"low"}})";
    auto renderOpts = init<sony2fuji_hdr_render_options_v1>();
    renderOpts.intent = SONY2FUJI_INTENT_FINAL;

    // Parity on render_json (CPU & Auto/GPU).
    auto gpuCfg = init<sony2fuji_gpu_config>();
    for (sony2fuji_gpu_mode mode : {SONY2FUJI_GPU_OFF, SONY2FUJI_GPU_AUTO}) {
        gpuCfg.mode = mode;
        require(sony2fuji_session_set_gpu_config(session.value, &gpuCfg) == SONY2FUJI_STATUS_OK, "set gpu config failed");
        for (const auto& edit : {simpleEdit, richEdit}) {
            Pair refEdited, lazyEdited;
            const auto refSt = sony2fuji_hdr_render_json(session.value, &eager.value, &renderOpts, edit.c_str(), &refEdited.value, &diagnostic);
            if (refSt != SONY2FUJI_STATUS_OK) {
                throw std::runtime_error("ref render_json failed: status=" + std::to_string(refSt) +
                    " reason=" + std::to_string(diagnostic.reason) + " field=" + std::to_string(diagnostic.field) +
                    " edit=" + edit);
            }
            const auto lazySt = sony2fuji_hdr_render_json(session.value, &lazy.value, &renderOpts, edit.c_str(), &lazyEdited.value, &diagnostic);
            if (lazySt != SONY2FUJI_STATUS_OK) {
                throw std::runtime_error("lazy render_json failed: status=" + std::to_string(lazySt) +
                    " reason=" + std::to_string(diagnostic.reason) + " field=" + std::to_string(diagnostic.field) +
                    " edit=" + edit);
            }
            require(refEdited.value.hdr.size_bytes == lazyEdited.value.hdr.size_bytes &&
                    std::memcmp(refEdited.value.hdr.data, lazyEdited.value.hdr.data, refEdited.value.hdr.size_bytes) == 0 &&
                    refEdited.value.sdr.size_bytes == lazyEdited.value.sdr.size_bytes &&
                    std::memcmp(refEdited.value.sdr.data, lazyEdited.value.sdr.data, refEdited.value.sdr.size_bytes) == 0,
                    "lazy render_json output differed byte-for-byte from eager render_json");
        }
    }

    // (b) Direct encodeJPEGPlanes test proving HDR plane is freed before SDR plane is produced.
    {
        auto ownedEager = sony2fuji::hdr::acquirePairRecord(toSnapshot(eager.value));
        const auto expectedJpeg = sony2fuji::hdr::encodeJPEG(ownedEager->pixels, 92, SONY2FUJI_HDR_COLOR_DISPLAY_P3);
        int live = 0, maxConcurrent = 0;
        bool hdrAliveAtSdrStart = false;
        bool hdrProduced = false, sdrProduced = false;
        struct PlaneGuard {
            int& live;
            explicit PlaneGuard(int& count) : live(count) { ++live; }
            ~PlaneGuard() { --live; }
        };
        const auto planeJpeg = sony2fuji::hdr::encodeJPEGPlanes(
            uint32_t(ownedEager->pixels.hdr.width), uint32_t(ownedEager->pixels.hdr.height),
            92, SONY2FUJI_HDR_COLOR_DISPLAY_P3,
            [&](bool hdr, const std::function<void(sony2fuji::ImageData)>& consume) {
                PlaneGuard guard(live);
                maxConcurrent = std::max(maxConcurrent, live);
                if (hdr) {
                    hdrProduced = true;
                    consume(ownedEager->pixels.hdr);
                } else {
                    if (hdrProduced && live > 1) hdrAliveAtSdrStart = true;
                    sdrProduced = true;
                    consume(ownedEager->pixels.sdr);
                }
            });
        require(hdrProduced && sdrProduced && maxConcurrent == 1 && !hdrAliveAtSdrStart,
                "encodeJPEGPlanes held HDR and SDR planes concurrently");
        require(planeJpeg == expectedJpeg, "encodeJPEGPlanes bytes differed from encodeJPEG");
    }

    // (b) + (c) Single-plane render-and-export JPEG / SDR / HEIF telemetry + byte-for-byte parity.
    auto hdrExportCfg = init<sony2fuji_hdr_export_config_v1>();
    hdrExportCfg.jpeg_quality = 92;
    hdrExportCfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
    hdrExportCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    for (sony2fuji_gpu_mode mode : {SONY2FUJI_GPU_OFF, SONY2FUJI_GPU_AUTO}) {
        gpuCfg.mode = mode;
        require(sony2fuji_session_set_gpu_config(session.value, &gpuCfg) == SONY2FUJI_STATUS_OK, "set gpu config failed");
        for (size_t idx = 0; idx < 2; ++idx) {
            const auto& edit = idx == 0 ? simpleEdit : richEdit;
            Pair refEdited;
            require(sony2fuji_hdr_render_json(session.value, &eager.value, &renderOpts, edit.c_str(), &refEdited.value, &diagnostic)
                        == SONY2FUJI_STATUS_OK, "reference render_json failed");
            const auto tag = std::to_string(uint32_t(mode)) + "-" + std::to_string(idx);
            const auto refHdrPath = dir.path / ("ref-hdr-" + tag + ".jpg");
            const auto directHdrPath = dir.path / ("direct-hdr-" + tag + ".jpg");
            require(sony2fuji_hdr_export_jpeg(&refEdited.value, &hdrExportCfg, refHdrPath.u8string().c_str(), &diagnostic)
                        == SONY2FUJI_STATUS_OK, "reference export_jpeg failed");
            float directHeadroom = 0.0f;
            sony2fuji::hdr::resetExportPlaneTelemetry();
            require(sony2fuji_hdr_render_export_jpeg_json(session.value, &lazy.value, &renderOpts, edit.c_str(),
                        &hdrExportCfg, directHdrPath.u8string().c_str(), &directHeadroom, &diagnostic) == SONY2FUJI_STATUS_OK,
                    "render_export_jpeg_json failed");
            const auto tel = sony2fuji::hdr::exportPlaneTelemetry();
            require(tel.hdrProduced == 1 && tel.sdrProduced == 1 && tel.maxConcurrentEdited == 1,
                    "render_export_jpeg_json retained edited HDR+SDR planes concurrently");
            require(directHeadroom == refEdited.value.hdr.content_headroom,
                    "render_export_jpeg_json out_edited_headroom differed from render_json");
            require(readFileBytes(directHdrPath) == readFileBytes(refHdrPath),
                    "render_export_jpeg_json bytes differed from render_json + export_jpeg");

            for (uint32_t fmt : {uint32_t(SONY2FUJI_OUTPUT_JPEG), uint32_t(SONY2FUJI_OUTPUT_PNG), uint32_t(SONY2FUJI_OUTPUT_DNG)}) {
                auto sdrCfg = init<sony2fuji_hdr_sdr_export_config_v1>();
                sdrCfg.output_format = fmt;
                sdrCfg.quality = 92;
                const std::string ext = fmt == SONY2FUJI_OUTPUT_JPEG ? ".jpg" : (fmt == SONY2FUJI_OUTPUT_PNG ? ".png" : ".dng");
                const auto refSdrPath = dir.path / ("ref-sdr-" + tag + ext);
                const auto directSdrPath = dir.path / ("direct-sdr-" + tag + ext);
                require(sony2fuji_hdr_export_sdr(&refEdited.value, &sdrCfg, refSdrPath.u8string().c_str(), &diagnostic)
                            == SONY2FUJI_STATUS_OK, "reference export_sdr failed");
                sony2fuji::hdr::resetExportPlaneTelemetry();
                require(sony2fuji_hdr_render_export_sdr_json(session.value, &lazy.value, &renderOpts, edit.c_str(),
                            &sdrCfg, directSdrPath.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
                        "render_export_sdr_json failed");
                const auto sdrTel = sony2fuji::hdr::exportPlaneTelemetry();
                require(sdrTel.hdrProduced == 0 && sdrTel.sdrProduced == 1 && sdrTel.maxConcurrentEdited == 1,
                        "render_export_sdr_json produced HDR plane or held multiple edited planes");
                require(readFileBytes(directSdrPath) == readFileBytes(refSdrPath),
                        "render_export_sdr_json bytes differed from render_json + export_sdr");
            }

            if (sony2fuji_hdr_heif_export_available() && idx == 0) {
                auto heifCfg = hdrExportCfg;
                heifCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO;
                const auto refHeifPath = dir.path / ("ref-hdr-" + tag + ".heic");
                const auto directHeifPath = dir.path / ("direct-hdr-" + tag + ".heic");
                require(sony2fuji_hdr_export_heif(&refEdited.value, &heifCfg, refHeifPath.u8string().c_str(), &diagnostic)
                            == SONY2FUJI_STATUS_OK, "reference export_heif failed");
                float heifHeadroom = 0.0f;
                sony2fuji::hdr::resetExportPlaneTelemetry();
                require(sony2fuji_hdr_render_export_heif_json(session.value, &lazy.value, &renderOpts, edit.c_str(),
                            &heifCfg, directHeifPath.u8string().c_str(), &heifHeadroom, &diagnostic) == SONY2FUJI_STATUS_OK,
                        "render_export_heif_json failed");
                const auto heifTel = sony2fuji::hdr::exportPlaneTelemetry();
                require(heifTel.hdrProduced == 1 && heifTel.sdrProduced == 1 && heifTel.maxConcurrentEdited == 1,
                        "render_export_heif_json retained edited HDR+SDR planes concurrently");
                require(heifHeadroom == refEdited.value.hdr.content_headroom,
                        "render_export_heif_json out_edited_headroom differed from render_json");
                Pair decodedDirect;
                require(sony2fuji_hdr_decode(directHeifPath.u8string().c_str(), &decodeOpts, &decodedDirect.value, &diagnostic)
                            == SONY2FUJI_STATUS_OK, "direct HEIF decode failed");
                verifyHEIFRenditions(refEdited.value, decodedDirect.value);
            }
        }
    }

    // Identity exports directly from lazy source also match eager identity byte-for-byte.
    {
        const auto idRefHdr = dir.path / "id-ref.jpg";
        const auto idLazyHdr = dir.path / "id-lazy.jpg";
        require(sony2fuji_hdr_export_jpeg(&eager.value, &hdrExportCfg, idRefHdr.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK &&
                sony2fuji_hdr_export_jpeg(&lazy.value, &hdrExportCfg, idLazyHdr.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK &&
                readFileBytes(idRefHdr) == readFileBytes(idLazyHdr),
                "identity lazy export_jpeg bytes differed from eager");
        for (uint32_t fmt : {uint32_t(SONY2FUJI_OUTPUT_JPEG), uint32_t(SONY2FUJI_OUTPUT_PNG), uint32_t(SONY2FUJI_OUTPUT_DNG)}) {
            auto sdrCfg = init<sony2fuji_hdr_sdr_export_config_v1>();
            sdrCfg.output_format = fmt;
            sdrCfg.quality = 92;
            const std::string ext = fmt == SONY2FUJI_OUTPUT_JPEG ? ".jpg" : (fmt == SONY2FUJI_OUTPUT_PNG ? ".png" : ".dng");
            const auto idRefSdr = dir.path / ("id-ref-sdr" + ext);
            const auto idLazySdr = dir.path / ("id-lazy-sdr" + ext);
            require(sony2fuji_hdr_export_sdr(&eager.value, &sdrCfg, idRefSdr.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK &&
                    sony2fuji_hdr_export_sdr(&lazy.value, &sdrCfg, idLazySdr.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK &&
                    readFileBytes(idRefSdr) == readFileBytes(idLazySdr),
                    "identity lazy export_sdr bytes differed from eager");
        }
    }

    // Confirm none of the non-SDR operations above silently materialized SDR on lazy.
    {
        auto owned = sony2fuji::hdr::acquirePairRecord(toSnapshot(lazy.value));
        require(owned->materializedSdr.pixels.empty(),
                "render/probe/auto-exposure/export unexpectedly materialized lazy SDR");
    }

    // Mid-export cancellation leaves no output file.
    {
        std::atomic<int> cancelFlag{0};
        sony2fuji_session_set_cancellation_callback(session.value,
            [](void* ctx) -> int32_t { return static_cast<std::atomic<int>*>(ctx)->load(); }, &cancelFlag);
        sony2fuji_session_set_hdr_progress_callback(session.value,
            [](void* ctx, uint32_t done, uint32_t) {
                if (done >= 50) static_cast<std::atomic<int>*>(ctx)->store(1);
            }, &cancelFlag);
        const auto cancelPath = dir.path / "cancelled.jpg";
        const auto status = sony2fuji_hdr_render_export_jpeg_json(session.value, &lazy.value, &renderOpts,
            simpleEdit.c_str(), &hdrExportCfg, cancelPath.u8string().c_str(), nullptr, &diagnostic);
        sony2fuji_session_set_hdr_progress_callback(session.value, nullptr, nullptr);
        sony2fuji_session_set_cancellation_callback(session.value, nullptr, nullptr);
        require(status == SONY2FUJI_STATUS_CANCELLED && !std::filesystem::exists(cancelPath),
                "cancelled render_export_jpeg_json did not abort cleanly without output");
    }

    // Concurrent ensure_sdr returns one immutable buffer matching eager SDR byte-for-byte.
    {
        std::array<sony2fuji_hdr_buffer_v1, 4> buffers{};
        std::array<sony2fuji_status, 4> statuses{};
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i) {
            threads.emplace_back([&, i] {
                auto localDiag = init<sony2fuji_hdr_diagnostic_v1>();
                buffers[i] = init<sony2fuji_hdr_buffer_v1>();
                statuses[i] = sony2fuji_hdr_ensure_sdr(&lazy.value, &buffers[i], &localDiag);
            });
        }
        for (auto& t : threads) t.join();
        for (int i = 0; i < 4; ++i) {
            require(statuses[i] == SONY2FUJI_STATUS_OK &&
                        buffers[i].data != nullptr &&
                        buffers[i].data == buffers[0].data &&
                        buffers[i].size_bytes == eager.value.sdr.size_bytes &&
                        std::memcmp(buffers[i].data, eager.value.sdr.data, eager.value.sdr.size_bytes) == 0,
                    "concurrent ensure_sdr failed or diverged from eager SDR");
        }
        require(lazy.value.sdr.data == nullptr && lazy.value.sdr.size_bytes == 0,
                "ensure_sdr mutated the caller's value snapshot");
    }

    std::cout << "PASS lazy SDR on-demand allocation, single-plane export telemetry, cancellation, concurrency, and byte-for-byte parity\n";
}

struct MemoryBudgetScope {
    static inline uint64_t gAvailable = 0;
    static uint64_t provide() { return gAvailable; }
    explicit MemoryBudgetScope(uint64_t avail) {
        gAvailable = avail;
        sony2fuji::hdr::availableMemoryTestOverride = &provide;
    }
    ~MemoryBudgetScope() { sony2fuji::hdr::availableMemoryTestOverride = nullptr; }
};

void pairStreamingFallbackTests() {
    using namespace sony2fuji;
    using BudgetScope = MemoryBudgetScope;
    auto readBytes = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
    };

    // 4000x2500 = 10 MP:
    //   in-memory admitMemory(10M * 64) = 610.35 MiB
    //   streaming admitStreamingMemory(10M * 42 + 128 MiB) = 528.54 MiB
    // With available = 860 MiB:
    //   admitMemory budget (65%) = 559.0 MiB -> REJECTS in-memory!
    //   admitStreamingMemory budget = 604 MiB (Apple) / 559.0 MiB (Portable) -> SUCCEEDS via streaming!
    // With available = 400 MiB:
    //   admitStreamingMemory budget = 144 MiB (Apple) / 260 MiB (Portable) -> H2 OOM!
    constexpr int kW = 4000, kH = 2500;
    HDRImagePair src;
    src.hdr = ImageData(kW, kH);
    src.nativeWidth = kW;
    src.nativeHeight = kH;
    src.derivedSdr = true;
    src.sourceHeadroom = 4.0f;
    src.sourceQuality = HDRQuality::Final;
    src.renderQuality = HDRQuality::Final;
    src.decodeRevision = 1;
    for (int y = 0; y < kH; ++y) {
        const float gy = 0.05f + 0.55f * float(y) / float(kH - 1);
        RGB* row = src.hdr.pixels.data() + size_t(y) * kW;
        for (int x = 0; x < kW; ++x) {
            const float gx = 0.04f + 0.65f * float(x) / float(kW - 1);
            const float boost = (x > kW / 2 && y > kH / 2) ? 3.2f : 1.0f;
            row[x] = {gx * boost, gy * boost, 0.14f * boost};
        }
    }

    TemporaryDirectory dir;
    hdr::ExportSourceMetadata meta{};
    HDRExportConfig cfg{};
    cfg.jpegQuality = 90;
    cfg.baseColor = kHdrColorDisplayP3;
    cfg.metadataPolicy = kHdrMetadataIsoXmp;

    HDRRenderOptions editOpts;
    editOpts.intent = HDRQuality::Final;
    editOpts.exposureEV = 0.25f;
    editOpts.contrast = 10.0f;

    // 1. Reference in-memory renderAndExportJPEG (no memory pressure)
    const auto refRender = dir.path / "ref-render.jpg";
    float refHeadroom = 0.0f;
    hdr::resetExportPlaneTelemetry();
    {
        const hdr::ScopedHdrGpuMode cpuScope(GpuMode::Off);
        hdr::renderAndExportJPEG(src, meta, editOpts, cfg, refRender.u8string().c_str(), &refHeadroom);
    }
    require(hdr::exportPlaneTelemetry().streamedFallbackCount == 0,
            "unconstrained renderAndExportJPEG unexpectedly took streaming fallback");

    // 2. Tight memory (860 MiB): in-memory rejected, streaming fallback succeeds byte-for-byte!
    const auto streamedRender = dir.path / "streamed-render.jpg";
    float streamedHeadroom = 0.0f;
    hdr::resetExportPlaneTelemetry();
    {
        BudgetScope tight(860ull << 20);
        const hdr::ScopedHdrGpuMode autoScope(GpuMode::Auto);
        hdr::renderAndExportJPEG(src, meta, editOpts, cfg, streamedRender.u8string().c_str(), &streamedHeadroom);
    }
    require(hdr::exportPlaneTelemetry().streamedFallbackCount == 1,
            "renderAndExportJPEG did not fall back to streaming when admission rejected");
    require(streamedHeadroom == refHeadroom,
            "streamed renderAndExportJPEG headroom differed from in-memory reference");
    require(readBytes(streamedRender) == readBytes(refRender),
            "streamed renderAndExportJPEG output differed from in-memory reference");

    // 3. GPU Force must NEVER silently fall back to CPU streaming
    const auto forceOut = dir.path / "force-gpu.jpg";
    hdr::resetExportPlaneTelemetry();
    bool forceRejected = false;
    {
        BudgetScope tight(860ull << 20);
        const hdr::ScopedHdrGpuMode forceScope(GpuMode::Force);
        try {
            hdr::renderAndExportJPEG(src, meta, editOpts, cfg, forceOut.u8string().c_str(), nullptr);
        } catch (const hdr::Error& err) {
            forceRejected = (err.status == RenderStatus::OutOfMemory || err.status == RenderStatus::Unsupported);
        }
    }
    require(forceRejected && hdr::exportPlaneTelemetry().streamedFallbackCount == 0 && !std::filesystem::exists(forceOut),
            "GPU Force mode silently fell back to CPU streaming");

    // 4. Exhausted memory (400 MiB): even streaming exceeds budget -> H2 OOM returned!
    const auto oomRender = dir.path / "oom-render.jpg";
    bool gotRenderOom = false;
    {
        BudgetScope tiny(400ull << 20);
        const hdr::ScopedHdrGpuMode autoScope(GpuMode::Auto);
        try {
            hdr::renderAndExportJPEG(src, meta, editOpts, cfg, oomRender.u8string().c_str(), nullptr);
        } catch (const hdr::Error& err) {
            const std::string msg(err.what());
            gotRenderOom = err.status == RenderStatus::OutOfMemory &&
                           err.reason == kHdrReasonOutOfMemory &&
                           err.hasMemoryBudget &&
                           err.neededBytes > err.availableBytes &&
                           msg.find("SDR export") != std::string::npos &&
                           msg.find("smaller size") != std::string::npos;
        }
    }
    require(gotRenderOom && !std::filesystem::exists(oomRender),
            "exhausted streaming fallback did not return H2 OOM error or wrote partial output");

    // 5. exportImagePairJPEG fallback + byte-for-byte parity + exhausted OOM
    const auto refPair = dir.path / "ref-pair.jpg";
    const auto streamedPair = dir.path / "streamed-pair.jpg";
    const auto oomPair = dir.path / "oom-pair.jpg";
    hdr::resetExportPlaneTelemetry();
    hdr::exportImagePairJPEG(src, meta, cfg, refPair.u8string().c_str());
    require(hdr::exportPlaneTelemetry().streamedFallbackCount == 0,
            "unconstrained exportImagePairJPEG unexpectedly took streaming fallback");
    hdr::resetExportPlaneTelemetry();
    {
        BudgetScope tight(860ull << 20);
        hdr::exportImagePairJPEG(src, meta, cfg, streamedPair.u8string().c_str());
    }
    require(hdr::exportPlaneTelemetry().streamedFallbackCount == 1,
            "exportImagePairJPEG did not fall back to streaming when admission rejected");
    require(readBytes(streamedPair) == readBytes(refPair),
            "streamed exportImagePairJPEG output differed from in-memory reference");

    bool gotPairOom = false;
    {
        BudgetScope tiny(400ull << 20);
        try {
            hdr::exportImagePairJPEG(src, meta, cfg, oomPair.u8string().c_str());
        } catch (const hdr::Error& err) {
            gotPairOom = err.status == RenderStatus::OutOfMemory &&
                         err.reason == kHdrReasonOutOfMemory &&
                         err.hasMemoryBudget &&
                         err.neededBytes > err.availableBytes;
        }
    }
    require(gotPairOom && !std::filesystem::exists(oomPair),
            "exhausted exportImagePairJPEG fallback did not return H2 OOM error");
    std::cout << "PASS pair streaming fallback (10 MP byte-identical, Force-GPU guard, H2 OOM)\n";
}

int main(int argc, char** argv) {
    try {
        if (argc == 5 && std::string(argv[1]) == "--calibrated") {
            calibratedDevelopment(argv[2],std::string(argv[3]) == "-" ? nullptr : argv[3],std::stof(argv[4]));
            return 0;
        }
        if (argc == 5 && std::string(argv[1]) == "--ai") {
            calibratedAI(argv[2], argv[3], argv[4]);
            return 0;
        }
        if (argc == 3 && std::string(argv[1]) == "--ai-unavailable") {
            unavailableDirectML(argv[2]);
            return 0;
        }
        const auto fixture = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        unavailableTemperatureWB(fixture);
        singleDemosaicHighlightRoiRegression();
        lazySdrAndSinglePlaneExportTests(fixture.c_str());
        const auto* external = std::getenv("RAWLAB_TEST_CAMERA_HDR");
        const auto* input = external ? external : fixture.c_str();
        auto info = init<sony2fuji_hdr_source_info_v1>();
        auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
        require(sony2fuji_hdr_probe_camera_raw(input, &info, &diagnostic) == SONY2FUJI_STATUS_OK,
              "validated Bayer RAW was rejected");
        require(info.container == SONY2FUJI_HDR_CONTAINER_CAMERA_RAW && info.width > 32 && info.height > 32,
              "RAW probe did not describe the native source");
        auto options = init<sony2fuji_hdr_decode_options_v1>();
        options.intent = SONY2FUJI_INTENT_PREVIEW;
        options.long_edge = external ? 1536 : 32;
        Session session;
        Pair preview;
        require(sony2fuji_hdr_prepare_camera_raw_ai(session.value, input, nullptr, nullptr, &diagnostic)
                  == SONY2FUJI_STATUS_UNSUPPORTED && diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_AI,
              "unconfigured HDR AI preparation was accepted");
        require(sony2fuji_hdr_decode_camera_raw_with_ai(session.value, input, &options, nullptr, &preview.value, &diagnostic)
                  == SONY2FUJI_STATUS_UNSUPPORTED && diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_AI &&
                  !preview.value.owner_token, "explicit HDR AI decoded without a configured GPU session");
        if (sony2fuji_hdr_camera_ai_available()) {
            Session aiSession;
            sony2fuji_ai_denoise_config aiConfig{};
            aiConfig.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
            aiConfig.struct_size = sizeof(aiConfig);
            aiConfig.enabled = 1;
#ifdef _WIN32
            aiConfig.backend = SONY2FUJI_AI_DIRECTML;
#else
            aiConfig.backend = SONY2FUJI_AI_COREML;
#endif
            aiConfig.model_directory = TEST_FIXTURE_DIR;
            aiConfig.cache_directory = TEST_FIXTURE_DIR;
            require(sony2fuji_session_set_ai_denoise(aiSession.value, &aiConfig) == SONY2FUJI_STATUS_OK,
                  "could not configure AI session for HDR callback exception check");
            struct ForeignHDRCallbackException {};
            require(sony2fuji_hdr_prepare_camera_raw_ai(aiSession.value, input,
                      [](void*, int32_t, uint64_t, uint64_t) -> int32_t { throw ForeignHDRCallbackException{}; },
                      nullptr, &diagnostic) == SONY2FUJI_STATUS_PROCESSING_ERROR &&
                      diagnostic.reason == SONY2FUJI_HDR_REASON_CAMERA_AI &&
                      sony2fuji_session_get_ai_error(aiSession.value)[0] != '\0',
                  "non-std::exception in HDR AI progress callback bypassed CAMERA_AI diagnostics");
        }
        sony2fuji_session_set_cancellation_callback(session.value, [](void*) -> int32_t { return 1; }, nullptr);
        require(sony2fuji_hdr_decode_camera_raw(session.value, input, &options, &preview.value, &diagnostic)
                  == SONY2FUJI_STATUS_CANCELLED && !preview.value.owner_token, "cancelled RAW decode published pixels");
        sony2fuji_session_set_cancellation_callback(session.value, nullptr, nullptr);
        auto gpu = init<sony2fuji_gpu_config>();
        gpu.mode = SONY2FUJI_GPU_FORCE;
        require(sony2fuji_session_set_gpu_config(session.value, &gpu) == SONY2FUJI_STATUS_OK,
              "could not configure GPU Force");
        require(sony2fuji_hdr_decode_camera_raw(session.value, input, &options, &preview.value, &diagnostic)
                  == SONY2FUJI_STATUS_UNSUPPORTED && diagnostic.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU,
              "camera RAW HDR silently fell back in GPU Force mode");
        gpu.mode = SONY2FUJI_GPU_AUTO;
        require(sony2fuji_session_set_gpu_config(session.value, &gpu) == SONY2FUJI_STATUS_OK,
              "could not configure GPU Auto");
        auto start = Clock::now();
        const uint64_t rawDecodesBefore = sony2fuji_session_get_raw_decode_count(session.value);
        require(sony2fuji_hdr_decode_camera_raw(session.value, input, &options, &preview.value, &diagnostic)
                  == SONY2FUJI_STATUS_OK && sony2fuji_session_get_last_backend(session.value) == SONY2FUJI_BACKEND_CPU,
              "RAW preview failed to report its CPU fallback");
        require(sony2fuji_session_get_raw_decode_count(session.value) == rawDecodesBefore + 1,
              "camera RAW HDR decode did not increment session raw_decode_count");
        require(std::max(preview.value.hdr.width, preview.value.hdr.height) == options.long_edge && preview.value.is_proxy &&
              preview.value.native_width == info.width && preview.value.native_height == info.height &&
              preview.value.source_headroom_kind == SONY2FUJI_HDR_HEADROOM_UNKNOWN,
              "RAW preview lost native dimensions or claimed full-source measurements");
        const auto previewMs = elapsed(start);
        if (external && std::getenv("RAWLAB_TEST_CAMERA_HDR_PREVIEW_ONLY")) {
            std::cout << "RAW preview " << preview.value.hdr.width << 'x' << preview.value.hdr.height
                      << ", " << previewMs << " ms\n";
            return 0;
        }
        auto request = init<sony2fuji_hdr_request_v1>();
        request.hdr_processing_version = 1;
        request.intent = SONY2FUJI_INTENT_FINAL;
        request.temperature = 6500;
        request.crop_width = request.crop_height = 1;
        Pair rendered;
        require(sony2fuji_hdr_render(session.value, &preview.value, &request, &rendered.value, &diagnostic)
                  == SONY2FUJI_STATUS_INVALID_ARGUMENT && diagnostic.reason == SONY2FUJI_HDR_REASON_PREVIEW_SOURCE,
              "RAW preview was accepted for FINAL rendering");
        std::array<uint8_t, 32> previewIdentity{};
        std::copy_n(preview.value.source_sha256, previewIdentity.size(), previewIdentity.begin());
        sony2fuji_hdr_release_pair(&preview.value);

        options.intent = SONY2FUJI_INTENT_FINAL;
        options.long_edge = 0;
        Pair source;
        start = Clock::now();
        require(sony2fuji_hdr_decode_camera_raw(nullptr, input, &options, &source.value, &diagnostic)
                  == SONY2FUJI_STATUS_OK, "full RAW HDR decode failed");
        require(source.value.hdr.width == info.width && source.value.hdr.height == info.height,
              "full RAW decode lost native dimensions");
        require(external || source.value.source_headroom > 1.05f, "full RAW decode lost the synthetic highlight steps");
        require(std::all_of(previewIdentity.begin(), previewIdentity.end(), [](uint8_t x) { return x == 0; }) &&
              std::equal(previewIdentity.begin(), previewIdentity.end(), source.value.source_sha256),
              "Camera RAW preview and FINAL must leave the unused source digest zero");
        const auto finalMs = elapsed(start);
        if (!external) cameraDevelopment(input, source.value);
        const auto* sdr = static_cast<const float*>(source.value.sdr.data);
        require(std::all_of(sdr, sdr + source.value.sdr.size_bytes / sizeof(float),
                          [](float x) { return x >= 0 && x <= 1; }), "SDR base exceeded its output gamut");
        const float headroom = source.value.source_headroom;
        request.exposure_ev = external ? 2 : -1;
        rendered.value = init<sony2fuji_hdr_image_pair_v1>();
        start = Clock::now();
        require(sony2fuji_hdr_render(session.value, &source.value, &request, &rendered.value, &diagnostic)
                  == SONY2FUJI_STATUS_OK, "RAW HDR edit failed");
        if (external) {
            const auto* before = static_cast<const float*>(source.value.hdr.data);
            const auto* after = static_cast<const float*>(rendered.value.hdr.data);
            require(std::equal(before, before + source.value.hdr.size_bytes / sizeof(float), after,
                             [](float a, float b) { return b == 4 * a; }),
                  "RAW edit changed the color ratios or clipped before export");
        } else {
            require(std::abs(rendered.value.hdr.content_headroom - std::max(1.0f, headroom / 2)) < 1e-5f,
                  "user exposure did not move recovered high values by one stop");
        }
        const auto renderMs = elapsed(start);
        auto& exportPair = external ? rendered.value : source.value;
        sony2fuji_hdr_release_pair(external ? &source.value : &rendered.value);
        TemporaryDirectory directory;
        const auto jpeg = (directory.path / "raw-hdr.jpg").u8string();
        auto config = init<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality = 92;
        config.base_color = SONY2FUJI_HDR_COLOR_SRGB;
        config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        start = Clock::now();
        require(sony2fuji_hdr_export_jpeg(&exportPair, &config, jpeg.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
              "RAW HDR gain-map export failed");
        const auto exportMs = elapsed(start);
        if (!external) {
            const auto heif = (directory.path / "raw-hdr.heic").u8string();
            auto heifConfig = config;
            heifConfig.metadata_policy = SONY2FUJI_HDR_METADATA_ISO;
            if (sony2fuji_hdr_heif_export_available()) {
                const auto status = sony2fuji_hdr_export_heif(&exportPair,&heifConfig,heif.c_str(),&diagnostic);
                if (status != SONY2FUJI_STATUS_OK)
                    throw std::runtime_error("HDR HEIF export failed: " + std::to_string(status) + "/" + std::to_string(diagnostic.reason));
                auto heifInfo = init<sony2fuji_hdr_source_info_v1>();
                require(sony2fuji_hdr_probe(heif.c_str(),&heifInfo,&diagnostic) == SONY2FUJI_STATUS_OK &&
                    heifInfo.container == SONY2FUJI_HDR_CONTAINER_HEIF && heifInfo.protocol == SONY2FUJI_HDR_PROTOCOL_ISO &&
                    heifInfo.orientation == 1 && heifInfo.width == exportPair.hdr.width && heifInfo.height == exportPair.hdr.height &&
                    heifInfo.content_headroom > 1 && heifInfo.color_description == SONY2FUJI_HDR_COLOR_SRGB,
                    "HDR HEIF lost its color, orientation, headroom or ISO gain map");
                Pair decoded;
                require(sony2fuji_hdr_decode(heif.c_str(),&options,&decoded.value,&diagnostic) == SONY2FUJI_STATUS_OK &&
                    decoded.value.hdr.width == heifInfo.width && decoded.value.sdr.width == heifInfo.width,
                    "HDR HEIF did not decode into both renditions");
                verifyHEIFRenditions(exportPair,decoded.value);
                const auto bytes = [&] {
                    std::ifstream stream(heif,std::ios::binary);
                    return std::vector<char>(std::istreambuf_iterator<char>(stream),{});
                };
                const auto previous = bytes();
                require(sony2fuji_hdr_export_heif(&exportPair,&config,heif.c_str(),&diagnostic) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                    !previous.empty() && bytes() == previous,
                    "Invalid HEIF metadata policy replaced an existing output");
                if (const auto* accepted = std::getenv("RAWLAB_TEST_HDR_HEIF_OUTPUT"))
                    std::filesystem::copy_file(std::filesystem::u8path(heif),std::filesystem::u8path(accepted));
                Pair dark;
                request.exposure_ev = -4;
                require(sony2fuji_hdr_render(session.value,&exportPair,&request,&dark.value,&diagnostic) == SONY2FUJI_STATUS_OK &&
                    dark.value.hdr.content_headroom == 1, "Could not construct a below-white HDR edit");
                const auto darkPath = (directory.path / "below-white.heic").u8string();
                auto borrowedDark = dark.value;
                borrowedDark.owner_token = 0;
                const auto darkStatus = sony2fuji_hdr_export_heif(&borrowedDark,&heifConfig,darkPath.c_str(),&diagnostic);
                if (darkStatus != SONY2FUJI_STATUS_OK)
                    throw std::runtime_error("Below-white HDR HEIF export failed: " + std::to_string(darkStatus) + "/" + std::to_string(diagnostic.reason));
                Pair darkDecoded;
                require(sony2fuji_hdr_decode(darkPath.c_str(),&options,&darkDecoded.value,&diagnostic) == SONY2FUJI_STATUS_OK,
                      "Below-white HEIF did not decode into both renditions");
                verifyHEIFRenditions(dark.value,darkDecoded.value);
            } else {
                require(sony2fuji_hdr_export_heif(&exportPair,&heifConfig,heif.c_str(),&diagnostic) == SONY2FUJI_STATUS_UNSUPPORTED &&
                    !std::filesystem::exists(heif), "An unavailable HEIF encoder wrote a file");
            }
            const auto sdrPath = (directory.path / "raw-sdr.jpg").u8string();
            auto sdrConfig = init<sony2fuji_hdr_sdr_export_config_v1>();
            sdrConfig.output_format = SONY2FUJI_OUTPUT_JPEG;
            sdrConfig.quality = 92;
            require(sony2fuji_hdr_export_sdr(&exportPair, &sdrConfig, sdrPath.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
                  "RAW HDR SDR-compatible export failed");
            auto sdrInfo = init<sony2fuji_hdr_source_info_v1>();
            require(sony2fuji_hdr_probe_camera_raw(sdrPath.c_str(), &sdrInfo, &diagnostic) == SONY2FUJI_STATUS_UNSUPPORTED &&
                  diagnostic.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                  "ordinary JPEG was accepted as a camera RAW source");
        }
        sony2fuji_hdr_release_pair(&exportPair);
        Pair reimport;
        require(sony2fuji_hdr_decode(jpeg.c_str(), &options, &reimport.value, &diagnostic) == SONY2FUJI_STATUS_OK &&
              reimport.value.hdr.width == info.width && reimport.value.hdr.height == info.height &&
              reimport.value.hdr.content_headroom > 1.0f,
              "gain-map JPEG round trip lost native dimensions or HDR highlights");
        std::cout << "RAW " << info.width << "x" << info.height << ", source headroom " << headroom
                  << ", JPEG headroom " << reimport.value.hdr.content_headroom
                  << ", ms preview/final/edit/export " << previewMs << '/' << finalMs << '/'
                  << renderMs << '/' << exportMs << '\n';
        if (!external) {
            pairStreamingFallbackTests();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
