#include "test_harness.h"
#include "sony2fuji/raw_processor.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "codecs/raw/white_balance.h"
#include "raw_quality_scenes.h"
#include <libraw/libraw.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <random>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using rawlab::test::checkPass;

namespace {

void writeSyntheticCfaDng(
    const std::filesystem::path& path,
    int width,
    int height,
    const std::vector<uint8_t>& cfaPlaneColor,
    const std::array<uint8_t, 4>& cfaPattern,
    const std::vector<int32_t>* colorMatrix1,
    const std::vector<double>* asShotNeutral,
    const std::array<double, 4>& channelLevels,
    const std::string& modelName
) {
    struct TiffEntry {
        uint16_t tag;
        uint16_t type;
        uint32_t count;
        std::vector<uint8_t> payload;
    };
    auto putU16 = [](std::vector<uint8_t>& dst, size_t off, uint16_t v) {
        dst[off] = static_cast<uint8_t>(v & 0xffu);
        dst[off + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    };
    auto putU32 = [](std::vector<uint8_t>& dst, size_t off, uint32_t v) {
        dst[off] = static_cast<uint8_t>(v & 0xffu);
        dst[off + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
        dst[off + 2] = static_cast<uint8_t>((v >> 16) & 0xffu);
        dst[off + 3] = static_cast<uint8_t>((v >> 24) & 0xffu);
    };
    auto entryU16 = [&](uint16_t tag, std::initializer_list<uint16_t> vals) {
        TiffEntry e{tag, 3, static_cast<uint32_t>(vals.size()), std::vector<uint8_t>(vals.size() * 2)};
        size_t i = 0;
        for (uint16_t v : vals) { putU16(e.payload, i, v); i += 2; }
        return e;
    };
    auto entryU32 = [&](uint16_t tag, std::initializer_list<uint32_t> vals) {
        TiffEntry e{tag, 4, static_cast<uint32_t>(vals.size()), std::vector<uint8_t>(vals.size() * 4)};
        size_t i = 0;
        for (uint32_t v : vals) { putU32(e.payload, i, v); i += 4; }
        return e;
    };
    auto entryBytes = [](uint16_t tag, const std::vector<uint8_t>& vals) {
        return TiffEntry{tag, 1, static_cast<uint32_t>(vals.size()), vals};
    };
    auto entryAscii = [](uint16_t tag, const std::string& text) {
        std::vector<uint8_t> bytes(text.begin(), text.end());
        bytes.push_back(0);
        return TiffEntry{tag, 2, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
    };
    auto entryRationals = [&](uint16_t tag, uint16_t type, const std::vector<std::pair<int32_t, int32_t>>& pairs) {
        TiffEntry e{tag, type, static_cast<uint32_t>(pairs.size()), std::vector<uint8_t>(pairs.size() * 8)};
        for (size_t i = 0; i < pairs.size(); ++i) {
            putU32(e.payload, i * 8, static_cast<uint32_t>(pairs[i].first));
            putU32(e.payload, i * 8 + 4, static_cast<uint32_t>(pairs[i].second));
        }
        return e;
    };

    constexpr uint16_t kBlack = 64;
    constexpr uint16_t kWhite = 4095;
    std::vector<uint8_t> rawBytes(static_cast<size_t>(width) * static_cast<size_t>(height) * 2u, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint8_t colorCode = cfaPattern[size_t((y & 1) * 2 + (x & 1))];
            size_t plane = 0;
            for (size_t c = 0; c < cfaPlaneColor.size(); ++c) {
                if (cfaPlaneColor[c] == colorCode) { plane = c; break; }
            }
            const double level = std::clamp(channelLevels[plane], 0.0, 1.0);
            const uint16_t sample = static_cast<uint16_t>(
                std::lround(double(kBlack) + level * double(kWhite - kBlack)));
            putU16(rawBytes, (size_t(y) * size_t(width) + size_t(x)) * 2u, sample);
        }
    }

    std::vector<TiffEntry> ifd = {
        entryU32(254, {0}),
        entryU32(256, {static_cast<uint32_t>(width)}),
        entryU32(257, {static_cast<uint32_t>(height)}),
        entryU16(258, {16}),
        entryU16(259, {1}),
        entryU16(262, {32803}),
        entryAscii(271, "RawLab"),
        entryAscii(272, modelName),
        entryU32(273, {0}),
        entryU16(274, {1}),
        entryU16(277, {1}),
        entryU32(278, {static_cast<uint32_t>(height)}),
        entryU32(279, {static_cast<uint32_t>(rawBytes.size())}),
        entryU16(284, {1}),
        entryU16(33421, {2, 2}),
        entryBytes(33422, {cfaPattern[0], cfaPattern[1], cfaPattern[2], cfaPattern[3]}),
        entryBytes(50706, {1, 4, 0, 0}),
        entryBytes(50707, {1, 3, 0, 0}),
        entryAscii(50708, "RawLab " + modelName),
        entryBytes(50710, cfaPlaneColor),
        entryU16(50711, {1}),
        entryU16(50713, {1, 1}),
        entryRationals(50714, 5, {{kBlack, 1}}),
        entryU32(50717, {kWhite}),
    };
    if (colorMatrix1) {
        std::vector<std::pair<int32_t, int32_t>> cmPairs;
        cmPairs.reserve(colorMatrix1->size());
        for (int32_t v : *colorMatrix1) cmPairs.push_back({v, 10000});
        ifd.push_back(entryRationals(50721, 10, cmPairs));
    }
    if (asShotNeutral) {
        std::vector<std::pair<int32_t, int32_t>> asnPairs;
        for (double v : *asShotNeutral) {
            asnPairs.push_back({static_cast<int32_t>(std::lround(v * 10000.0)), 10000});
        }
        ifd.push_back(entryRationals(50728, 5, asnPairs));
    }
    if (colorMatrix1) ifd.push_back(entryU16(50778, {21}));

    size_t ifdSize = 2 + ifd.size() * 12 + 4;
    for (const auto& e : ifd) {
        if (e.payload.size() > 4) ifdSize += (e.payload.size() + 1) & ~size_t(1);
    }
    const uint32_t ifdOffset = 8;
    const uint32_t rawOffset = static_cast<uint32_t>((ifdOffset + ifdSize + 3) & ~size_t(3));
    for (auto& e : ifd) {
        if (e.tag == 273) putU32(e.payload, 0, rawOffset);
    }
    std::vector<uint8_t> file(rawOffset + rawBytes.size(), 0);
    file[0] = 'I';
    file[1] = 'I';
    putU16(file, 2, 42);
    putU32(file, 4, ifdOffset);
    putU16(file, ifdOffset, static_cast<uint16_t>(ifd.size()));
    uint32_t entryOffset = ifdOffset + 2;
    uint32_t dataOffset = entryOffset + static_cast<uint32_t>(ifd.size()) * 12 + 4;
    for (const auto& e : ifd) {
        putU16(file, entryOffset, e.tag);
        putU16(file, entryOffset + 2, e.type);
        putU32(file, entryOffset + 4, e.count);
        if (e.payload.size() <= 4) {
            std::copy(e.payload.begin(), e.payload.end(), file.begin() + entryOffset + 8);
        } else {
            putU32(file, entryOffset + 8, dataOffset);
            std::copy(e.payload.begin(), e.payload.end(), file.begin() + dataOffset);
            dataOffset += static_cast<uint32_t>((e.payload.size() + 1) & ~size_t(1));
        }
        entryOffset += 12;
    }
    std::copy(rawBytes.begin(), rawBytes.end(), file.begin() + rawOffset);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    checkPass(static_cast<bool>(out), "Write synthetic CFA DNG");
}

void runFourColorCfaWhiteBalanceTests() {
    std::filesystem::path tempDir;
    {
        std::random_device rd;
        const auto base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const uint64_t nonce = (uint64_t(rd()) << 32) ^ uint64_t(rd());
            const auto candidate = base /
                ("rawtools-cmyg-wb-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                 "-" + std::to_string(nonce));
            std::error_code ec;
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                tempDir = candidate;
                break;
            }
        }
    }
    checkPass(!tempDir.empty(), "Create unique temp directory for 4-color CFA WB tests");
    struct TempCleanup {
        std::filesystem::path dir;
        ~TempCleanup() { if (!dir.empty()) { std::error_code ec; std::filesystem::remove_all(dir, ec); } }
    } cleanup{tempDir};

    constexpr int W = 64, H = 48;
    const std::vector<uint8_t> cmygPlaneVec = {4, 1, 3, 5};
    const std::array<uint8_t, 4> cmygPattern = {4, 1, 3, 5};
    const std::vector<int32_t> cmygMatrix = {
        16480, -8706,  2793,
        -9693, 18760,   416,
        -4568,  8360,  5494,
        11356,  1694, -2285
    };
    const std::vector<double> cmygNeutral = {0.5, 1.0, 0.75, 0.6};
    const std::array<double, 4> cmygRawLevels = {
        0.35 * cmygNeutral[0], 0.35 * cmygNeutral[1], 0.35 * cmygNeutral[2], 0.35 * cmygNeutral[3]
    };
    const auto cmygPath = tempDir / "synthetic-cmyg.dng";
    writeSyntheticCfaDng(cmygPath, W, H, cmygPlaneVec, cmygPattern, &cmygMatrix, &cmygNeutral, cmygRawLevels, "FourColorCmyg");
    const std::string cmygPathStr = cmygPath.u8string();

    {
        auto probe = std::make_unique<LibRaw>();
        checkPass(probe->open_file(cmygPathStr.c_str()) == LIBRAW_SUCCESS, "LibRaw opens synthetic CMYG DNG");
        checkPass(probe->imgdata.idata.colors == 4, "Synthetic CMYG DNG has idata.colors == 4");
    }

    auto imageMatchesExact = [](const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
        if (a.width != b.width || a.height != b.height || a.pixels.size() != b.pixels.size()) return false;
        for (size_t i = 0; i < a.pixels.size(); ++i) {
            if (a.pixels[i].r != b.pixels[i].r || a.pixels[i].g != b.pixels[i].g || a.pixels[i].b != b.pixels[i].b) {
                return false;
            }
        }
        return true;
    };
    auto checkNeutralGrayCenter = [](const sony2fuji::ImageData& img, const char* label) {
        bool finite = !img.pixels.empty();
        double sumR = 0.0, sumG = 0.0, sumB = 0.0;
        int count = 0;
        for (int y = 0; y < img.height; ++y) {
            for (int x = 0; x < img.width; ++x) {
                const auto& p = img.at(x, y);
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) finite = false;
                if (x >= 8 && x < img.width - 8 && y >= 8 && y < img.height - 8) {
                    sumR += p.r; sumG += p.g; sumB += p.b;
                    ++count;
                }
            }
        }
        const double r = count > 0 ? sumR / count : 0.0;
        const double g = count > 0 ? sumG / count : 0.0;
        const double b = count > 0 ? sumB / count : 0.0;
        checkPass(finite && count > 0 && r > 0.1 && g > 0.1 && b > 0.1 &&
                      std::abs(r - g) < 0.01 && std::abs(g - b) < 0.01,
                  label);
    };

    {
        sony2fuji::RAWProcessor raw;
        checkPass(raw.loadFile(cmygPathStr) == sony2fuji::ErrorCode::Success, "RAWProcessor loads synthetic CMYG DNG");
        checkPass(raw.getCfaKind() == sony2fuji::RawCfaKind::FourColor, "Synthetic CMYG DNG reports RawCfaKind::FourColor");
        float t = 0.0f, ti = 0.0f;
        checkPass(!raw.getAsShotWhiteBalance(t, ti), "4-color CFA has no 3-channel as-shot Kelvin calibration");

        sony2fuji::RAWProcessOptions camOpts;
        camOpts.applyBaselineExposure = false;
        sony2fuji::ImageData camImg;
        checkPass(raw.process(camOpts, camImg) == sony2fuji::ErrorCode::Success &&
                      camImg.width == W && camImg.height == H,
                  "4-color CMYG renders under Camera WB");
        checkNeutralGrayCenter(camImg, "4-color CMYG Camera WB renders balanced neutral gray");

        sony2fuji::RAWProcessOptions tempOpts = camOpts;
        tempOpts.useCameraWhiteBalance = false;
        tempOpts.useTemperatureWhiteBalance = true;
        tempOpts.temperature = 5200.0f;
        tempOpts.tint = 10.0f;
        sony2fuji::ImageData tempImg;
        checkPass(raw.process(tempOpts, tempImg) == sony2fuji::ErrorCode::Success &&
                      tempImg.width == W && tempImg.height == H,
                  "4-color CMYG succeeds under Temperature WB instead of returning InvalidFormat");
        checkNeutralGrayCenter(tempImg, "4-color CMYG Temperature WB preserves valid balanced color (not flat 1,1,1,1 cast)");
        checkPass(imageMatchesExact(tempImg, camImg), "4-color CMYG Temperature WB matches Camera WB bit-for-bit");

        sony2fuji::RAWProcessOptions halfCamOpts = camOpts;
        halfCamOpts.halfSize = true;
        sony2fuji::RAWProcessOptions halfTempOpts = tempOpts;
        halfTempOpts.halfSize = true;
        sony2fuji::ImageData halfCamImg, halfTempImg;
        checkPass(raw.process(halfCamOpts, halfCamImg) == sony2fuji::ErrorCode::Success &&
                      raw.process(halfTempOpts, halfTempImg) == sony2fuji::ErrorCode::Success &&
                      imageMatchesExact(halfTempImg, halfCamImg),
                  "4-color CMYG half-size Temperature WB matches half-size Camera WB");

        sony2fuji::RAWProcessOptions v4TempOpts = tempOpts;
        v4TempOpts.processingVersion = 4;
        v4TempOpts.bayerDemosaic = sony2fuji::BayerDemosaicMethod::DualAAHDVNG;
        v4TempOpts.captureSharpening = true;
        sony2fuji::ImageData v4TempImg;
        checkPass(raw.process(v4TempOpts, v4TempImg) == sony2fuji::ErrorCode::Success &&
                      imageMatchesExact(v4TempImg, camImg),
                  "4-color CMYG v4 DualAAHDVNG + captureSharpening Temperature WB matches Camera WB");

        sony2fuji::RAWProcessOptions daylightOpts = camOpts;
        daylightOpts.useCameraWhiteBalance = false;
        sony2fuji::ImageData daylightImg;
        checkPass(raw.process(daylightOpts, daylightImg) == sony2fuji::ErrorCode::Success &&
                      daylightImg.width == W && daylightImg.height == H,
                  "4-color CMYG daylight WB succeeds");

        sony2fuji::RAWProcessOptions badTempOpts = tempOpts;
        badTempOpts.temperature = 1000.0f;
        sony2fuji::ImageData unusedImg;
        checkPass(raw.process(badTempOpts, unusedImg) == sony2fuji::ErrorCode::InvalidFormat,
                  "4-color CMYG rejects out-of-range Kelvin under Temperature WB");
        badTempOpts.temperature = 5200.0f;
        badTempOpts.tint = 200.0f;
        checkPass(raw.process(badTempOpts, unusedImg) == sony2fuji::ErrorCode::InvalidFormat,
                  "4-color CMYG rejects out-of-range tint under Temperature WB");
        badTempOpts.temperature = std::numeric_limits<float>::quiet_NaN();
        badTempOpts.tint = 0.0f;
        checkPass(raw.process(badTempOpts, unusedImg) == sony2fuji::ErrorCode::InvalidFormat,
                  "4-color CMYG rejects NaN Kelvin under Temperature WB");

        sony2fuji::RAWProcessOptions customOpts = camOpts;
        customOpts.useCameraWhiteBalance = false;
        customOpts.useCustomWhiteBalance = true;
        customOpts.customWhiteBalance[0] = 1.6f;
        customOpts.customWhiteBalance[1] = 1.0f;
        customOpts.customWhiteBalance[2] = 0.8f;
        customOpts.customWhiteBalance[3] = 1.1f;
        sony2fuji::ImageData customImg;
        checkPass(raw.process(customOpts, customImg) == sony2fuji::ErrorCode::Success &&
                      !imageMatchesExact(customImg, camImg),
                  "4-color CMYG Custom WB applies custom 4-channel multipliers");

        sony2fuji::ImageData tempAfterCustomImg;
        tempOpts.temperature = 8200.0f;
        tempOpts.tint = -20.0f;
        checkPass(raw.process(tempOpts, tempAfterCustomImg) == sony2fuji::ErrorCode::Success &&
                      imageMatchesExact(tempAfterCustomImg, camImg),
                  "4-color CMYG Temperature WB after Custom WB restores Camera WB");

        sony2fuji::RAWProcessOptions autoOpts = camOpts;
        autoOpts.useCameraWhiteBalance = false;
        autoOpts.useAutoWhiteBalance = true;
        sony2fuji::ImageData autoImg;
        checkPass(raw.process(autoOpts, autoImg) == sony2fuji::ErrorCode::Success &&
                      autoImg.width == W && autoImg.height == H,
                  "4-color CMYG succeeds under Auto WB");

        sony2fuji::ImageData tempAfterAutoImg, camAfterRoundTrip;
        checkPass(raw.process(tempOpts, tempAfterAutoImg) == sony2fuji::ErrorCode::Success &&
                      raw.process(camOpts, camAfterRoundTrip) == sony2fuji::ErrorCode::Success &&
                      imageMatchesExact(tempAfterAutoImg, camImg) &&
                      imageMatchesExact(camAfterRoundTrip, camImg),
                  "4-color CMYG Temperature/Camera round-trip after Auto WB matches original Camera WB");
    }

    {
        const std::vector<uint8_t> rgbePlaneVec = {0, 1, 2, 3};
        const std::array<uint8_t, 4> rgbePattern = {0, 1, 2, 3};
        const std::vector<int32_t> rgbeMatrix = {
             7924, -1910,  -777,
            -8226, 15459,  2998,
            -1517,  2199,  6818,
            -7242, 11401,  3481
        };
        const std::vector<double> rgbeNeutral = {0.55, 1.0, 0.65, 0.85};
        const std::array<double, 4> rgbeLevels = {
            0.35 * rgbeNeutral[0], 0.35 * rgbeNeutral[1], 0.35 * rgbeNeutral[2], 0.35 * rgbeNeutral[3]
        };
        const auto rgbePath = tempDir / "synthetic-rgbe.dng";
        writeSyntheticCfaDng(rgbePath, W, H, rgbePlaneVec, rgbePattern, &rgbeMatrix, &rgbeNeutral, rgbeLevels, "FourColorRgbe");
        sony2fuji::RAWProcessor rgbeRaw;
        checkPass(rgbeRaw.loadFile(rgbePath.u8string()) == sony2fuji::ErrorCode::Success &&
                      rgbeRaw.getCfaKind() == sony2fuji::RawCfaKind::FourColor,
                  "RAWProcessor loads synthetic RGBE 4-color DNG");
        sony2fuji::RAWProcessOptions opts;
        opts.applyBaselineExposure = false;
        sony2fuji::ImageData rgbeCam, rgbeTemp;
        checkPass(rgbeRaw.process(opts, rgbeCam) == sony2fuji::ErrorCode::Success, "RGBE 4-color Camera WB succeeds");
        opts.useCameraWhiteBalance = false;
        opts.useTemperatureWhiteBalance = true;
        opts.temperature = 4500.0f;
        opts.tint = -12.0f;
        checkPass(rgbeRaw.process(opts, rgbeTemp) == sony2fuji::ErrorCode::Success &&
                      imageMatchesExact(rgbeTemp, rgbeCam),
                  "RGBE 4-color Temperature WB succeeds and matches Camera WB");
        checkNeutralGrayCenter(rgbeTemp, "RGBE 4-color Temperature WB renders balanced neutral gray");

        const auto noAsnPath = tempDir / "synthetic-cmyg-no-asn.dng";
        writeSyntheticCfaDng(noAsnPath, W, H, cmygPlaneVec, cmygPattern, &cmygMatrix, nullptr, cmygRawLevels, "FourColorCmygNoAsn");
        sony2fuji::RAWProcessor noAsnRaw;
        checkPass(noAsnRaw.loadFile(noAsnPath.u8string()) == sony2fuji::ErrorCode::Success &&
                      noAsnRaw.getCfaKind() == sony2fuji::RawCfaKind::FourColor,
                  "RAWProcessor loads synthetic CMYG DNG without AsShotNeutral");
        sony2fuji::RAWProcessOptions noAsnOpts;
        noAsnOpts.applyBaselineExposure = false;
        sony2fuji::ImageData noAsnCam, noAsnTemp;
        checkPass(noAsnRaw.process(noAsnOpts, noAsnCam) == sony2fuji::ErrorCode::Success,
                  "4-color CMYG without AsShotNeutral succeeds under Camera WB");
        noAsnOpts.useCameraWhiteBalance = false;
        noAsnOpts.useTemperatureWhiteBalance = true;
        noAsnOpts.temperature = 6000.0f;
        noAsnOpts.tint = 0.0f;
        checkPass(noAsnRaw.process(noAsnOpts, noAsnTemp) == sony2fuji::ErrorCode::Success &&
                      imageMatchesExact(noAsnTemp, noAsnCam),
                  "4-color CMYG without AsShotNeutral succeeds under Temperature WB");
    }

    {
        sony2fuji_session* session = nullptr;
        checkPass(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr,
                  "Create session for 4-color CMYG C ABI tests");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        checkPass(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK &&
                      sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_SCENE) == SONY2FUJI_STATUS_OK,
                  "Configure session for 4-color CMYG C ABI tests");
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        req.input_path = cmygPathStr.c_str();
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.temperature = 6500.0f;
        req.tint = 0.0f;
        req.wb_mul[0] = 1.6f; req.wb_mul[1] = 1.0f; req.wb_mul[2] = 0.8f; req.wb_mul[3] = 1.1f;
        req.brightness = req.contrast = req.saturation = 1.0f;
        req.intent = SONY2FUJI_INTENT_FINAL;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGB8;

        auto renderRgb = [&](const sony2fuji_request& r, const char* label) {
            sony2fuji_buffer buf{};
            const auto st = sony2fuji_process(session, &r, &buf);
            checkPass(st == SONY2FUJI_STATUS_OK && buf.data != nullptr && buf.width == W && buf.height == H, label);
            std::vector<uint8_t> out;
            if (st == SONY2FUJI_STATUS_OK && buf.data) {
                const auto* p = static_cast<const uint8_t*>(buf.data);
                out.assign(p, p + buf.size_bytes);
            }
            sony2fuji_release_buffer(&buf);
            return out;
        };

        const auto camBuf = renderRgb(req, "C ABI 4-color CMYG Camera WB renders");
        float rawTemp = 0.0f, rawTint = 0.0f;
        checkPass(sony2fuji_session_get_raw_white_balance(session, &rawTemp, &rawTint) == SONY2FUJI_STATUS_UNSUPPORTED,
                  "C ABI 4-color CMYG reports UNSUPPORTED for calibrated raw WB");

        auto tempReq = req;
        tempReq.wb_mode = SONY2FUJI_WB_TEMPERATURE;
        tempReq.temperature = 5200.0f;
        tempReq.tint = 15.0f;
        const auto tempBuf = renderRgb(tempReq, "C ABI 4-color CMYG Temperature WB renders in Scene mode");
        checkPass(tempBuf == camBuf, "C ABI 4-color CMYG Temperature WB matches Camera WB byte-for-byte");

        checkPass(sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK,
                  "Switch 4-color CMYG session to Preview exposure mode");
        (void)renderRgb(tempReq, "C ABI 4-color CMYG Temperature WB renders in Preview exposure mode");
        checkPass(sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_SCENE) == SONY2FUJI_STATUS_OK,
                  "Restore 4-color CMYG session to Scene exposure mode");

        auto autoReq = req;
        autoReq.wb_mode = SONY2FUJI_WB_AUTO;
        (void)renderRgb(autoReq, "C ABI 4-color CMYG Auto WB renders");

        auto customReq = req;
        customReq.wb_mode = SONY2FUJI_WB_CUSTOM;
        const auto customBuf = renderRgb(customReq, "C ABI 4-color CMYG Custom WB renders");
        checkPass(customBuf != camBuf, "C ABI 4-color CMYG Custom WB changes rendered pixels");

        auto relNeutralReq = req;
        relNeutralReq.wb_mode = SONY2FUJI_WB_CAMERA;
        relNeutralReq.temperature = 6500.0f;
        relNeutralReq.tint = 0.0f;
        const auto relNeutralBuf = renderRgb(relNeutralReq, "C ABI 4-color CMYG Camera WB neutral renders");
        auto relWarmReq = relNeutralReq;
        relWarmReq.temperature = 8500.0f;
        const auto relWarmBuf = renderRgb(relWarmReq, "C ABI 4-color CMYG Camera WB + relative Kelvin shift renders");
        checkPass(relWarmBuf != relNeutralBuf, "C ABI 4-color CMYG Camera WB + relative Kelvin adjusts linear RGB warmth");

        const sony2fuji_wb_probe_query probeQ{SONY2FUJI_WB_PROBE_VERSION, sizeof(probeQ), 0.5f, 0.5f, 3, 0};
        sony2fuji_wb_probe_result probeRes{};
        probeRes.version = SONY2FUJI_WB_PROBE_VERSION;
        probeRes.struct_size = sizeof(probeRes);
        checkPass(sony2fuji_session_sample_wb_probe(session, &req, &probeQ, &probeRes) == SONY2FUJI_STATUS_OK &&
                      probeRes.availability == SONY2FUJI_WB_PROBE_UNAVAILABLE,
                  "C ABI 4-color CMYG WB probe reports UNAVAILABLE");

        sony2fuji_recipe_wb_request rwb{};
        rwb.version = SONY2FUJI_RECIPE_WB_REQUEST_VERSION;
        rwb.struct_size = sizeof(rwb);
        rwb.input_path = cmygPathStr.c_str();
        rwb.processing_version = SONY2FUJI_PROCESSING_BASIC_V3;
        rwb.x3f_mode = SONY2FUJI_X3F_LEGACY;
        rwb.exposure_mode = SONY2FUJI_EXPOSURE_SCENE;
        rwb.recipe_active = 1;
        rwb.recipe_strength = 1.0f;
        rwb.custom_wb = 0;
        rwb.temperature = 6500.0f;
        rwb.tint = 15.0f;
        sony2fuji_recipe_wb_result rwbRes{};
        checkPass(sony2fuji_session_resolve_recipe_wb(session, &rwb, &rwbRes) == SONY2FUJI_STATUS_UNSUPPORTED,
                  "resolve_recipe_wb returns UNSUPPORTED for uncalibrated 4-color CMYG with recipe tint");
        rwb.recipe_active = 0;
        checkPass(sony2fuji_session_resolve_recipe_wb(session, &rwb, &rwbRes) == SONY2FUJI_STATUS_OK &&
                      rwbRes.wb_mode == SONY2FUJI_WB_CAMERA,
                  "resolve_recipe_wb returns OK/Camera for 4-color CMYG when recipe is inactive");

        sony2fuji_session_destroy(session);
    }

    {
        const auto uncal3Path = tempDir / "synthetic-uncal-3color.dng";
        writeSyntheticCfaDng(uncal3Path, W, H, {0, 1, 2}, {0, 1, 1, 2}, nullptr, nullptr,
            {0.35, 0.35, 0.35, 0.35}, "Uncalibrated3Color");
        sony2fuji::RAWProcessor uncal3;
        checkPass(uncal3.loadFile(uncal3Path.u8string()) == sony2fuji::ErrorCode::Success &&
                      uncal3.getCfaKind() == sony2fuji::RawCfaKind::Bayer,
                  "RAWProcessor loads uncalibrated 3-color Bayer DNG");
        sony2fuji::RAWProcessOptions tempOpts;
        tempOpts.applyBaselineExposure = false;
        tempOpts.useCameraWhiteBalance = false;
        tempOpts.useTemperatureWhiteBalance = true;
        tempOpts.temperature = 5200.0f;
        tempOpts.tint = 0.0f;
        sony2fuji::ImageData unusedImg;
        checkPass(uncal3.process(tempOpts, unusedImg) == sony2fuji::ErrorCode::InvalidFormat,
                  "Uncalibrated 3-color Bayer DNG still rejects Temperature WB with InvalidFormat");
    }
}

void runSingleMatrixLowKelvinOverflowTests() {
    constexpr double kK10dMatrix[3][3] = {
        { 0.9679, -0.2965, -0.0811},
        {-0.8622,  1.6514,  0.2182},
        {-0.0975,  0.0883,  0.9793}
    };
    constexpr float kK10dCamMul[4] = {8768.0f, 8192.0f, 24224.0f, 8192.0f};

    auto k10dRaw = std::make_unique<libraw_data_t>();
    k10dRaw->idata.colors = 3;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) k10dRaw->color.cam_xyz[r][c] = static_cast<float>(kK10dMatrix[r][c]);
    }
    for (int c = 0; c < 4; ++c) k10dRaw->color.cam_mul[c] = kK10dCamMul[c];

    sony2fuji::CameraWhiteBalance k10dWb(*k10dRaw);
    checkPass(k10dWb.available(), "Single-matrix Pentax K10D calibration is available");
    const auto asShot = k10dWb.asShot();
    checkPass(std::abs(asShot.temperature - 2827.0) < 15.0 && std::abs(asShot.tint - 13.4) < 1.0,
              "Single-matrix Pentax K10D as-shot solves near 2827K / +13.4");
    {
        float asShotGains[4]{};
        checkPass(k10dWb.multipliers(asShot.temperature, asShot.tint, asShotGains),
                  "Pentax K10D computes multipliers at as-shot Kelvin/tint");
        const float expectedR = kK10dCamMul[0] / kK10dCamMul[1];
        const float expectedB = kK10dCamMul[2] / kK10dCamMul[1];
        checkPass(std::abs(asShotGains[0] - expectedR) / expectedR < 0.005f &&
                      std::abs(asShotGains[1] - 1.0f) < 1e-6f &&
                      std::abs(asShotGains[2] - expectedB) / expectedB < 0.005f,
                  "Pentax K10D as-shot multipliers match cam_mul within 0.5 percent");
    }

    const std::array<double, 10> gridTemps = {
        2000.0, 2200.0, 2400.0, 2827.0, 3500.0, 5000.0, 6500.0, 10000.0, 25000.0, 50000.0
    };
    const std::array<double, 12> gridTints = {
        -150.0, -100.0, -50.0, -20.0, 0.0, 13.0, 25.0, 35.0, 50.0, 79.0, 100.0, 150.0
    };
    bool allFiniteAndBounded = true;
    float maxObservedGain = 0.0f;
    for (double temp : gridTemps) {
        for (double tint : gridTints) {
            float g[4]{};
            if (!k10dWb.multipliers(temp, tint, g)) {
                allFiniteAndBounded = false;
                continue;
            }
            for (int c = 0; c < 4; ++c) {
                if (!std::isfinite(g[c]) || g[c] <= 0.0f) allFiniteAndBounded = false;
            }
            if (std::abs(g[1] - 1.0f) > 1e-6f || std::abs(g[3] - 1.0f) > 1e-6f) allFiniteAndBounded = false;
            for (int c : {0, 2}) {
                maxObservedGain = std::max(maxObservedGain, std::max(g[c], 1.0f / g[c]));
                if (!(g[c] > 1.0f / 12.0f && g[c] < 12.0f)) allFiniteAndBounded = false;
            }
        }
    }
    checkPass(allFiniteAndBounded,
              ("Pentax K10D boundary grid multipliers stay finite and bounded within (1/12, 12); max=" +
               std::to_string(maxObservedGain)).c_str());

    for (double temp : {2000.0, 2400.0, 2827.0}) {
        bool strictlyIncreasing = true;
        float maxRelStep = 0.0f;
        float prevR = 0.0f, prevB = 0.0f;
        for (int ti = -150; ti <= 150; ++ti) {
            float g[4]{};
            if (!k10dWb.multipliers(temp, static_cast<double>(ti), g)) {
                strictlyIncreasing = false;
                break;
            }
            if (ti > -150) {
                if (!(g[0] > prevR && g[2] > prevB)) strictlyIncreasing = false;
                maxRelStep = std::max(maxRelStep, std::abs(g[0] - prevR) / prevR);
                maxRelStep = std::max(maxRelStep, std::abs(g[2] - prevB) / prevB);
            }
            prevR = g[0];
            prevB = g[2];
        }
        checkPass(strictlyIncreasing && maxRelStep < 0.08f,
                  ("Pentax K10D tint sweep at " + std::to_string(int(temp)) +
                   "K is strictly monotonic and smooth; maxRelStep=" + std::to_string(maxRelStep)).c_str());
    }

    for (double tint : {0.0, 13.0, 35.0, 79.0, 150.0}) {
        bool kelvinMonotonic = true;
        float prevR = std::numeric_limits<float>::infinity();
        float prevB = 0.0f;
        for (double temp : {5000.0, 3500.0, 2827.0, 2400.0, 2200.0, 2000.0}) {
            float g[4]{};
            if (!k10dWb.multipliers(temp, tint, g) || !(g[0] < prevR && g[2] > prevB)) {
                kelvinMonotonic = false;
            }
            prevR = g[0];
            prevB = g[2];
        }
        checkPass(kelvinMonotonic,
                  ("Pentax K10D Kelvin cooling sweep at tint " + std::to_string(int(tint)) +
                   " strictly decreases R gain and increases B gain").c_str());
    }

    for (const auto& pt : std::array<sony2fuji::TemperatureTint, 4>{{{2827.0, 13.0}, {2400.0, 13.0}, {5200.0, 12.0}, {6500.0, 0.0}}}) {
        float g[4]{};
        sony2fuji::TemperatureTint solved{};
        const bool ok = k10dWb.multipliers(pt.temperature, pt.tint, g) &&
            k10dWb.solveTemperatureTint({1.0 / g[0], 1.0, 1.0 / g[2]}, solved);
        checkPass(ok && std::abs(solved.temperature - pt.temperature) < 15.0 && std::abs(solved.tint - pt.tint) < 0.5,
                  "Pentax K10D normal interior WB round-trips through solveTemperatureTint");
    }
    for (double tint : {35.0, 79.0, 150.0}) {
        float g[4]{};
        sony2fuji::TemperatureTint solved{};
        const bool ok = k10dWb.multipliers(2000.0, tint, g) &&
            k10dWb.solveTemperatureTint({1.0 / g[0], 1.0, 1.0 / g[2]}, solved);
        checkPass(ok && std::isfinite(solved.temperature) && std::isfinite(solved.tint) && solved.temperature > 0.0,
                  "Pentax K10D regularized 2000K high-tint neutral still solves cleanly");
    }

    std::filesystem::path tempDir;
    {
        std::random_device rd;
        const auto base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const uint64_t nonce = (uint64_t(rd()) << 32) ^ uint64_t(rd());
            const auto candidate = base /
                ("rawtools-k10d-wb-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                 "-" + std::to_string(nonce));
            std::error_code ec;
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                tempDir = candidate;
                break;
            }
        }
    }
    checkPass(!tempDir.empty(), "Create unique temp directory for single-matrix K10D DNG WB tests");
    struct TempCleanup {
        std::filesystem::path dir;
        ~TempCleanup() { if (!dir.empty()) { std::error_code ec; std::filesystem::remove_all(dir, ec); } }
    } cleanup{tempDir};

    constexpr int W = 64, H = 48;
    const std::vector<uint8_t> rggbPlanes = {0, 1, 2};
    const std::array<uint8_t, 4> rggbPattern = {0, 1, 1, 2};
    const std::vector<int32_t> k10dCm1 = {
         9679, -2965,  -811,
        -8622, 16514,  2182,
         -975,   883,  9793
    };
    const std::vector<double> k10dAsn = {8192.0 / 8768.0, 1.0, 8192.0 / 24224.0};
    const std::array<double, 4> midtoneLevels = {
        0.15 * k10dAsn[0], 0.15 * k10dAsn[1], 0.15 * k10dAsn[2], 0.0
    };
    const auto dngPath = tempDir / "synthetic-k10d.dng";
    writeSyntheticCfaDng(dngPath, W, H, rggbPlanes, rggbPattern, &k10dCm1, &k10dAsn, midtoneLevels, "PentaxK10DLike");
    const std::string dngPathStr = dngPath.u8string();

    struct RenderStats {
        double meanLuma = 0.0;
        double meanR = 0.0;
        double meanG = 0.0;
        double meanB = 0.0;
        double blowoutPct = 100.0;
    };
    auto measureRender = [&](sony2fuji_session* s, const sony2fuji_request& req, const char* label) {
        sony2fuji_buffer buf{};
        const auto st = sony2fuji_process(s, &req, &buf);
        checkPass(st == SONY2FUJI_STATUS_OK && buf.data != nullptr && buf.width > 0 && buf.height > 0, label);
        RenderStats stats{};
        if (st == SONY2FUJI_STATUS_OK && buf.data && buf.width > 0 && buf.height > 0) {
            const auto* bytes = static_cast<const uint8_t*>(buf.data);
            const int bw = static_cast<int>(buf.width);
            const int bh = static_cast<int>(buf.height);
            const int x0 = std::max(1, bw / 4);
            const int x1 = std::max(x0 + 1, bw - x0);
            const int y0 = std::max(1, bh / 4);
            const int y1 = std::max(y0 + 1, bh - y0);
            double sumL = 0.0, sumR = 0.0, sumG = 0.0, sumB = 0.0;
            int blown = 0, count = 0;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const size_t off = size_t(y) * buf.stride_bytes + size_t(x) * 3;
                    const double r = bytes[off] / 255.0;
                    const double g = bytes[off + 1] / 255.0;
                    const double b = bytes[off + 2] / 255.0;
                    sumR += r; sumG += g; sumB += b;
                    sumL += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                    if (std::max({bytes[off], bytes[off + 1], bytes[off + 2]}) >= 250) ++blown;
                    ++count;
                }
            }
            if (count > 0) {
                stats.meanLuma = sumL / count;
                stats.meanR = sumR / count;
                stats.meanG = sumG / count;
                stats.meanB = sumB / count;
                stats.blowoutPct = 100.0 * double(blown) / double(count);
            }
        }
        sony2fuji_release_buffer(&buf);
        return stats;
    };

    const std::array<std::pair<float, float>, 5> sweepPoints = {{
        {2827.0f, 13.0f}, {2400.0f, 35.0f}, {2000.0f, 35.0f}, {2000.0f, 79.0f}, {2000.0f, 150.0f}
    }};

    for (int mode = 0; mode < 3; ++mode) {
        sony2fuji_session* session = nullptr;
        checkPass(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr,
                  "Create session for synthetic K10D overflow test");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        checkPass(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK &&
                      sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_SCENE) == SONY2FUJI_STATUS_OK,
                  "Configure synthetic K10D session");
        if (mode == 1) {
            checkPass(sony2fuji_session_set_interactive_preview(session, 1) == SONY2FUJI_STATUS_OK,
                      "Enable interactive preview WB shortcut for synthetic K10D");
        } else if (mode == 2) {
            const std::string json =
                R"({"schema_version":25,"processing":{"family":"rawlab","version":4,"quality":"standard"},"input":{"path":")" +
                dngPath.generic_u8string() +
                R"(","type":"raw"},"edits":{"exposure":{"mode":"scene","ev":0.0,"brightness":1.0},"white_balance":{"mode":"camera"},"input_profile":{"source":"dng_embedded","dng_profile_index":0}},"output":{"path":"out.png","format":"png","size":{"mode":"native"}}})";
            checkPass(sony2fuji_apply_params(session, json.c_str()) == SONY2FUJI_STATUS_OK,
                      "Apply v4 dng_embedded input profile for synthetic K10D");
        }

        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        req.input_path = dngPathStr.c_str();
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.temperature = 6500.0f;
        req.tint = 0.0f;
        req.brightness = req.contrast = req.saturation = 1.0f;
        req.intent = mode == 1 ? SONY2FUJI_INTENT_PREVIEW : SONY2FUJI_INTENT_FINAL;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGB8;

        (void)measureRender(session, req, "Synthetic K10D Camera WB baseline renders");

        double brAt2827 = 0.0;
        double brAt2000 = 0.0;
        for (const auto& pt : sweepPoints) {
            req.wb_mode = SONY2FUJI_WB_TEMPERATURE;
            req.temperature = pt.first;
            req.tint = pt.second;
            const std::string label = "Synthetic K10D mode " + std::to_string(mode) + " at " +
                std::to_string(int(pt.first)) + "K/" + std::to_string(int(pt.second));
            const auto stats = measureRender(session, req, label.c_str());
            checkPass(stats.meanLuma > 0.15 && stats.meanLuma < 0.75 && stats.blowoutPct == 0.0,
                      (label + " stays controlled (luma=" + std::to_string(stats.meanLuma) +
                       ", blowoutPct=" + std::to_string(stats.blowoutPct) + ")").c_str());
            if (pt.first == 2827.0f && pt.second == 13.0f) brAt2827 = stats.meanB / std::max(1e-6, stats.meanR);
            if (pt.first == 2000.0f && pt.second == 35.0f) brAt2000 = stats.meanB / std::max(1e-6, stats.meanR);
        }
        checkPass(brAt2000 > brAt2827,
                  ("Synthetic K10D mode " + std::to_string(mode) + " renders cooler B/R at 2000K/+35 than 2827K/+13").c_str());
        sony2fuji_session_destroy(session);
    }
}

}
int main(int argc,char** argv) {
    for (double temperature:{2000.,2500.,5000.,6500.,10000.,50000.}) {
        const auto xy=sony2fuji::temperatureWhitePoint(temperature,20);
        const auto result=sony2fuji::whitePointTemperature(xy);
        checkPass(std::abs(result.temperature-temperature)/temperature<0.005 && std::abs(result.tint-20)<0.5,
              "Kelvin/tint and illuminant xy round trip");
    }
    const auto d65=sony2fuji::whitePointTemperature({.3127,.3290});
    checkPass(std::abs(d65.temperature-6504)<30,"D65 has the expected correlated color temperature");
    auto fixture=std::make_unique<libraw_data_t>();
    fixture->idata.colors=3; fixture->idata.dng_version=1;
    const auto white=sony2fuji::temperatureWhitePoint(5000,0);
    const std::array<double,3> xyz={white.x/white.y,1,(1-white.x-white.y)/white.y};
    const double calibrationMatrix[3][3]={{1,.1,0},{0,1,.2},{.3,0,1}};
    const double color1[3]={.9,1.1,.8}, color2[3]={1.05,.95,1.2};
    const double fraction=(1/5000.0-1/6504.0)/(1/2856.0-1/6504.0);
    std::array<double,3> expectedResponse{};
    for (int r=0;r<3;++r) {
        fixture->color.dng_levels.analogbalance[r]=r+2;
        for (int c=0;c<3;++c) {
            for (int profile=0;profile<2;++profile) {
                auto& matrix=fixture->color.dng_color[profile];
                matrix.illuminant=profile==0 ? 17 : 21;
                matrix.calibration[r][c]=calibrationMatrix[r][c];
                matrix.colormatrix[r][c]=r==c ? (profile==0 ? color1[r] : color2[r]) : 0;
            }
            expectedResponse[r]+=(r+2)*calibrationMatrix[r][c]*(fraction*color1[c]+(1-fraction)*color2[c])*xyz[c];
        }
        fixture->color.cam_mul[r]=1/expectedResponse[r];
    }
    sony2fuji::CameraWhiteBalance synthetic(*fixture);
    float gains[4]{};
    checkPass(synthetic.available() && synthetic.multipliers(5000,0,gains),"Synthetic dual-illuminant DNG is calibrated");
    for (int c=0;c<3;++c) checkPass(std::abs(gains[c]-expectedResponse[1]/expectedResponse[c])<1e-5,
        "DNG applies AnalogBalance times CameraCalibration times ColorMatrix with reciprocal-K interpolation");
    checkPass(std::abs(synthetic.asShot().temperature-5000)<10 && std::abs(synthetic.asShot().tint)<.1,
          "DNG inverse calibration recovers as-shot white point");
    const std::array<std::array<double,3>,3> profile={{{1,0,0},{0,1,0},{0,0,1}}};
    auto invalidCamera=std::make_unique<libraw_data_t>();
    invalidCamera->idata.colors=3;
    sony2fuji::CameraWhiteBalance missingMatrix(*invalidCamera);
    checkPass(!missingMatrix.available() && !missingMatrix.multipliers(5000,0,gains),
          "Missing camera calibration cannot supply custom white balance");
    checkPass(missingMatrix.multipliers(5000,0,gains,&profile),
          "A valid profile supplies custom WB without a camera matrix or as-shot calibration");
    for (int c=0;c<3;++c) checkPass(std::abs(gains[c]-xyz[1]/xyz[c])<1e-5,
        "Profile custom WB uses the profile matrix without camera calibration");
    for (int c=0;c<3;++c) invalidCamera->color.cam_xyz[c][c]=1;
    sony2fuji::CameraWhiteBalance missingNeutral(*invalidCamera);
    checkPass(!missingNeutral.available() && missingNeutral.multipliers(5000,0,gains,&profile),
          "Missing as-shot multipliers do not disable a supplied profile's custom WB");
    checkPass(!missingNeutral.multipliers(1000,0,gains,&profile),
          "A supplied profile does not bypass custom WB parameter validation");

    {
        float targetGains[4]{};
        checkPass(synthetic.multipliers(5200.0, 12.0, targetGains), "Compute forward gains at 5200K/+12");
        const std::array<double,3> sampleCamRgb = {1.0 / targetGains[0], 1.0 / targetGains[1], 1.0 / targetGains[2]};
        sony2fuji::TemperatureTint solved{};
        checkPass(synthetic.solveTemperatureTint(sampleCamRgb, solved),
                  "solveTemperatureTint succeeds for calibrated camera");
        checkPass(std::abs(solved.temperature - 5200.0) < 15.0 && std::abs(solved.tint - 12.0) < 0.5,
                  "solveTemperatureTint recovers 5200K / +12 within tolerance");
    }

    {
        sony2fuji_session* rasterSession = nullptr;
        checkPass(sony2fuji_session_create(&rasterSession) == SONY2FUJI_STATUS_OK && rasterSession != nullptr,
                  "Create session for raster WB tests");
        constexpr int W = 8, H = 8;
        std::vector<uint8_t> img(size_t(W) * H * 4, 0);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const size_t idx = (size_t(y) * W + x) * 4;
                if (x >= 5 && y <= 2) {
                    img[idx] = 255; img[idx + 1] = 255; img[idx + 2] = 255; img[idx + 3] = 255;
                } else if (x == 4 && y == 1) {
                    img[idx] = 160; img[idx + 1] = 140; img[idx + 2] = 110; img[idx + 3] = 255;
                } else {
                    img[idx] = 180; img[idx + 1] = 155; img[idx + 2] = 120; img[idx + 3] = 255;
                }
            }
        }
        sony2fuji_request rReq{};
        rReq.version = SONY2FUJI_REQUEST_VERSION; rReq.struct_size = sizeof(rReq);
        rReq.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        rReq.input_pixels = img.data(); rReq.input_width = W; rReq.input_height = H;
        rReq.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        rReq.wb_mode = SONY2FUJI_WB_CAMERA; rReq.temperature = 6500; rReq.tint = 0;
        rReq.brightness = 1; rReq.contrast = 1; rReq.saturation = 1;
        rReq.intent = SONY2FUJI_INTENT_FINAL; rReq.size_mode = SONY2FUJI_SIZE_NATIVE;
        rReq.output_target = SONY2FUJI_TARGET_BUFFER; rReq.output_format = SONY2FUJI_OUTPUT_RGB8;

        auto renderRaster = [&](const sony2fuji_request& req) {
            sony2fuji_buffer buf{};
            checkPass(sony2fuji_process(rasterSession, &req, &buf) == SONY2FUJI_STATUS_OK, "Raster render");
            const auto* p = static_cast<const uint8_t*>(buf.data);
            std::vector<uint8_t> out(p, p + buf.size_bytes);
            sony2fuji_release_buffer(&buf);
            return out;
        };
        const auto noneOut = renderRaster(rReq);
        auto applyRasterRelativeWb = [&](double temp, double tint) {
            const std::string json =
                R"({"schema_version":17,"processing":{"family":"rawlab","version":3,"quality":"standard"},"input":{"path":"memory.png","type":"raster"},"edits":{"exposure":{"mode":"sensor","ev":0.0,"brightness":1.0},"white_balance":{"mode":"relative","relative_temperature":)" +
                std::to_string(temp) + R"(,"relative_tint":)" + std::to_string(tint) +
                R"(}},"output":{"path":"out.png","format":"png","size":{"mode":"native"}}})";
            checkPass(sony2fuji_apply_params(rasterSession, json.c_str()) == SONY2FUJI_STATUS_OK,
                      "Apply raster relative WB via canonical recipe");
        };
        applyRasterRelativeWb(6500.0, 0.0);
        checkPass(renderRaster(rReq) == noneOut, "Raster Relative 6500K/0 tint zero-bypass matches neutral bit-identical");

        sony2fuji_wb_probe_query q{SONY2FUJI_WB_PROBE_VERSION, sizeof(q), 0.25f, 0.5f, 3, 0};
        sony2fuji_wb_probe_result res{};
        res.version = SONY2FUJI_WB_PROBE_VERSION; res.struct_size = sizeof(res);
        checkPass(sony2fuji_session_sample_wb_probe(rasterSession, &rReq, &q, &res) == SONY2FUJI_STATUS_OK, "Probe warm patch");
        checkPass(res.availability == SONY2FUJI_WB_PROBE_AVAILABLE && res.valid_pixel_count == 9 && res.temperature < 6500.f,
                  "Warm cast resolves cooler neutralizing relative Kelvin");

        applyRasterRelativeWb(res.temperature, res.tint);
        const auto neutralized = renderRaster(rReq);
        checkPass(neutralized != noneOut, "Relative WB changes SDR raster output");
        {
            const int px = static_cast<int>(std::lround(0.25 * (W - 1)));
            const int py = static_cast<int>(std::lround(0.5 * (H - 1)));
            const size_t idx = (size_t(py) * W + size_t(px)) * 3;
            const int drg = std::abs(int(neutralized[idx]) - int(neutralized[idx + 1]));
            const int dgb = std::abs(int(neutralized[idx + 1]) - int(neutralized[idx + 2]));
            checkPass(drg <= 2 && dgb <= 2, "Applying raster WB probe neutralizes warm patch");
        }
        float autoEv = 0;
        checkPass(sony2fuji_session_estimate_auto_exposure(rasterSession, &rReq, &autoEv) == SONY2FUJI_STATUS_OK,
                  "estimateAutoExposure accepts Relative WB on raster");

        sony2fuji_wb_probe_query qClip{SONY2FUJI_WB_PROBE_VERSION, sizeof(qClip), 0.85f, 0.1f, 3, 0};
        sony2fuji_wb_probe_result resClip{};
        resClip.version = SONY2FUJI_WB_PROBE_VERSION; resClip.struct_size = sizeof(resClip);
        checkPass(sony2fuji_session_sample_wb_probe(rasterSession, &rReq, &qClip, &resClip) == SONY2FUJI_STATUS_OK &&
                  resClip.availability == SONY2FUJI_WB_PROBE_OVEREXPOSED && resClip.valid_pixel_count == 0,
                  "All-clipped 3x3 patch returns OVEREXPOSED");

        sony2fuji_wb_probe_query qPartial{SONY2FUJI_WB_PROBE_VERSION, sizeof(qPartial), 0.57f, 0.18f, 3, 0};
        sony2fuji_wb_probe_result resPartial{};
        resPartial.version = SONY2FUJI_WB_PROBE_VERSION; resPartial.struct_size = sizeof(resPartial);
        checkPass(sony2fuji_session_sample_wb_probe(rasterSession, &rReq, &qPartial, &resPartial) == SONY2FUJI_STATUS_OK &&
                  resPartial.availability == SONY2FUJI_WB_PROBE_AVAILABLE &&
                  resPartial.valid_pixel_count > 0 && resPartial.rejected_overexposed_count > 0,
                  "Partially clipped 3x3 patch filters out clipped pixels while remaining AVAILABLE");

        sony2fuji_geometry_config geom{};
        geom.version = SONY2FUJI_GEOMETRY_CONFIG_VERSION; geom.struct_size = sizeof(geom);
        geom.crop_width = 1.0f; geom.crop_height = 1.0f; geom.quarter_turns = 1;
        checkPass(sony2fuji_session_set_geometry(rasterSession, &geom) == SONY2FUJI_STATUS_OK, "Set quarter_turns=1 geometry");
        sony2fuji_wb_probe_query qRot{SONY2FUJI_WB_PROBE_VERSION, sizeof(qRot), 0.9f, 0.85f, 1, 0};
        sony2fuji_wb_probe_result resRot{};
        resRot.version = SONY2FUJI_WB_PROBE_VERSION; resRot.struct_size = sizeof(resRot);
        checkPass(sony2fuji_session_sample_wb_probe(rasterSession, &rReq, &qRot, &resRot) == SONY2FUJI_STATUS_OK &&
                  resRot.availability == SONY2FUJI_WB_PROBE_OVEREXPOSED,
                  "WB probe applies post-geometry coordinate transform");
        sony2fuji_session_destroy(rasterSession);
    }

    {
        sony2fuji_session* speckSession = nullptr;
        checkPass(sony2fuji_session_create(&speckSession) == SONY2FUJI_STATUS_OK && speckSession != nullptr,
                  "Create session for preview-footprint WB probe");
        constexpr int W = 192, H = 192;
        std::vector<uint8_t> img(size_t(W) * H * 4, 255);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            const bool speck = std::abs(x - 96) <= 1 && std::abs(y - 96) <= 1;
            uint8_t* px = &img[(size_t(y) * W + x) * 4];
            px[0] = speck ? 220 : 150; px[1] = 150; px[2] = speck ? 80 : 150;
        }
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = img.data(); req.input_width = W; req.input_height = H;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        req.wb_mode = SONY2FUJI_WB_CAMERA; req.temperature = 6500; req.tint = 0;
        req.brightness = req.contrast = req.saturation = 1;
        req.intent = SONY2FUJI_INTENT_PREVIEW; req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGB8;
        const sony2fuji_wb_probe_query q{SONY2FUJI_WB_PROBE_VERSION, sizeof(q), 0.5f, 0.5f, 3, 0};
        auto probe = [&](uint32_t previewLongEdge) {
            req.preview_long_edge = previewLongEdge;
            sony2fuji_wb_probe_result result{};
            result.version = SONY2FUJI_WB_PROBE_VERSION; result.struct_size = sizeof(result);
            checkPass(sony2fuji_session_sample_wb_probe(speckSession, &req, &q, &result) == SONY2FUJI_STATUS_OK &&
                      result.availability == SONY2FUJI_WB_PROBE_AVAILABLE, "Probe speck test image");
            return result;
        };
        const auto native = probe(0);
        checkPass(native.valid_pixel_count == 9 && native.temperature < 5500.f,
                  "Native-size WB probe samples the 3x3 source pixels under the cursor");
        const auto preview = probe(12);
        checkPass(preview.valid_pixel_count > 9 && std::abs(preview.temperature - 6500.f) < 100.f &&
                      std::abs(preview.tint) < 3.f,
                  "Preview WB probe averages the block three preview pixels cover");
        req.intent = SONY2FUJI_INTENT_FINAL;
        const auto finalNative = probe(12);
        checkPass(finalNative.valid_pixel_count == 9 && finalNative.temperature < 5500.f,
                  "FINAL native WB probe ignores a leftover preview edge");
        req.intent = SONY2FUJI_INTENT_PREVIEW;
        const auto tiny = probe(1);
        checkPass(tiny.valid_pixel_count > 0 && tiny.valid_pixel_count <= 128u * 128u,
                  "WB probe bounds its samples when one preview pixel covers the whole image");
        sony2fuji_session_destroy(speckSession);
    }
    {
        sony2fuji_session* tallSession = nullptr;
        checkPass(sony2fuji_session_create(&tallSession) == SONY2FUJI_STATUS_OK && tallSession != nullptr,
                  "Create session for per-axis WB probe image");
        constexpr int W = 35, H = 200;
        std::vector<uint8_t> img(size_t(W) * H * 4, 150);
        for (size_t i = 3; i < img.size(); i += 4) img[i] = 255;
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = img.data(); req.input_width = W; req.input_height = H;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        req.wb_mode = SONY2FUJI_WB_CAMERA; req.temperature = 6500; req.tint = 0;
        req.brightness = req.contrast = req.saturation = 1;
        req.intent = SONY2FUJI_INTENT_PREVIEW; req.size_mode = SONY2FUJI_SIZE_NATIVE; req.preview_long_edge = 20;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGB8;
        const sony2fuji_wb_probe_query q{SONY2FUJI_WB_PROBE_VERSION, sizeof(q), 0.5f, 0.5f, 3, 0};
        sony2fuji_wb_probe_result result{};
        result.version = SONY2FUJI_WB_PROBE_VERSION; result.struct_size = sizeof(result);
        checkPass(sony2fuji_session_sample_wb_probe(tallSession, &req, &q, &result) == SONY2FUJI_STATUS_OK &&
                      result.valid_pixel_count == uint32_t(27 * 31),
                  "WB probe scales its window per axis without edge clamping");
        sony2fuji_session_destroy(tallSession);
    }
    {
        sony2fuji_session* columnSession = nullptr;
        checkPass(sony2fuji_session_create(&columnSession) == SONY2FUJI_STATUS_OK && columnSession != nullptr,
                  "Create session for one-column WB probe image");
        constexpr int W = 1, H = 40;
        std::vector<uint8_t> img(size_t(W) * H * 4, 150);
        for (size_t i = 3; i < img.size(); i += 4) img[i] = 255;
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = img.data(); req.input_width = W; req.input_height = H;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        req.wb_mode = SONY2FUJI_WB_CAMERA; req.temperature = 6500; req.tint = 0;
        req.brightness = req.contrast = req.saturation = 1;
        req.intent = SONY2FUJI_INTENT_PREVIEW; req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGB8;
        const sony2fuji_wb_probe_query q{SONY2FUJI_WB_PROBE_VERSION, sizeof(q), 0.5f, 0.5f, 5, 0};
        sony2fuji_wb_probe_result result{};
        result.version = SONY2FUJI_WB_PROBE_VERSION; result.struct_size = sizeof(result);
        checkPass(sony2fuji_session_sample_wb_probe(columnSession, &req, &q, &result) == SONY2FUJI_STATUS_OK &&
                      result.availability == SONY2FUJI_WB_PROBE_AVAILABLE && result.valid_pixel_count == 5,
                  "5x5 WB probe on a one-pixel-wide image samples only that column");
        sony2fuji_session_destroy(columnSession);
    }
    {
        std::filesystem::path tempDir;
        {
            std::random_device rd;
            const auto base = std::filesystem::temp_directory_path();
            for (int attempt = 0; attempt < 16; ++attempt) {
                const uint64_t nonce = (uint64_t(rd()) << 32) ^ uint64_t(rd());
                const auto candidate = base /
                    ("rawtools-wb-halfsize-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                     "-" + std::to_string(nonce));
                std::error_code ec;
                if (std::filesystem::create_directory(candidate, ec) && !ec) {
                    tempDir = candidate;
                    break;
                }
            }
        }
        checkPass(!tempDir.empty(), "Create unique temp directory for half-size RAW WB probe");
        struct TempCleanup {
            std::filesystem::path dir;
            ~TempCleanup() { if (!dir.empty()) { std::error_code ec; std::filesystem::remove_all(dir, ec); } }
        } cleanup{tempDir};
        const auto dngPath = tempDir / "gray-128x96.dng";
        rawlab::quality::Scene grayScene{"gray", 128, 96, std::vector<std::array<double, 3>>(128u * 96u, {0.25, 0.25, 0.25})};
        rawlab::quality::writeCfaDng(dngPath, rawlab::quality::mosaicRggb(grayScene, rawlab::quality::kAsShotNeutral), 128, 96);
        const std::string dngPathStr = dngPath.u8string();

        auto runRawProbe = [&](sony2fuji_session* s, sony2fuji_request r, uint32_t winSize) {
            const sony2fuji_wb_probe_query q{SONY2FUJI_WB_PROBE_VERSION, sizeof(q), 0.5f, 0.5f, winSize, 0};
            sony2fuji_wb_probe_result res{};
            res.version = SONY2FUJI_WB_PROBE_VERSION; res.struct_size = sizeof(res);
            checkPass(sony2fuji_session_sample_wb_probe(s, &r, &q, &res) == SONY2FUJI_STATUS_OK &&
                          res.availability == SONY2FUJI_WB_PROBE_AVAILABLE,
                      "Half-size RAW WB probe succeeds");
            return res;
        };

        sony2fuji_session* halfSession = nullptr;
        checkPass(sony2fuji_session_create(&halfSession) == SONY2FUJI_STATUS_OK && halfSession != nullptr,
                  "Create session for half-size RAW WB probe");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        checkPass(sony2fuji_session_set_gpu_config(halfSession, &gpu) == SONY2FUJI_STATUS_OK &&
                      sony2fuji_session_set_raw_exposure_mode(halfSession, SONY2FUJI_EXPOSURE_SCENE) == SONY2FUJI_STATUS_OK &&
                      sony2fuji_session_set_interactive_preview(halfSession, 1) == SONY2FUJI_STATUS_OK,
                  "Configure half-size interactive RAW session");
        sony2fuji_request r{};
        r.version = SONY2FUJI_REQUEST_VERSION; r.struct_size = sizeof(r);
        r.input_type = SONY2FUJI_INPUT_RAW; r.input_path = dngPathStr.c_str();
        r.wb_mode = SONY2FUJI_WB_CAMERA; r.temperature = 6500; r.tint = 0;
        r.brightness = r.contrast = r.saturation = 1;
        r.intent = SONY2FUJI_INTENT_PREVIEW; r.size_mode = SONY2FUJI_SIZE_NATIVE; r.preview_long_edge = 0;
        r.output_target = SONY2FUJI_TARGET_BUFFER; r.output_format = SONY2FUJI_OUTPUT_RGB8;

        checkPass(runRawProbe(halfSession, r, 5).valid_pixel_count == 9,
                  "Half-size RAW cache scales Native 5x5 WB probe against full native size");
        checkPass(runRawProbe(halfSession, r, 3).valid_pixel_count == 1,
                  "Half-size RAW cache scales Native 3x3 WB probe against full native size");
        auto limitReq = r;
        limitReq.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE; limitReq.long_edge = 96; limitReq.preview_long_edge = 0;
        checkPass(runRawProbe(halfSession, limitReq, 5).valid_pixel_count == 9,
                  "Half-size RAW cache computes LimitLongEdge target from full native size");
        auto finalReq = r;
        finalReq.intent = SONY2FUJI_INTENT_FINAL; finalReq.preview_long_edge = 32;
        checkPass(runRawProbe(halfSession, finalReq, 5).valid_pixel_count == 9,
                  "Half-size RAW cache keeps FINAL Native scaling when preview_long_edge is set");
        auto fitReq = r;
        fitReq.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE; fitReq.long_edge = 32; fitReq.preview_long_edge = 32;
        checkPass(runRawProbe(halfSession, fitReq, 3).valid_pixel_count == 49,
                  "Half-size RAW cache preserves FitLongEdge WB probe window");
        sony2fuji_session_destroy(halfSession);

        sony2fuji_session* fullSession = nullptr;
        checkPass(sony2fuji_session_create(&fullSession) == SONY2FUJI_STATUS_OK && fullSession != nullptr,
                  "Create session for full-size RAW WB probe");
        checkPass(sony2fuji_session_set_gpu_config(fullSession, &gpu) == SONY2FUJI_STATUS_OK &&
                      sony2fuji_session_set_raw_exposure_mode(fullSession, SONY2FUJI_EXPOSURE_SCENE) == SONY2FUJI_STATUS_OK &&
                      sony2fuji_session_set_interactive_preview(fullSession, 0) == SONY2FUJI_STATUS_OK,
                  "Configure full-size RAW session");
        checkPass(runRawProbe(fullSession, r, 5).valid_pixel_count == 25 &&
                      runRawProbe(fullSession, r, 3).valid_pixel_count == 9 &&
                      runRawProbe(fullSession, fitReq, 3).valid_pixel_count == 169,
                  "Full-size RAW cache preserves Native and FitLongEdge WB probe windows");
        sony2fuji_session_destroy(fullSession);
    }
    runFourColorCfaWhiteBalanceTests();
    runSingleMatrixLowKelvinOverflowTests();
    if (argc<2) return rawlab::test::exitCode();
    if (rawlab::test::failureCount()) return 1;
    const char* rawPath=nullptr;
    if (argc==3 && std::string(argv[1])=="--default-raw") {
        if (!argv[2] || !*argv[2] || !std::filesystem::is_regular_file(std::filesystem::u8path(argv[2]))) {
            std::cout<<"SKIP dng_white_balance: default RAW sample not present ("<<(argv[2] ? argv[2] : "")<<")\n";
            return 77;
        }
        rawPath=argv[2];
    } else if (argc==2) {
        const char* argRaw=*argv[1] ? argv[1] : nullptr;
        const char* envRaw=std::getenv("RAWLAB_TEST_RAW");
        if (envRaw && !*envRaw) envRaw=nullptr;
        rawPath=argRaw ? argRaw : envRaw;
        if (!rawPath) {
            std::cout<<"SKIP raw_white_balance: supply SONY2FUJI_TEST_RAW or RAWLAB_TEST_RAW\n";
            return 77;
        }
        if (!std::filesystem::is_regular_file(std::filesystem::u8path(rawPath))) {
            std::cerr<<"FAIL raw_white_balance: RAW sample does not exist: "<<rawPath<<'\n';
            return 1;
        }
    } else {
        return 2;
    }
    auto calibration = std::make_unique<LibRaw>();
    checkPass(calibration->open_file(rawPath)==LIBRAW_SUCCESS,"Read camera matrix fixture");
    sony2fuji::CameraWhiteBalance camera(calibration->imgdata);
    for (double temperature:{2000.,50000.}) for (double tint:{-150.,150.}) {
        float gains[4]{};
        checkPass(camera.multipliers(temperature,tint,gains),"Slider endpoints produce usable camera gains");
    }
    sony2fuji::RAWProcessor raw;
    checkPass(raw.loadFile(rawPath)==sony2fuji::ErrorCode::Success,"Read RAW calibration");
    float temperature=0,tint=0;
    checkPass(raw.getAsShotWhiteBalance(temperature,tint),"As-shot is derived from camera calibration");
    std::cout<<"As-shot "<<temperature<<" K / "<<tint<<'\n';
    sony2fuji_session* session=nullptr; sony2fuji_session_create(&session);
    float t=0,g=0;
    checkPass(sony2fuji_session_get_raw_white_balance(session,&t,&g)==SONY2FUJI_STATUS_INVALID_ARGUMENT,
          "No stale white balance before decoding");
    sony2fuji_request request{};
    request.version=SONY2FUJI_REQUEST_VERSION; request.struct_size=sizeof(request);
    request.input_type=SONY2FUJI_INPUT_RAW; request.input_path=rawPath;
    request.wb_mode=SONY2FUJI_WB_CAMERA; request.temperature=6500;
    request.brightness=request.contrast=request.saturation=1;
    request.intent=SONY2FUJI_INTENT_PREVIEW; request.size_mode=SONY2FUJI_SIZE_NATIVE;
    request.preview_long_edge=180; request.output_target=SONY2FUJI_TARGET_BUFFER;
    request.output_format=SONY2FUJI_OUTPUT_RGB8;
    auto render=[&]() {
        sony2fuji_buffer buffer{};
        const auto status=sony2fuji_process(session,&request,&buffer);
        checkPass(status==SONY2FUJI_STATUS_OK,"White balance renders real RAW");
        std::array<double,3> sum{};
        if (status==SONY2FUJI_STATUS_OK) {
            const auto* bytes=static_cast<const unsigned char*>(buffer.data);
            for (unsigned y=0;y<buffer.height;++y) for (unsigned x=0;x<buffer.width;++x)
                for (int c=0;c<3;++c) sum[c]+=bytes[y*buffer.stride_bytes+x*3+c];
        }
        sony2fuji_release_buffer(&buffer); return sum;
    };
    const auto original=render();
    checkPass(sony2fuji_session_get_raw_white_balance(session,&t,&g)==SONY2FUJI_STATUS_OK &&
          std::abs(t-temperature)<1 && std::abs(g-tint)<.1,"Decode preserves as-shot metadata");
    request.wb_mode=SONY2FUJI_WB_TEMPERATURE; request.temperature=temperature; request.tint=tint;
    const auto matched=render();
    for (int c=0;c<3;++c) {
        const double error=std::abs(matched[c]-original[c])/std::max(1.0,original[c]);
        const auto label =
            "Absolute as-shot WB preserves the camera output and exposure within 0.5 percent; channel " +
            std::to_string(c) + " error=" + std::to_string(error*100) + " percent";
        checkPass(error<0.005,label.c_str());
    }
    request.wb_mode=SONY2FUJI_WB_TEMPERATURE; request.temperature=4000; request.tint=0;
    const auto cool=render(); request.temperature=8500; const auto warm=render();
    checkPass(warm[0]/warm[2]>cool[0]/cool[2],"Absolute Kelvin increases RAW warmth");
    request.temperature=5500; request.tint=-50; const auto green=render();
    request.tint=50; const auto magenta=render();
    checkPass(magenta[1]/(magenta[0]+magenta[2])<green[1]/(green[0]+green[2]),"Positive RAW tint adds magenta");
    request.wb_mode=SONY2FUJI_WB_CAMERA; request.temperature=6500; request.tint=0;
    checkPass(render()==original,"As-shot reset restores exact output after custom WB and cache changes");
    request.wb_mode=SONY2FUJI_WB_TEMPERATURE; request.temperature=1000;
    sony2fuji_buffer buffer{};
    checkPass(sony2fuji_process(session,&request,&buffer)==SONY2FUJI_STATUS_INVALID_ARGUMENT,"Invalid Kelvin is rejected");
    sony2fuji_session_set_raw_exposure_mode(session,SONY2FUJI_EXPOSURE_PREVIEW);
    request.wb_mode=SONY2FUJI_WB_CAMERA; request.temperature=6500; request.tint=0; render();
    float baseline=0,metadata=0,customBaseline=0;
    sony2fuji_session_get_raw_exposure(session,&baseline,&metadata);
    request.wb_mode=SONY2FUJI_WB_TEMPERATURE; request.temperature=8500; render();
    sony2fuji_session_get_raw_exposure(session,&customBaseline,&metadata);
    checkPass(std::abs(baseline-customBaseline)<1e-5,"White balance leaves preview-matched exposure anchored to as-shot");

    {
        sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_SCENE);
        request.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
        request.long_edge = 512;
        request.preview_long_edge = 512;
        auto renderCenterPixel = [&]() {
            sony2fuji_buffer centerBuf{};
            const auto st = sony2fuji_process(session, &request, &centerBuf);
            checkPass(st == SONY2FUJI_STATUS_OK && centerBuf.width > 0 && centerBuf.height > 0,
                      "Render for RAW WB probe neutralization check");
            std::array<int, 3> rgb{};
            if (st == SONY2FUJI_STATUS_OK && centerBuf.width > 0 && centerBuf.height > 0) {
                const int cx = static_cast<int>(std::lround(0.5 * (centerBuf.width - 1)));
                const int cy = static_cast<int>(std::lround(0.5 * (centerBuf.height - 1)));
                const auto* bytes = static_cast<const unsigned char*>(centerBuf.data);
                int sumR = 0, sumG = 0, sumB = 0, count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int py = cy + dy;
                    if (py < 0 || py >= static_cast<int>(centerBuf.height)) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int px = cx + dx;
                        if (px < 0 || px >= static_cast<int>(centerBuf.width)) continue;
                        const size_t offset = size_t(py) * centerBuf.stride_bytes + size_t(px) * 3;
                        sumR += int(bytes[offset]);
                        sumG += int(bytes[offset + 1]);
                        sumB += int(bytes[offset + 2]);
                        ++count;
                    }
                }
                if (count > 0) rgb = {sumR / count, sumG / count, sumB / count};
            }
            sony2fuji_release_buffer(&centerBuf);
            return rgb;
        };

        request.wb_mode = SONY2FUJI_WB_CAMERA; request.temperature = 6500; request.tint = 0;
        const auto preCenter = renderCenterPixel();

        sony2fuji_wb_probe_query rq{SONY2FUJI_WB_PROBE_VERSION, sizeof(rq), 0.5f, 0.5f, 3, 0};
        sony2fuji_wb_probe_result rres{};
        rres.version = SONY2FUJI_WB_PROBE_VERSION; rres.struct_size = sizeof(rres);
        checkPass(sony2fuji_session_sample_wb_probe(session, &request, &rq, &rres) == SONY2FUJI_STATUS_OK,
                  "Calibrated RAW WB probe succeeds");
        if (rres.availability == SONY2FUJI_WB_PROBE_AVAILABLE) {
            const int preSpread = std::max(std::abs(preCenter[0] - preCenter[1]),
                                           std::abs(preCenter[1] - preCenter[2]));
            if (preSpread <= 8) {
                checkPass(std::abs(rres.temperature - temperature) < 500.0f &&
                          std::abs(rres.tint - tint) < 15.0f,
                          "Already-neutral RAW center solves near As-Shot instead of clamping");
            }
            request.wb_mode = SONY2FUJI_WB_TEMPERATURE;
            request.temperature = rres.temperature;
            request.tint = rres.tint;
            const auto postCenter = renderCenterPixel();
            if (rres.temperature > 2001.0f && rres.temperature < 49999.0f && std::abs(rres.tint) < 149.0f) {
                const int postSpread = std::max(std::abs(postCenter[0] - postCenter[1]),
                                                std::abs(postCenter[1] - postCenter[2]));
                checkPass(postSpread <= 6, "Applying RAW WB probe renders probed center patch neutral");
            }
            sony2fuji_wb_probe_result rres2{};
            rres2.version = SONY2FUJI_WB_PROBE_VERSION; rres2.struct_size = sizeof(rres2);
            checkPass(sony2fuji_session_sample_wb_probe(session, &request, &rq, &rres2) == SONY2FUJI_STATUS_OK &&
                      rres2.availability == SONY2FUJI_WB_PROBE_AVAILABLE &&
                      std::abs(rres2.temperature - rres.temperature) < 50.0f &&
                      std::abs(rres2.tint - rres.tint) < 2.0f,
                      "RAW WB eyedropper probe is idempotent across re-renders");
        }
    }
    sony2fuji_session_destroy(session);
    return rawlab::test::exitCode();
}
