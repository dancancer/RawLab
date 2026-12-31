#include "test_harness.h"

#include "domain/recipe/edit_recipe_params.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "domain/recipe/params_binary_tlv.h"
#include "pipeline/sdr/pipeline.h"
#include "ffi/session_internal.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using rawlab::test::require;

template <class T>
T hdrInit() {
    T value{};
    value.version = 1;
    value.struct_size = sizeof(T);
    return value;
}

struct TempDir {
    fs::path path;
    TempDir() {
        const fs::path base = fs::temp_directory_path();
        for (int i = 0; i < 64; ++i) {
            const fs::path candidate = base / ("rawlab_bin_params_test_" + std::to_string(i));
            std::error_code ec;
            if (fs::create_directory(candidate, ec)) {
                path = candidate;
                return;
            }
        }
        require(false, "failed to create temp directory", __FILE__, __LINE__);
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

struct SessionGuard {
    sony2fuji_session* ptr = nullptr;
    explicit SessionGuard(sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO) {
        require(sony2fuji_session_create(&ptr) == SONY2FUJI_STATUS_OK && ptr != nullptr,
            "sony2fuji_session_create failed", __FILE__, __LINE__);
        sony2fuji_gpu_config cfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cfg), gpuMode};
        require(sony2fuji_session_set_gpu_config(ptr, &cfg) == SONY2FUJI_STATUS_OK,
            "sony2fuji_session_set_gpu_config failed", __FILE__, __LINE__);
    }
    ~SessionGuard() {
        if (ptr) sony2fuji_session_destroy(ptr);
    }
    SessionGuard(const SessionGuard&) = delete;
    SessionGuard& operator=(const SessionGuard&) = delete;
};

sony2fuji::CanonicalEditState inspectCommitted(
    const sony2fuji_session* handle,
    bool* outHas = nullptr,
    uint64_t* outRev = nullptr,
    sony2fuji::ProcessingVersion* outPv = nullptr
) {
    SessionLease lease;
    require(SessionLease::acquire(handle, lease), "SessionLease::acquire failed", __FILE__, __LINE__);
    if (outHas) *outHas = lease.raw()->pipeline.hasCommittedEditState();
    if (outRev) *outRev = lease.raw()->pipeline.editStateRevision();
    if (outPv) *outPv = lease.raw()->pipeline.processingVersion();
    sony2fuji::CanonicalEditState st;
    lease.raw()->pipeline.getCommittedEditState(st);
    return st;
}

const void* inspectRoiCachePixels(
    const sony2fuji_session* handle,
    uint32_t* outWb = nullptr,
    float* outTemp = nullptr,
    float* outTint = nullptr
) {
    SessionLease lease;
    require(SessionLease::acquire(handle, lease), "SessionLease::acquire failed", __FILE__, __LINE__);
    const auto& cache = lease.raw()->hdrRoiCache;
    if (!cache) return nullptr;
    if (outWb) *outWb = cache->cameraRaw.whiteBalance;
    if (outTemp) *outTemp = cache->cameraRaw.temperature;
    if (outTint) *outTint = cache->cameraRaw.tint;
    return cache->cameraRaw.hdr.pixels.data();
}

struct BufferGuard {
    sony2fuji_buffer value{};
    ~BufferGuard() { sony2fuji_release_buffer(&value); }
    void reset() {
        sony2fuji_release_buffer(&value);
        value = {};
    }
};

struct HdrPairGuard {
    sony2fuji_hdr_image_pair_v1 value = hdrInit<sony2fuji_hdr_image_pair_v1>();
    ~HdrPairGuard() { sony2fuji_hdr_release_pair(&value); }
    void reset() {
        sony2fuji_hdr_release_pair(&value);
        value = hdrInit<sony2fuji_hdr_image_pair_v1>();
    }
};

struct HslProbeGuard {
    sony2fuji_hsl_probe* ptr = nullptr;
    ~HslProbeGuard() {
        if (ptr) sony2fuji_hsl_probe_destroy(ptr);
    }
    void reset() {
        if (ptr) {
            sony2fuji_hsl_probe_destroy(ptr);
            ptr = nullptr;
        }
    }
};

void writeU16LE(std::vector<uint8_t>& buf, size_t offset, uint16_t v) {
    buf[offset] = static_cast<uint8_t>(v & 0xFFu);
    buf[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void writeU32LE(std::vector<uint8_t>& buf, size_t offset, uint32_t v) {
    buf[offset] = static_cast<uint8_t>(v & 0xFFu);
    buf[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    buf[offset + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    buf[offset + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void writeSyntheticDng(const fs::path& path) {
    struct TiffEntry {
        uint16_t tag;
        uint16_t type;
        uint32_t count;
        std::vector<uint8_t> payload;
    };
    auto entryU16 = [](uint16_t tag, std::initializer_list<uint16_t> values) {
        TiffEntry e{tag, 3, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values.size() * 2)};
        size_t i = 0;
        for (uint16_t v : values) { writeU16LE(e.payload, i, v); i += 2; }
        return e;
    };
    auto entryU32 = [](uint16_t tag, std::initializer_list<uint32_t> values) {
        TiffEntry e{tag, 4, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values.size() * 4)};
        size_t i = 0;
        for (uint32_t v : values) { writeU32LE(e.payload, i, v); i += 4; }
        return e;
    };
    auto entryBytes = [](uint16_t tag, std::initializer_list<uint8_t> values) {
        return TiffEntry{tag, 1, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values)};
    };
    auto entryAscii = [](uint16_t tag, const std::string& text) {
        std::vector<uint8_t> bytes(text.begin(), text.end());
        bytes.push_back(0);
        return TiffEntry{tag, 2, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
    };
    auto entryRationals = [](uint16_t tag, uint16_t type, const std::vector<std::pair<int32_t, int32_t>>& pairs) {
        TiffEntry e{tag, type, static_cast<uint32_t>(pairs.size()), std::vector<uint8_t>(pairs.size() * 8)};
        for (size_t i = 0; i < pairs.size(); ++i) {
            writeU32LE(e.payload, i * 8, static_cast<uint32_t>(pairs[i].first));
            writeU32LE(e.payload, i * 8 + 4, static_cast<uint32_t>(pairs[i].second));
        }
        return e;
    };

    const int rawW = 64, rawH = 48;
    std::vector<uint8_t> rawBytes(static_cast<size_t>(rawW) * rawH * 2, 0);
    for (int y = 0; y < rawH; ++y) {
        for (int x = 0; x < rawW; ++x) {
            const uint16_t val = static_cast<uint16_t>(300 + ((x + y) & 31) * 40);
            writeU16LE(rawBytes, (static_cast<size_t>(y) * rawW + x) * 2, val);
        }
    }

    std::vector<TiffEntry> ifd0 = {
        entryU32(254, {0}),
        entryU32(256, {static_cast<uint32_t>(rawW)}),
        entryU32(257, {static_cast<uint32_t>(rawH)}),
        entryU16(258, {16}),
        entryU16(259, {1}),
        entryU16(262, {32803}),
        entryAscii(271, "RawLab"),
        entryAscii(272, "CalCam"),
        entryU32(273, {0}),
        entryU16(274, {1}),
        entryU16(277, {1}),
        entryU32(278, {static_cast<uint32_t>(rawH)}),
        entryU32(279, {static_cast<uint32_t>(rawBytes.size())}),
        entryU16(284, {1}),
        entryU16(33421, {2, 2}),
        entryBytes(33422, {0, 1, 1, 2}),
        entryBytes(50706, {1, 4, 0, 0}),
        entryBytes(50707, {1, 3, 0, 0}),
        entryAscii(50708, "RawLab CalCam"),
        entryBytes(50710, {0, 1, 2}),
        entryU16(50711, {1}),
        entryU16(50713, {1, 1}),
        entryRationals(50714, 5, {{64, 1}}),
        entryU32(50717, {4095}),
        entryRationals(50721, 10, {
            {6722, 10000}, {-635, 10000}, {-963, 10000},
            {-4287, 10000}, {12460, 10000}, {2028, 10000},
            {-908, 10000}, {2162, 10000}, {5668, 10000}
        }),
        entryRationals(50728, 5, {{1, 2}, {1, 1}, {2, 3}}),
        entryU16(50778, {21}),
    };

    size_t ifdSize = 2 + ifd0.size() * 12 + 4;
    for (const auto& e : ifd0) {
        if (e.payload.size() > 4) ifdSize += (e.payload.size() + 1) & ~size_t(1);
    }
    const uint32_t ifdOffset = 8;
    const uint32_t rawOffset = static_cast<uint32_t>((ifdOffset + ifdSize + 3) & ~size_t(3));
    for (auto& e : ifd0) {
        if (e.tag == 273) writeU32LE(e.payload, 0, rawOffset);
    }
    std::vector<uint8_t> file(rawOffset + rawBytes.size(), 0);
    file[0] = 'I'; file[1] = 'I';
    writeU16LE(file, 2, 42);
    writeU32LE(file, 4, ifdOffset);
    writeU16LE(file, ifdOffset, static_cast<uint16_t>(ifd0.size()));
    uint32_t entryOffset = ifdOffset + 2;
    uint32_t dataOffset = entryOffset + static_cast<uint32_t>(ifd0.size()) * 12 + 4;
    for (const auto& e : ifd0) {
        writeU16LE(file, entryOffset, e.tag);
        writeU16LE(file, entryOffset + 2, e.type);
        writeU32LE(file, entryOffset + 4, e.count);
        if (e.payload.size() <= 4) {
            std::copy(e.payload.begin(), e.payload.end(), file.begin() + entryOffset + 8);
        } else {
            writeU32LE(file, entryOffset + 8, dataOffset);
            std::copy(e.payload.begin(), e.payload.end(), file.begin() + dataOffset);
            dataOffset += static_cast<uint32_t>((e.payload.size() + 1) & ~size_t(1));
        }
        entryOffset += 12;
    }
    std::copy(rawBytes.begin(), rawBytes.end(), file.begin() + rawOffset);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    require(static_cast<bool>(out), "open synthetic dng", __FILE__, __LINE__);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    require(static_cast<bool>(out), "write synthetic dng", __FILE__, __LINE__);
}

std::vector<uint8_t> bufferBytes(const sony2fuji_buffer& buf) {
    if (!buf.data || buf.size_bytes == 0) return {};
    const auto* p = static_cast<const uint8_t*>(buf.data);
    return std::vector<uint8_t>(p, p + buf.size_bytes);
}

struct HdrSourcePair {
    std::vector<float> hdr;
    std::vector<float> sdr;
    sony2fuji_hdr_image_pair_v1 pair = hdrInit<sony2fuji_hdr_image_pair_v1>();

    explicit HdrSourcePair(uint32_t w = 32, uint32_t h = 24) {
        hdr.resize(size_t(w) * h * 3);
        sdr.resize(size_t(w) * h * 3);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t idx = (size_t(y) * w + x) * 3;
                const float r = 0.08f + 0.04f * float(x % 8);
                const float g = 0.12f + 0.03f * float(y % 8);
                const float b = 0.16f + 0.02f * float((x + y) % 8);
                hdr[idx + 0] = r * 2.5f;
                hdr[idx + 1] = g * 2.0f;
                hdr[idx + 2] = b * 1.5f;
                sdr[idx + 0] = r;
                sdr[idx + 1] = g;
                sdr[idx + 2] = b;
            }
        }
        for (auto* buffer : {&pair.hdr, &pair.sdr}) {
            *buffer = hdrInit<sony2fuji_hdr_buffer_v1>();
            buffer->width = w;
            buffer->height = h;
            buffer->stride_bytes = w * 12;
            buffer->size_bytes = hdr.size() * sizeof(float);
            buffer->pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
            buffer->color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
            buffer->headroom_kind = SONY2FUJI_HDR_HEADROOM_MEASURED;
        }
        pair.hdr.content_headroom = 4.0f;
        pair.sdr.content_headroom = 1.0f;
        pair.hdr.data = hdr.data();
        pair.sdr.data = sdr.data();
        pair.native_width = w;
        pair.native_height = h;
        pair.orientation_applied = 1;
        pair.source_intent = pair.render_intent = SONY2FUJI_INTENT_FINAL;
        pair.decode_revision = 101;
        pair.source_headroom = 4.0f;
        pair.source_headroom_kind = SONY2FUJI_HDR_HEADROOM_MEASURED;
    }
};

void setCurve(sony2fuji::ToneCurveConfig& c, std::initializer_list<sony2fuji::ToneCurvePoint> pts) {
    c.mode = sony2fuji::ToneCurveMode::Custom;
    c.count = static_cast<uint32_t>(pts.size());
    size_t i = 0;
    for (const auto& pt : pts) c.points[i++] = pt;
}

void testSdrSnapshotParity(const fs::path& dngPath) {
    using namespace sony2fuji;

    CanonicalEditState sdr;
    sdr.isHdr = false;
    sdr.schemaVersion = 20;
    sdr.processingVersion = ProcessingVersion::BasicV3;
    sdr.lookStrength = 0.75f;
    sdr.exposureEv = 0.45f;
    sdr.exposureMode = RawExposureMode::Preview;
    sdr.brightness = 1.08f;
    sdr.contrast = 1.22f;
    sdr.highlights = -0.35f;
    sdr.shadows = 0.28f;
    setCurve(sdr.toneCurve, {{0.08, 0.04}, {0.48, 0.54}, {0.92, 0.96}});
    setCurve(sdr.channelCurves[0], {{0.0, 0.05}, {1.0, 0.95}});
    sdr.curveApplyToLuminosity = true;
    sdr.parametricCurve = {12.0f, -8.0f, 15.0f, -5.0f, 0.2f, 0.5f, 0.8f};
    sdr.toneControls = {-0.12f, 0.14f, 0.26f};
    sdr.whiteBalanceMode = RenderWhiteBalanceMode::Temperature;
    sdr.temperatureKelvin = 5600.0f;
    sdr.tint = 9.0f;
    sdr.saturation = 1.14f;
    sdr.colorGrading.wheels[0] = {210.0f, 20.0f, -6.0f};
    sdr.colorGrading.wheels[1] = {45.0f, 14.0f, 4.0f};
    sdr.colorGrading.wheels[2] = {30.0f, 18.0f, 8.0f};
    sdr.colorGrading.global = {0.0f, 5.0f, 2.0f};
    sdr.colorGrading.blending = 60.0f;
    sdr.colorGrading.balance = -12.0f;
    sdr.hsl.hue = {6.0f, -4.0f, 2.0f, 8.0f, -3.0f, 5.0f, 0.0f, -7.0f};
    sdr.hsl.saturation = {10.0f, 5.0f, -6.0f, 12.0f, 3.0f, -8.0f, 4.0f, 2.0f};
    sdr.hsl.lightness = {2.0f, -3.0f, 4.0f, -5.0f, 6.0f, -2.0f, 1.0f, 3.0f};
    sdr.calibration = {4.0f, -6.0f, 8.0f, 3.0f, -5.0f, 7.0f, -4.0f};
    sdr.pointColor.swatchCount = 1;
    sdr.pointColor.swatches[0] = {120.0f, 0.5f, 0.5f, 10.0f, 12.0f, -8.0f, 45.0f, 40.0f, 50.0f, 50.0f, 30.0f, true};
    sdr.selectiveColor.method = SelectiveColorMethod::Absolute;
    sdr.selectiveColor.bands[0] = {12.0f, -8.0f, 6.0f, -4.0f};
    sdr.bw.enabled = false;
    sdr.bw.weights = {10.0f, 20.0f, 30.0f, -10.0f, -5.0f, 0.0f, 5.0f, 15.0f};
    sdr.effects = {-18.0f, 42.0f, 10.0f, 60.0f, 25.0f, 12.0f, 35.0f, 45.0f,
                   GrainToneCurve::NegativeAsymmetric, GrainFormatPreset::Film135};
    sdr.atmosphere = {0.18f, 0.12f, -0.08f};
    sdr.filmOptics = {15.0f, 70.0f, 35.0f, 12.0f, 20.0f, 65.0f, 40.0f};
    sdr.sharpening = 0.6f;
    sdr.sharpenV2 = {true, 1.4f, 32.0f, 24.0f};
    sdr.rawNoiseReduction = 1;
    sdr.chromaDenoise = 1;
    sdr.wavelet = {true, 18.0f, 40.0f, 35.0f, ProcessingVersion::C5V2};
    sdr.aiDenoiseBlend = 0.35f;
    sdr.hasAiDenoiseBlend = true;
    sdr.geometry.crop_x = 0.05f;
    sdr.geometry.crop_y = 0.08f;
    sdr.geometry.crop_width = 0.85f;
    sdr.geometry.crop_height = 0.82f;
    sdr.geometry.quarter_turns = 1;
    sdr.geometry.flip_horizontal = true;
    sdr.geometry.straighten_degrees = 2.5f;
    sdr.geometry.perspective_horizontal = 0.08f;
    sdr.geometry.perspective_vertical = -0.05f;
    sdr.defringe = {4.0f, 35.0f, 3.0f, 55.0f};
    sdr.masterRecipe = {true, 0.65f, true, 5400.0f, -5.0f, UncalibratedWbPolicy::FallbackCamera};
    sdr.outputSharpening = OutputSharpening::Low;

    const auto makePoints = [](const ToneCurveConfig& c) {
        Json arr = Json::array();
        for (uint32_t i = 0; i < c.count; ++i) arr.push_back(Json::array({c.points[i].x, c.points[i].y}));
        return arr;
    };
    const auto makeWheel = [](const ColorGradingWheel& w) {
        return Json({{"hue", w.hue}, {"saturation", w.saturation}, {"luminance", w.luminance}});
    };

    const std::string sdrJson = Json({
        {"schema_version", 20},
        {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
        {"edits", {
            {"look", {{"strength", 0.75}}},
            {"exposure", {{"mode", "preview"}, {"ev", 0.45}, {"brightness", 1.08}}},
            {"tone", {
                {"contrast", 1.22}, {"saturation", 1.14}, {"highlights", -0.35}, {"shadows", 0.28},
                {"black_point", -0.12}, {"white_point", 0.14},
                {"curve", {
                    {"mode", "custom"},
                    {"points", makePoints(sdr.toneCurve)},
                    {"apply_to_luminosity", true},
                    {"parametric", {{"highlights", 12.0}, {"lights", -8.0}, {"darks", 15.0}, {"shadows", -5.0},
                                    {"split_shadow", 0.2}, {"split_midtone", 0.5}, {"split_highlight", 0.8}}},
                    {"channels", {{"red", {{"mode", "custom"}, {"points", makePoints(sdr.channelCurves[0])}}}}}
                }}
            }},
            {"white_balance", {{"mode", "temperature"}, {"temperature_kelvin", 5600.0}, {"tint", 9.0}}},
            {"color", {
                {"vibrance", 0.26},
                {"calibration", {
                    {"shadow_tint", 4.0}, {"red_hue", -6.0}, {"red_saturation", 8.0},
                    {"green_hue", 3.0}, {"green_saturation", -5.0}, {"blue_hue", 7.0}, {"blue_saturation", -4.0}
                }},
                {"point_color", {{"swatches", Json::array({
                    {{"src_hue", 120.0}, {"src_saturation", 0.5}, {"src_luminance", 0.5},
                     {"hue_shift", 10.0}, {"saturation_shift", 12.0}, {"luminance_shift", -8.0},
                     {"variance", 45.0}, {"range", 40.0}, {"hue_range", 50.0}, {"sat_range", 50.0},
                     {"lum_range", 30.0}, {"enabled", true}}
                })}}},
                {"selective_color", {{"method", "absolute"}, {"bands", {{"reds", {{"cyan", 12.0}, {"magenta", -8.0}, {"yellow", 6.0}, {"black", -4.0}}}}}}},
                {"bw", {{"enabled", false}, {"mixer", {
                    {"red", 10.0}, {"orange", 20.0}, {"yellow", 30.0}, {"green", -10.0},
                    {"aqua", -5.0}, {"blue", 0.0}, {"purple", 5.0}, {"magenta", 15.0}
                }}}}
            }},
            {"hsl", {
                {"hue", sdr.hsl.hue},
                {"saturation", sdr.hsl.saturation},
                {"lightness", sdr.hsl.lightness}
            }},
            {"color_grading", {
                {"shadows", makeWheel(sdr.colorGrading.wheels[0])},
                {"midtones", makeWheel(sdr.colorGrading.wheels[1])},
                {"highlights", makeWheel(sdr.colorGrading.wheels[2])},
                {"global", makeWheel(sdr.colorGrading.global)},
                {"blending", 60.0},
                {"balance", -12.0}
            }},
            {"effects", {
                {"vignette_amount", -18.0}, {"vignette_midpoint", 42.0}, {"vignette_roundness", 10.0},
                {"vignette_feather", 60.0}, {"vignette_highlights", 25.0},
                {"grain_amount", 12.0}, {"grain_size", 35.0}, {"grain_roughness", 45.0},
                {"grain_tone_curve", "negative_asymmetric"}, {"grain_format_preset", "135"},
                {"clarity", 0.18}, {"dehaze", 0.12}, {"texture", -0.08},
                {"halation", {{"amount", 15.0}, {"threshold", 70.0}, {"radius", 35.0}, {"hue", 12.0}}},
                {"bloom", {{"amount", 20.0}, {"threshold", 65.0}, {"radius", 40.0}}}
            }},
            {"detail", {
                {"sharpening", 0.6}, {"luminance_v2", true},
                {"sharpening_radius", 1.4}, {"sharpening_detail", 32.0}, {"sharpening_masking", 24.0}
            }},
            {"denoise", {
                {"raw_level", 1}, {"chroma_mode", 1},
                {"wavelet", {{"enabled", true}, {"luma", 18.0}, {"chroma", 40.0}, {"coarse", 35.0}}},
                {"ai_denoise_blend", 0.35}
            }},
            {"lens_correction", {
                {"distortion", false}, {"tca", false}, {"vignetting", false}, {"auto_crop", true},
                {"defringe_purple_amount", 4.0}, {"defringe_purple_hue", 35.0},
                {"defringe_green_amount", 3.0}, {"defringe_green_hue", 55.0}
            }},
            {"geometry", {
                {"crop", {{"x", 0.05}, {"y", 0.08}, {"width", 0.85}, {"height", 0.82}}},
                {"quarter_turns", 1}, {"flip_horizontal", true}, {"flip_vertical", false},
                {"straighten_degrees", 2.5},
                {"perspective", {{"horizontal", 0.08}, {"vertical", -0.05}}}
            }},
            {"master_recipe", {
                {"active", true}, {"strength", 0.65}, {"custom_wb", true},
                {"temperature_kelvin", 5400.0}, {"tint", -5.0}, {"uncalibrated_fallback", "camera"}
            }}
        }},
        {"output", {{"output_sharpening", "low"}}}
    }).dump();

    SessionGuard sessJson, sessBin;
    require(sony2fuji_apply_params_json(sessJson.ptr, sdrJson.c_str()) == SONY2FUJI_STATUS_OK,
        "sony2fuji_apply_params_json failed for full SDR state", __FILE__, __LINE__);
    const std::vector<uint8_t> binFrame = tlv::encodeFullSnapshot(sdr);
    require(sony2fuji_apply_params_binary(sessBin.ptr, binFrame.data(), binFrame.size()) == SONY2FUJI_STATUS_OK,
        "sony2fuji_apply_params_binary failed for full SDR snapshot", __FILE__, __LINE__);
    uint64_t revJson = 0, revBin = 0;
    inspectCommitted(sessJson.ptr, nullptr, &revJson);
    inspectCommitted(sessBin.ptr, nullptr, &revBin);
    require(revJson == 1 && revBin == 1,
        "editStateRevision must increment to 1 after initial commit", __FILE__, __LINE__);

    const std::string dngStr = dngPath.string();
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.input_path = dngStr.c_str();
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    BufferGuard bufJson, bufBin, bufCompat;
    require(sony2fuji_session_render_committed(sessJson.ptr, &opts, &bufJson.value, nullptr) == SONY2FUJI_STATUS_OK,
        "sony2fuji_session_render_committed (JSON session) failed", __FILE__, __LINE__);
    require(sony2fuji_session_render_committed(sessBin.ptr, &opts, &bufBin.value, nullptr) == SONY2FUJI_STATUS_OK,
        "sony2fuji_session_render_committed (binary session) failed", __FILE__, __LINE__);
    require(sony2fuji_session_render(sessBin.ptr, &opts, nullptr, &bufCompat.value, nullptr) == SONY2FUJI_STATUS_OK,
        "sony2fuji_session_render(nullptr) failed", __FILE__, __LINE__);
    require(bufJson.value.width > 0 && bufJson.value.width == bufBin.value.width &&
            bufJson.value.height == bufBin.value.height &&
            bufferBytes(bufJson.value) == bufferBytes(bufBin.value) &&
            bufferBytes(bufBin.value) == bufferBytes(bufCompat.value),
        "SDR binary full snapshot must produce bit-identical pixels to JSON", __FILE__, __LINE__);

    HslProbeGuard probeJson, probeBin;
    require(sony2fuji_session_create_hsl_probe_json(sessJson.ptr, &opts, nullptr, 1, 1, &probeJson.ptr) == SONY2FUJI_STATUS_OK &&
            sony2fuji_session_create_hsl_probe_committed(sessBin.ptr, &opts, 1, 1, &probeBin.ptr) == SONY2FUJI_STATUS_OK,
        "SDR HSL probe committed failed", __FILE__, __LINE__);
    sony2fuji_hsl_probe_query q{SONY2FUJI_HSL_PROBE_VERSION, sizeof(q), 1, 1, 0.5f, 0.5f};
    sony2fuji_hsl_probe_result rJson{}, rBin{};
    rJson.version = rBin.version = SONY2FUJI_HSL_PROBE_VERSION;
    rJson.struct_size = rBin.struct_size = sizeof(rJson);
    require(sony2fuji_hsl_probe_sample(probeJson.ptr, &q, &rJson) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hsl_probe_sample(probeBin.ptr, &q, &rBin) == SONY2FUJI_STATUS_OK &&
            std::memcmp(&rJson, &rBin, sizeof(rJson)) == 0,
        "SDR HSL probe committed must match JSON probe", __FILE__, __LINE__);

    tlv::FrameBuilder wbNormBuilder(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
    wbNormBuilder.addU32(tlv::Tag::WbMode, 0u);
    wbNormBuilder.addF32(tlv::Tag::WbTempKelvin, 4800.0f);
    wbNormBuilder.addF32(tlv::Tag::WbTint, 25.0f);
    const auto wbNormFrame = wbNormBuilder.build();
    require(sony2fuji_apply_params_binary(sessBin.ptr, wbNormFrame.data(), wbNormFrame.size()) == SONY2FUJI_STATUS_OK,
        "Camera WB binary commit failed", __FILE__, __LINE__);
    bool hasCommitted = false;
    const auto committed = inspectCommitted(sessBin.ptr, &hasCommitted);
    require(hasCommitted &&
            committed.whiteBalanceMode == RenderWhiteBalanceMode::Camera &&
            committed.temperatureKelvin == 6500.0f && committed.tint == 0.0f,
        "Camera WB mode must normalize temperatureKelvin=6500 and tint=0", __FILE__, __LINE__);
}

void testHdrSnapshotAndCommittedEntrypointsParity(const fs::path& tempDir, const fs::path& dngPath) {
    using namespace sony2fuji;

    CanonicalEditState hdr;
    hdr.isHdr = true;
    hdr.schemaVersion = 19;
    hdr.hdr.processingVersion = 10;
    hdr.hdr.inputType = "raw";
    hdr.hdr.relativeTemperature = 5800.0f;
    hdr.hdr.relativeTint = -6.0f;
    hdr.hdr.peakLimitEV = 2.5f;
    hdr.hdr.sdrExposureEV = -0.35f;
    hdr.hdr.sdrContrast = 0.2f;
    hdr.hdr.sdrSaturation = 0.1f;
    hdr.hdr.sharpening = 0.5f;
    hdr.hdr.clarity = 0.2f;
    hdr.hdr.dehaze = 0.1f;
    hdr.hdr.denoise = 0.25f;
    hdr.hdr.baseColor = HdrBaseColor::DisplayP3;
    hdr.hdr.hdrOutput = false;
    hdr.exposureEv = 0.4f;
    hdr.contrast = 1.15f;
    hdr.highlights = -0.25f;
    hdr.shadows = 0.3f;
    hdr.sCurve = 0.0f;
    hdr.toneControls = {-0.1f, 0.15f, 0.25f};
    setCurve(hdr.toneCurve, {{0.1, 0.02}, {0.5, 0.56}, {0.9, 0.98}});
    setCurve(hdr.channelCurves[1], {{0.1, 0.05}, {0.9, 0.95}});
    hdr.curveApplyToLuminosity = true;
    hdr.parametricCurve = {10.0f, -5.0f, 8.0f, -4.0f, 0.25f, 0.5f, 0.75f};
    hdr.hsl.hue[0] = 8.0f;
    hdr.hsl.saturation[2] = 14.0f;
    hdr.hsl.lightness[4] = -10.0f;
    hdr.colorGrading.wheels[0] = {200.0f, 15.0f, -4.0f};
    hdr.colorGrading.global = {35.0f, 6.0f, 2.0f};
    hdr.colorGrading.blending = 55.0f;
    hdr.colorGrading.balance = 10.0f;
    hdr.effects.vignetteAmount = -12.0f;
    hdr.effects.vignetteMidpoint = 50.0f;
    hdr.effects.vignetteFeather = 50.0f;
    hdr.geometry.crop_x = 0.05f;
    hdr.geometry.crop_y = 0.05f;
    hdr.geometry.crop_width = 0.9f;
    hdr.geometry.crop_height = 0.9f;
    hdr.geometry.quarter_turns = 1;
    hdr.geometry.flip_vertical = true;
    hdr.outputSharpening = OutputSharpening::Low;
    hdr.hdr.hasCameraDevelopment = true;
    hdr.hdr.cameraDevelopment.whiteBalance = CameraDevelopmentWbMode::Temperature;
    hdr.hdr.cameraDevelopment.temperature = 5400.0f;
    hdr.hdr.cameraDevelopment.tint = 5.0f;
    hdr.hdr.cameraDevelopment.exposureReference = CameraDevelopmentExposureRef::Sensor;
    hdr.hdr.cameraDevelopment.fbddLevel = 1;

    const std::string hdrJson = Json({
        {"schema_version", 19},
        {"processing", {{"family", "rawlab_hdr"}, {"version", 10}, {"quality", "standard"}}},
        {"input", {
            {"type", "raw"},
            {"camera_development", {
                {"wb_mode", "temperature"},
                {"temperature", 5400.0},
                {"tint", 5.0},
                {"exposure_reference", "sensor"},
                {"fbdd_level", 1}
            }}
        }},
        {"edits", {
            {"exposure", {{"ev", 0.4}}},
            {"white_balance", {{"mode", "relative"}, {"relative_temperature", 5800.0}, {"relative_tint", -6.0}}},
            {"tone", {
                {"contrast", 1.15}, {"highlights", -0.25}, {"shadows", 0.3},
                {"black_point", -0.1}, {"white_point", 0.15},
                {"curve", {
                    {"mode", "custom"},
                    {"points", Json::array({Json::array({0.1, 0.02}), Json::array({0.5, 0.56}), Json::array({0.9, 0.98})})},
                    {"apply_to_luminosity", true},
                    {"parametric", {{"highlights", 10.0}, {"lights", -5.0}, {"darks", 8.0}, {"shadows", -4.0},
                                    {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75}}},
                    {"channels", {{"green", {{"mode", "custom"},
                        {"points", Json::array({Json::array({0.1, 0.05}), Json::array({0.9, 0.95})})}}}}}
                }}
            }},
            {"color", {{"vibrance", 0.25}}},
            {"hsl", {
                {"hue", hdr.hsl.hue},
                {"saturation", hdr.hsl.saturation},
                {"lightness", hdr.hsl.lightness}
            }},
            {"color_grading", {
                {"shadows", {{"hue", 200.0}, {"saturation", 15.0}, {"luminance", -4.0}}},
                {"global", {{"hue", 35.0}, {"saturation", 6.0}, {"luminance", 2.0}}},
                {"blending", 55.0},
                {"balance", 10.0}
            }},
            {"effects", {{"vignette_amount", -12.0}, {"vignette_midpoint", 50.0}, {"vignette_feather", 50.0}}},
            {"detail", {{"sharpening", 0.5}, {"clarity", 0.2}, {"dehaze", 0.1}, {"denoise", 0.25}}},
            {"rendition", {{"peak_limit_ev", 2.5}, {"sdr_exposure_ev", -0.35}, {"sdr_contrast", 0.2}, {"sdr_saturation", 0.1}}},
            {"geometry", {{"crop", {{"x", 0.05}, {"y", 0.05}, {"width", 0.9}, {"height", 0.9}}},
                          {"quarter_turns", 1}, {"flip_vertical", true}}}
        }},
        {"output", {{"format", "jpeg"}, {"base_color", "display_p3"}, {"output_sharpening", "low"}}}
    }).dump();

    SessionGuard sessBin, sessJson;
    require(sony2fuji_session_set_processing_version(sessBin.ptr, SONY2FUJI_PROCESSING_BASIC_V3) == SONY2FUJI_STATUS_OK,
        "set legacy SDR processing version failed", __FILE__, __LINE__);
    require(sony2fuji_apply_params(sessJson.ptr, hdrJson.c_str()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "legacy sony2fuji_apply_params must still reject HDR JSON", __FILE__, __LINE__);

    const std::vector<uint8_t> hdrBinFrame = tlv::encodeFullSnapshot(hdr);
    require(sony2fuji_apply_params_binary(sessBin.ptr, hdrBinFrame.data(), hdrBinFrame.size()) == SONY2FUJI_STATUS_OK,
        "sony2fuji_apply_params_binary failed on HDR snapshot", __FILE__, __LINE__);
    require(sony2fuji_apply_params_json(sessJson.ptr, hdrJson.c_str()) == SONY2FUJI_STATUS_OK,
        "sony2fuji_apply_params_json failed on HDR JSON", __FILE__, __LINE__);
    ProcessingVersion pvAfterHdr = ProcessingVersion::Legacy;
    inspectCommitted(sessBin.ptr, nullptr, nullptr, &pvAfterHdr);
    require(pvAfterHdr == ProcessingVersion::BasicV3,
        "HDR binary commit must preserve legacy SDR processingVersion", __FILE__, __LINE__);

    auto execOpts = hdrInit<sony2fuji_hdr_render_options_v1>();
    execOpts.intent = SONY2FUJI_INTENT_FINAL;
    auto diagBin = hdrInit<sony2fuji_hdr_diagnostic_v1>();
    auto diagJson = hdrInit<sony2fuji_hdr_diagnostic_v1>();

    HdrSourcePair src;
    HdrPairGuard outBin, outJson;
    require(sony2fuji_hdr_render_committed(sessBin.ptr, &src.pair, &execOpts, &outBin.value, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_render_json(sessJson.ptr, &src.pair, &execOpts, hdrJson.c_str(), &outJson.value, &diagJson) == SONY2FUJI_STATUS_OK,
        "HDR render_committed vs render_json failed", __FILE__, __LINE__);
    require(outBin.value.hdr.size_bytes == outJson.value.hdr.size_bytes &&
            outBin.value.sdr.size_bytes == outJson.value.sdr.size_bytes &&
            std::memcmp(outBin.value.hdr.data, outJson.value.hdr.data, outBin.value.hdr.size_bytes) == 0 &&
            std::memcmp(outBin.value.sdr.data, outJson.value.sdr.data, outBin.value.sdr.size_bytes) == 0,
        "HDR render_committed must match render_json bit-for-bit", __FILE__, __LINE__);

    auto roi = hdrInit<sony2fuji_hdr_roi_v1>();
    roi.norm_x0 = 0.0; roi.norm_y0 = 0.0; roi.norm_x1 = 1.0; roi.norm_y1 = 1.0;
    auto roiResBin = hdrInit<sony2fuji_hdr_roi_result_v1>();
    auto roiResJson = hdrInit<sony2fuji_hdr_roi_result_v1>();
    outBin.reset(); outJson.reset();
    require(sony2fuji_hdr_render_roi_committed(sessBin.ptr, &src.pair, &execOpts, &roi, &outBin.value, &roiResBin, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_render_roi_json(sessJson.ptr, &src.pair, &execOpts, hdrJson.c_str(), &roi, &outJson.value, &roiResJson, &diagJson) == SONY2FUJI_STATUS_OK,
        "HDR render_roi_committed vs render_roi_json failed", __FILE__, __LINE__);
    require(std::memcmp(&roiResBin, &roiResJson, sizeof(roiResBin)) == 0 &&
            outBin.value.hdr.size_bytes == outJson.value.hdr.size_bytes &&
            std::memcmp(outBin.value.hdr.data, outJson.value.hdr.data, outBin.value.hdr.size_bytes) == 0,
        "HDR render_roi_committed must match render_roi_json bit-for-bit", __FILE__, __LINE__);

    uint32_t wBin = 0, hBin = 0, wJson = 0, hJson = 0;
    require(sony2fuji_hdr_geometry_size_committed(sessBin.ptr, 4000, 3000, &execOpts, &wBin, &hBin, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_geometry_size_json(4000, 3000, &execOpts, hdrJson.c_str(), &wJson, &hJson, &diagJson) == SONY2FUJI_STATUS_OK &&
            wBin == wJson && hBin == hJson && wBin > 0 && hBin > 0,
        "HDR geometry_size_committed must match geometry_size_json", __FILE__, __LINE__);

    auto boundsBin = hdrInit<sony2fuji_hdr_roi_source_bounds_v1>();
    auto boundsJson = hdrInit<sony2fuji_hdr_roi_source_bounds_v1>();
    require(sony2fuji_hdr_roi_source_bounds_committed(sessBin.ptr, 4000, 3000, &execOpts, &roi, &boundsBin, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_roi_source_bounds_json(4000, 3000, &execOpts, hdrJson.c_str(), &roi, &boundsJson, &diagJson) == SONY2FUJI_STATUS_OK &&
            std::memcmp(&boundsBin, &boundsJson, sizeof(boundsBin)) == 0,
        "HDR roi_source_bounds_committed must match roi_source_bounds_json", __FILE__, __LINE__);

    HslProbeGuard probeBin, probeJson;
    require(sony2fuji_hdr_create_hsl_probe_committed(sessBin.ptr, &src.pair, &execOpts, 7, 11, &probeBin.ptr, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_create_hsl_probe_json(sessJson.ptr, &src.pair, &execOpts, hdrJson.c_str(), 7, 11, &probeJson.ptr, &diagJson) == SONY2FUJI_STATUS_OK,
        "HDR create_hsl_probe_committed vs _json failed", __FILE__, __LINE__);
    sony2fuji_hsl_probe_query q{SONY2FUJI_HSL_PROBE_VERSION, sizeof(q), 7, 11, 0.5f, 0.5f};
    sony2fuji_hsl_probe_result prBin{}, prJson{};
    prBin.version = prJson.version = SONY2FUJI_HSL_PROBE_VERSION;
    prBin.struct_size = prJson.struct_size = sizeof(prBin);
    require(sony2fuji_hsl_probe_sample(probeBin.ptr, &q, &prBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hsl_probe_sample(probeJson.ptr, &q, &prJson) == SONY2FUJI_STATUS_OK &&
            std::memcmp(&prBin, &prJson, sizeof(prBin)) == 0,
        "HDR create_hsl_probe_committed must match _json", __FILE__, __LINE__);

    const std::string dngStr = dngPath.string();
    auto decOpts = hdrInit<sony2fuji_hdr_decode_options_v1>();
    decOpts.intent = SONY2FUJI_INTENT_FINAL;
    outBin.reset(); outJson.reset();
    require(sony2fuji_hdr_decode_camera_raw_committed(sessBin.ptr, dngStr.c_str(), &decOpts, &outBin.value, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_decode_camera_raw_json(sessJson.ptr, dngStr.c_str(), &decOpts, hdrJson.c_str(), &outJson.value, &diagJson) == SONY2FUJI_STATUS_OK &&
            outBin.value.hdr.size_bytes == outJson.value.hdr.size_bytes &&
            std::memcmp(outBin.value.hdr.data, outJson.value.hdr.data, outBin.value.hdr.size_bytes) == 0,
        "HDR decode_camera_raw_committed must match _json bit-for-bit", __FILE__, __LINE__);

    outBin.reset(); outJson.reset();
    roiResBin = hdrInit<sony2fuji_hdr_roi_result_v1>();
    roiResJson = hdrInit<sony2fuji_hdr_roi_result_v1>();
    require(sony2fuji_hdr_render_camera_raw_roi_committed(sessBin.ptr, dngStr.c_str(), &execOpts, &roi, &outBin.value, &roiResBin, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_render_camera_raw_roi_json(sessJson.ptr, dngStr.c_str(), &execOpts, hdrJson.c_str(), &roi, &outJson.value, &roiResJson, &diagJson) == SONY2FUJI_STATUS_OK,
        "HDR render_camera_raw_roi_committed vs _json failed", __FILE__, __LINE__);
    require(std::memcmp(&roiResBin, &roiResJson, sizeof(roiResBin)) == 0 &&
            outBin.value.hdr.size_bytes == outJson.value.hdr.size_bytes &&
            std::memcmp(outBin.value.hdr.data, outJson.value.hdr.data, outBin.value.hdr.size_bytes) == 0,
        "HDR render_camera_raw_roi_committed must match _json bit-for-bit", __FILE__, __LINE__);

    const fs::path hdrJpeg = tempDir / "hdr_sample.jpg";
    HdrPairGuard exportSrc;
    {
        SessionGuard exportSess;
        require(sony2fuji_hdr_render_json(exportSess.ptr, &src.pair, &execOpts, nullptr, &exportSrc.value, &diagBin) == SONY2FUJI_STATUS_OK,
            "failed to prepare owned HDR pair for JPEG export", __FILE__, __LINE__);
    }
    auto exportCfg = hdrInit<sony2fuji_hdr_export_config_v1>();
    exportCfg.jpeg_quality = 95;
    exportCfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
    exportCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    require(sony2fuji_hdr_export_jpeg(&exportSrc.value, &exportCfg, hdrJpeg.string().c_str(), &diagBin) == SONY2FUJI_STATUS_OK,
        "failed to export sample HDR JPEG for file ROI test", __FILE__, __LINE__);
    outBin.reset(); outJson.reset();
    roiResBin = hdrInit<sony2fuji_hdr_roi_result_v1>();
    roiResJson = hdrInit<sony2fuji_hdr_roi_result_v1>();
    require(sony2fuji_hdr_render_file_roi_committed(sessBin.ptr, hdrJpeg.string().c_str(), &execOpts, &roi, &outBin.value, &roiResBin, &diagBin) == SONY2FUJI_STATUS_OK &&
            sony2fuji_hdr_render_file_roi_json(sessJson.ptr, hdrJpeg.string().c_str(), &execOpts, hdrJson.c_str(), &roi, &outJson.value, &roiResJson, &diagJson) == SONY2FUJI_STATUS_OK,
        "HDR render_file_roi_committed vs _json failed", __FILE__, __LINE__);
    require(std::memcmp(&roiResBin, &roiResJson, sizeof(roiResBin)) == 0 &&
            outBin.value.hdr.size_bytes == outJson.value.hdr.size_bytes &&
            std::memcmp(outBin.value.hdr.data, outJson.value.hdr.data, outBin.value.hdr.size_bytes) == 0,
        "HDR render_file_roi_committed must match _json bit-for-bit", __FILE__, __LINE__);
}

void testHdrJsonUnificationCrossModeAndGpuForce(const fs::path& dngPath) {
    using namespace sony2fuji;

    HdrSourcePair src;
    auto execOpts = hdrInit<sony2fuji_hdr_render_options_v1>();
    auto decOpts = hdrInit<sony2fuji_hdr_decode_options_v1>();
    decOpts.intent = SONY2FUJI_INTENT_FINAL;
    auto roi = hdrInit<sony2fuji_hdr_roi_v1>();
    roi.norm_x1 = 1.0; roi.norm_y1 = 1.0;
    auto diag = hdrInit<sony2fuji_hdr_diagnostic_v1>();
    const std::string dngStr = dngPath.string();

    {
        SessionGuard fresh;
        HdrPairGuard out;
        require(sony2fuji_hdr_render_json(fresh.ptr, &src.pair, &execOpts, nullptr, &out.value, &diag) == SONY2FUJI_STATUS_OK,
            "hdr_render_json(nullptr) on uncommitted session should fall back to default HDR state", __FILE__, __LINE__);
        out.reset();
        bool hasFresh = false;
        inspectCommitted(fresh.ptr, &hasFresh);
        require(!hasFresh,
            "hdr_render_json(nullptr) must not mutate uncommitted state", __FILE__, __LINE__);
        require(sony2fuji_hdr_render_committed(fresh.ptr, &src.pair, &execOpts, &out.value, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                diag.reason == SONY2FUJI_HDR_REASON_NOT_HDR,
            "hdr_render_committed on uncommitted session must return NOT_HDR", __FILE__, __LINE__);

        const std::string hdrLiftJson = Json({
            {"schema_version", 19},
            {"processing", {{"family", "rawlab_hdr"}, {"version", 10}, {"quality", "standard"}}},
            {"edits", {{"exposure", {{"ev", 1.1}}}}}
        }).dump();
        HdrPairGuard outExplicit, outNullJson, outCommitted;
        require(sony2fuji_hdr_render_json(fresh.ptr, &src.pair, &execOpts, hdrLiftJson.c_str(), &outExplicit.value, &diag) == SONY2FUJI_STATUS_OK,
            "hdr_render_json with explicit JSON failed", __FILE__, __LINE__);
        uint64_t freshRev = 0;
        inspectCommitted(fresh.ptr, &hasFresh, &freshRev);
        require(hasFresh && freshRev == 1,
            "hdr_render_json(non-null) must commit HDR state into session", __FILE__, __LINE__);
        require(sony2fuji_hdr_render_json(fresh.ptr, &src.pair, &execOpts, nullptr, &outNullJson.value, &diag) == SONY2FUJI_STATUS_OK &&
                sony2fuji_hdr_render_committed(fresh.ptr, &src.pair, &execOpts, &outCommitted.value, &diag) == SONY2FUJI_STATUS_OK,
            "subsequent nullptr / committed HDR renders failed", __FILE__, __LINE__);
        require(std::memcmp(outExplicit.value.hdr.data, outNullJson.value.hdr.data, outExplicit.value.hdr.size_bytes) == 0 &&
                std::memcmp(outExplicit.value.hdr.data, outCommitted.value.hdr.data, outExplicit.value.hdr.size_bytes) == 0,
            "hdr_render_json(nullptr) and hdr_render_committed must match previously committed HDR JSON", __FILE__, __LINE__);
    }

    {
        SessionGuard sdrSess;
        tlv::FrameBuilder b(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, 0.3f);
        const auto frame = b.build();
        require(sony2fuji_apply_params_binary(sdrSess.ptr, frame.data(), frame.size()) == SONY2FUJI_STATUS_OK,
            "commit SDR binary failed", __FILE__, __LINE__);

        HdrPairGuard out;
        auto roiRes = hdrInit<sony2fuji_hdr_roi_result_v1>();
        auto bounds = hdrInit<sony2fuji_hdr_roi_source_bounds_v1>();
        uint32_t w = 0, h = 0;
        HslProbeGuard probe;

        auto expectNotHdr = [&](sony2fuji_status st, const char* label) {
            require(st == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                    diag.reason == SONY2FUJI_HDR_REASON_NOT_HDR &&
                    diag.field == SONY2FUJI_HDR_FIELD_SESSION,
                (std::string(label) + " must fail with NOT_HDR on SDR committed session").c_str(), __FILE__, __LINE__);
        };
        expectNotHdr(sony2fuji_hdr_render_json(sdrSess.ptr, &src.pair, &execOpts, nullptr, &out.value, &diag), "render_json(nullptr)");
        expectNotHdr(sony2fuji_hdr_render_committed(sdrSess.ptr, &src.pair, &execOpts, &out.value, &diag), "render_committed");
        expectNotHdr(sony2fuji_hdr_render_roi_committed(sdrSess.ptr, &src.pair, &execOpts, &roi, &out.value, &roiRes, &diag), "render_roi_committed");
        expectNotHdr(sony2fuji_hdr_render_camera_raw_roi_committed(sdrSess.ptr, dngStr.c_str(), &execOpts, &roi, &out.value, &roiRes, &diag), "render_camera_raw_roi_committed");
        expectNotHdr(sony2fuji_hdr_render_file_roi_committed(sdrSess.ptr, dngStr.c_str(), &execOpts, &roi, &out.value, &roiRes, &diag), "render_file_roi_committed");
        expectNotHdr(sony2fuji_hdr_decode_camera_raw_committed(sdrSess.ptr, dngStr.c_str(), &decOpts, &out.value, &diag), "decode_camera_raw_committed");
        expectNotHdr(sony2fuji_hdr_geometry_size_committed(sdrSess.ptr, 100, 100, &execOpts, &w, &h, &diag), "geometry_size_committed");
        expectNotHdr(sony2fuji_hdr_roi_source_bounds_committed(sdrSess.ptr, 100, 100, &execOpts, &roi, &bounds, &diag), "roi_source_bounds_committed");
        expectNotHdr(sony2fuji_hdr_create_hsl_probe_committed(sdrSess.ptr, &src.pair, &execOpts, 1, 1, &probe.ptr, &diag), "create_hsl_probe_committed");
    }

    {
        SessionGuard hdrGpuForce(SONY2FUJI_GPU_FORCE);
        tlv::FrameBuilder b(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        b.addF32(tlv::Tag::ExposureEv, 0.5f);
        const auto frame = b.build();
        require(sony2fuji_apply_params_binary(hdrGpuForce.ptr, frame.data(), frame.size()) == SONY2FUJI_STATUS_OK,
            "commit HDR binary on GPU_FORCE session failed", __FILE__, __LINE__);

        sony2fuji_render_options_v1 sdrOpts{};
        sdrOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        sdrOpts.struct_size = sizeof(sdrOpts);
        sdrOpts.input_type = SONY2FUJI_INPUT_RAW;
        sdrOpts.input_path = dngStr.c_str();
        sdrOpts.intent = SONY2FUJI_INTENT_FINAL;
        sdrOpts.size_mode = SONY2FUJI_SIZE_NATIVE;
        sdrOpts.output_target = SONY2FUJI_TARGET_BUFFER;
        sdrOpts.output_format = SONY2FUJI_OUTPUT_RGBA8;
        BufferGuard sdrBuf;
        HslProbeGuard sdrProbe;
        require(sony2fuji_session_render_committed(hdrGpuForce.ptr, &sdrOpts, &sdrBuf.value, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                sony2fuji_session_render(hdrGpuForce.ptr, &sdrOpts, nullptr, &sdrBuf.value, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                sony2fuji_session_create_hsl_probe_committed(hdrGpuForce.ptr, &sdrOpts, 1, 1, &sdrProbe.ptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "SDR committed render/probe must reject committed HDR state", __FILE__, __LINE__);

        HdrPairGuard out;
        auto roiRes = hdrInit<sony2fuji_hdr_roi_result_v1>();
        auto bounds = hdrInit<sony2fuji_hdr_roi_source_bounds_v1>();
        uint32_t w = 0, h = 0;
        HslProbeGuard hdrProbe;

        auto expectGpuUnsupported = [&](sony2fuji_status st, const char* label) {
            require(st == SONY2FUJI_STATUS_UNSUPPORTED &&
                    diag.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU,
                (std::string(label) + " must reject SONY2FUJI_GPU_FORCE with UNSUPPORTED_GPU").c_str(), __FILE__, __LINE__);
        };
        if (sony2fuji::hdr::hdrGpuAvailable()) {
            HdrPairGuard gpuOut;
            require(sony2fuji_hdr_render_committed(hdrGpuForce.ptr, &src.pair, &execOpts, &gpuOut.value, &diag) == SONY2FUJI_STATUS_OK &&
                    sony2fuji_session_get_last_backend(hdrGpuForce.ptr) != SONY2FUJI_BACKEND_CPU,
                "render_committed must execute on GPU under SONY2FUJI_GPU_FORCE when HDR GPU backend is available", __FILE__, __LINE__);
        } else {
            expectGpuUnsupported(sony2fuji_hdr_render_committed(hdrGpuForce.ptr, &src.pair, &execOpts, &out.value, &diag), "render_committed");
        }
        expectGpuUnsupported(sony2fuji_hdr_render_roi_committed(hdrGpuForce.ptr, &src.pair, &execOpts, &roi, &out.value, &roiRes, &diag), "render_roi_committed");
        expectGpuUnsupported(sony2fuji_hdr_render_camera_raw_roi_committed(hdrGpuForce.ptr, dngStr.c_str(), &execOpts, &roi, &out.value, &roiRes, &diag), "render_camera_raw_roi_committed");
        expectGpuUnsupported(sony2fuji_hdr_render_file_roi_committed(hdrGpuForce.ptr, dngStr.c_str(), &execOpts, &roi, &out.value, &roiRes, &diag), "render_file_roi_committed");
        expectGpuUnsupported(sony2fuji_hdr_decode_camera_raw_committed(hdrGpuForce.ptr, dngStr.c_str(), &decOpts, &out.value, &diag), "decode_camera_raw_committed");
        expectGpuUnsupported(sony2fuji_hdr_geometry_size_committed(hdrGpuForce.ptr, 100, 100, &execOpts, &w, &h, &diag), "geometry_size_committed");
        expectGpuUnsupported(sony2fuji_hdr_roi_source_bounds_committed(hdrGpuForce.ptr, 100, 100, &execOpts, &roi, &bounds, &diag), "roi_source_bounds_committed");
        expectGpuUnsupported(sony2fuji_hdr_create_hsl_probe_committed(hdrGpuForce.ptr, &src.pair, &execOpts, 1, 1, &hdrProbe.ptr, &diag), "create_hsl_probe_committed");
    }
}

void testIncrementalPatchesSnapshotResetAndRoiCache(const fs::path& dngPath) {
    using namespace sony2fuji;

    {
        SessionGuard s;
        tlv::FrameBuilder snap1(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        snap1.addF32(tlv::Tag::ExposureEv, 0.5f);
        snap1.addF32(tlv::Tag::Contrast, 1.4f);
        snap1.addF32(tlv::Tag::WbTempKelvin, 5200.0f);
        snap1.addU32(tlv::Tag::WbMode, 3u);
        snap1.addWavelet({true, 15.0f, 30.0f, 40.0f, ProcessingVersion::C5V2});
        const auto f1 = snap1.build();
        require(sony2fuji_apply_params_binary(s.ptr, f1.data(), f1.size()) == SONY2FUJI_STATUS_OK,
            "initial SDR snapshot failed", __FILE__, __LINE__);

        tlv::FrameBuilder p1(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        p1.addF32(tlv::Tag::ExposureEv, 1.25f);
        p1.addF32(tlv::Tag::HslHueRed, 18.0f);
        p1.addNull(tlv::Tag::WbTempKelvin, tlv::ValueType::F32);
        p1.addNull(tlv::Tag::WaveletDenoise, tlv::ValueType::Blob);
        const auto f2 = p1.build();
        require(sony2fuji_apply_params_binary(s.ptr, f2.data(), f2.size()) == SONY2FUJI_STATUS_OK,
            "incremental SDR patch failed", __FILE__, __LINE__);

        bool hasSt = false;
        uint64_t revSt = 0;
        auto st = inspectCommitted(s.ptr, &hasSt, &revSt);
        require(hasSt &&
                st.exposureEv == 1.25f &&
                st.contrast == 1.4f &&
                st.hsl.hue[0] == 18.0f &&
                st.temperatureKelvin == 6500.0f &&
                !st.wavelet.enabled &&
                revSt == 2,
            "incremental SDR patch did not accumulate/nullify fields properly", __FILE__, __LINE__);

        tlv::FrameBuilder snapReset(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        snapReset.addF32(tlv::Tag::ExposureEv, -0.5f);
        const auto f3 = snapReset.build();
        require(sony2fuji_apply_params_binary(s.ptr, f3.data(), f3.size()) == SONY2FUJI_STATUS_OK,
            "snapshot reset failed", __FILE__, __LINE__);
        st = inspectCommitted(s.ptr, &hasSt, &revSt);
        require(hasSt &&
                st.exposureEv == -0.5f &&
                st.contrast == 1.0f &&
                st.hsl.hue[0] == 0.0f &&
                revSt == 3,
            "FullSnapshot failed to reset previously patched fields to defaults", __FILE__, __LINE__);
    }

    {
        SessionGuard s;
        tlv::FrameBuilder initHdr(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        initHdr.addU32(tlv::Tag::HdrProcessingVersion, 10u);
        initHdr.addBool(tlv::Tag::HdrCamDevPresent, true);
        initHdr.addU32(tlv::Tag::HdrCamDevWbMode, SONY2FUJI_HDR_CAMERA_WB_AS_SHOT);
        const auto fInit = initHdr.build();
        require(sony2fuji_apply_params_binary(s.ptr, fInit.data(), fInit.size()) == SONY2FUJI_STATUS_OK,
            "initial HDR snapshot failed", __FILE__, __LINE__);

        auto execOpts = hdrInit<sony2fuji_hdr_render_options_v1>();
        execOpts.intent = SONY2FUJI_INTENT_FINAL;
        auto roi = hdrInit<sony2fuji_hdr_roi_v1>();
        roi.norm_x1 = 1.0; roi.norm_y1 = 1.0;
        auto diag = hdrInit<sony2fuji_hdr_diagnostic_v1>();
        const std::string dngStr = dngPath.string();

        HdrPairGuard out0;
        require(sony2fuji_hdr_render_camera_raw_roi_committed(s.ptr, dngStr.c_str(), &execOpts, &roi, &out0.value, nullptr, &diag) == SONY2FUJI_STATUS_OK,
            "initial camera raw ROI render failed", __FILE__, __LINE__);
        const void* cachedPixelsPtr = inspectRoiCachePixels(s.ptr);
        require(cachedPixelsPtr != nullptr, "hdrRoiCache was not populated", __FILE__, __LINE__);

        const float evSteps[] = {0.8f, 1.5f, -0.4f};
        HdrPairGuard prevOut;
        for (float ev : evSteps) {
            tlv::FrameBuilder patch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
            patch.addF32(tlv::Tag::ExposureEv, ev);
            patch.addF32(tlv::Tag::Shadows, 0.2f);
            const auto pBytes = patch.build();
            require(sony2fuji_apply_params_binary(s.ptr, pBytes.data(), pBytes.size()) == SONY2FUJI_STATUS_OK,
                "HDR slider incremental patch failed", __FILE__, __LINE__);

            HdrPairGuard outPatch;
            require(sony2fuji_hdr_render_camera_raw_roi_committed(s.ptr, dngStr.c_str(), &execOpts, &roi, &outPatch.value, nullptr, &diag) == SONY2FUJI_STATUS_OK,
                "post-patch camera raw ROI render failed", __FILE__, __LINE__);
            require(inspectRoiCachePixels(s.ptr) == cachedPixelsPtr,
                "hdrRoiCache cameraRaw decode buffer must be reused across post-dev slider patches", __FILE__, __LINE__);
            if (prevOut.value.hdr.data) {
                require(std::memcmp(prevOut.value.hdr.data, outPatch.value.hdr.data, outPatch.value.hdr.size_bytes) != 0,
                    "HDR exposure slider patch had no effect on rendered output", __FILE__, __LINE__);
            }
            prevOut.reset();
            prevOut.value = outPatch.value;
            outPatch.value = hdrInit<sony2fuji_hdr_image_pair_v1>();
        }

        tlv::FrameBuilder camPatch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        camPatch.addU32(tlv::Tag::HdrCamDevWbMode, SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE);
        camPatch.addF32(tlv::Tag::HdrCamDevTemperature, 4800.0f);
        camPatch.addF32(tlv::Tag::HdrCamDevTint, 15.0f);
        const auto fCam = camPatch.build();
        require(sony2fuji_apply_params_binary(s.ptr, fCam.data(), fCam.size()) == SONY2FUJI_STATUS_OK,
            "HDR CameraDevelopment incremental patch failed", __FILE__, __LINE__);

        HdrPairGuard outCam;
        require(sony2fuji_hdr_render_camera_raw_roi_committed(s.ptr, dngStr.c_str(), &execOpts, &roi, &outCam.value, nullptr, &diag) == SONY2FUJI_STATUS_OK,
            "post-CameraDev camera raw ROI render failed", __FILE__, __LINE__);
        uint32_t camWb = 0;
        float camTemp = 0.0f, camTint = 0.0f;
        inspectRoiCachePixels(s.ptr, &camWb, &camTemp, &camTint);
        require(camWb == SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE &&
                camTemp == 4800.0f &&
                camTint == 15.0f &&
                std::memcmp(prevOut.value.hdr.data, outCam.value.hdr.data, outCam.value.hdr.size_bytes) != 0,
            "CameraDevelopment change must invalidate cameraRaw ROI cache and re-decode", __FILE__, __LINE__);
    }
}

void testTransactionalRollbackAndMalformedFrames() {
    using namespace sony2fuji;

    SessionGuard s;
    tlv::FrameBuilder baseline(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
    baseline.addF32(tlv::Tag::ExposureEv, 0.42f);
    baseline.addF32(tlv::Tag::Saturation, 1.25f);
    const auto baseBytes = baseline.build();
    require(sony2fuji_apply_params_binary(s.ptr, baseBytes.data(), baseBytes.size()) == SONY2FUJI_STATUS_OK,
        "baseline binary commit failed", __FILE__, __LINE__);

    uint64_t expectedRev = 0;
    inspectCommitted(s.ptr, nullptr, &expectedRev);
    auto expectRollback = [&](const std::vector<uint8_t>& frame, const char* label) {
        const auto st = sony2fuji_apply_params_binary(
            s.ptr, frame.empty() ? nullptr : frame.data(), frame.size());
        bool hasCur = false;
        uint64_t revCur = 0;
        const auto cur = inspectCommitted(s.ptr, &hasCur, &revCur);
        require(st == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                revCur == expectedRev &&
                hasCur &&
                !cur.isHdr && cur.exposureEv == 0.42f && cur.saturation == 1.25f,
            (std::string("failed to rollback invalid frame: ") + label).c_str(), __FILE__, __LINE__);
    };

    expectRollback({}, "empty frame");
    expectRollback({'R', 'F', 'B', '1', 1, 0, 0, 0}, "short header");

    {
        auto badMagic = baseBytes;
        badMagic[3] = '2';
        expectRollback(badMagic, "bad magic");
    }
    {
        auto badVer = baseBytes;
        badVer[4] = 2;
        expectRollback(badVer, "bad wire_version");
    }
    {
        auto badFlags = baseBytes;
        badFlags[6] = 0x08;
        expectRollback(badFlags, "reserved mode_flags bit set");
    }
    {
        auto trailing = baseBytes;
        trailing.push_back(0);
        expectRollback(trailing, "trailing bytes / length mismatch");
    }
    {
        auto truncated = baseBytes;
        truncated.pop_back();
        expectRollback(truncated, "truncated payload");
    }
    {
        auto badRecCount = baseBytes;
        badRecCount[8] += 1;
        expectRollback(badRecCount, "record_count mismatch");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, 1.0f);
        b.addF32(tlv::Tag::ExposureEv, 2.0f);
        expectRollback(b.build(), "duplicate tag");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addHslAll(HslOptions{});
        b.addF32(tlv::Tag::HslHueRed, 10.0f);
        expectRollback(b.build(), "HslAll + individual HSL conflict");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addRawRecord(0x7FFF, static_cast<uint8_t>(tlv::ValueType::F32), 0, &expectedRev, 4);
        expectRollback(b.build(), "unknown tag");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        const uint32_t dummy = 1;
        b.addRawRecord(static_cast<uint16_t>(tlv::Tag::ExposureEv),
                       static_cast<uint8_t>(tlv::ValueType::U32), 0, &dummy, 4);
        expectRollback(b.build(), "wrong value_type");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addNull(tlv::Tag::ExposureEv, tlv::ValueType::F32);
        expectRollback(b.build(), "IS_NULL on non-nullable tag");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        const float tmp = 6500.0f;
        b.addRawRecord(static_cast<uint16_t>(tlv::Tag::WbTempKelvin),
                       static_cast<uint8_t>(tlv::ValueType::F32), tlv::kFlagIsNull, &tmp, 4);
        expectRollback(b.build(), "IS_NULL with nonzero value_len");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, std::numeric_limits<float>::quiet_NaN());
        expectRollback(b.build(), "NaN exposure");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        const std::string nulStr("foo\0bar", 7);
        b.addUtf8(tlv::Tag::LookPath, nulStr);
        expectRollback(b.build(), "embedded NUL in UTF8 string");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        const std::string badUtf8("\xFF\xFE");
        b.addUtf8(tlv::Tag::LookPath, badUtf8);
        expectRollback(b.build(), "invalid UTF8 sequence");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, 25.0f);
        expectRollback(b.build(), "out-of-range exposure");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, 1.8f);
        ToneCurveConfig c;
        setCurve(c, {{0.0, 0.0}, {1.0, 1.0}});
        b.addToneCurve(tlv::Tag::ToneCurveMaster, c);
        b.addF32(tlv::Tag::SCurve, 0.5f);
        expectRollback(b.build(), "holistic custom tone curve + sCurve conflict");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::HdrPeakLimitEv, 2.0f);
        expectRollback(b.build(), "HDR tag inside SDR frame");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        b.addBool(tlv::Tag::MasterRecipeActive, true);
        expectRollback(b.build(), "SDR-only tag inside HDR frame");
    }
    {
        SessionGuard hdrSess;
        tlv::FrameBuilder hdrInitFrame(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        hdrInitFrame.addF32(tlv::Tag::ExposureEv, 0.25f);
        const auto initBytes = hdrInitFrame.build();
        require(sony2fuji_apply_params_binary(hdrSess.ptr, initBytes.data(), initBytes.size()) == SONY2FUJI_STATUS_OK,
            "baseline HDR binary commit failed", __FILE__, __LINE__);

        auto expectHdrRollback = [&](const std::vector<uint8_t>& frame, const char* label) {
            const auto st = sony2fuji_apply_params_binary(hdrSess.ptr, frame.data(), frame.size());
            bool hasCur = false;
            uint64_t revCur = 0;
            const auto cur = inspectCommitted(hdrSess.ptr, &hasCur, &revCur);
            require(st == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                    hasCur && cur.isHdr && revCur == 1 && cur.exposureEv == 0.25f,
                (std::string("HDR frame must reject SDR-only grain tag with rollback: ") + label).c_str(),
                __FILE__, __LINE__);
        };

        tlv::FrameBuilder snapTc(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        snapTc.addU32(tlv::Tag::GrainToneCurve, 1u);
        expectHdrRollback(snapTc.build(), "FullSnapshot GrainToneCurve");

        tlv::FrameBuilder patchTc(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        patchTc.addF32(tlv::Tag::ExposureEv, 0.9f);
        patchTc.addU32(tlv::Tag::GrainToneCurve, 1u);
        expectHdrRollback(patchTc.build(), "IncrementalPatch GrainToneCurve");

        tlv::FrameBuilder snapFp(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        snapFp.addU32(tlv::Tag::GrainFormatPreset, 1u);
        expectHdrRollback(snapFp.build(), "FullSnapshot GrainFormatPreset");

        tlv::FrameBuilder patchFp(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        patchFp.addF32(tlv::Tag::ExposureEv, 0.9f);
        patchFp.addU32(tlv::Tag::GrainFormatPreset, 2u);
        expectHdrRollback(patchFp.build(), "IncrementalPatch GrainFormatPreset");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        b.addF32(tlv::Tag::ExposureEv, 1.0f);
        expectRollback(b.build(), "HDR IncrementalPatch onto committed SDR session");
    }
    {
        SessionGuard fresh;
        tlv::FrameBuilder badPatch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        badPatch.addF32(tlv::Tag::ExposureEv, 25.0f);
        const auto badSt = sony2fuji_apply_params_binary(fresh.ptr, badPatch.build().data(), badPatch.build().size());
        bool hasFresh = false;
        uint64_t revFresh = 0;
        inspectCommitted(fresh.ptr, &hasFresh, &revFresh);
        require(badSt == SONY2FUJI_STATUS_INVALID_ARGUMENT && !hasFresh && revFresh == 0,
            "invalid IncrementalPatch on uncommitted session must fail and stay uncommitted", __FILE__, __LINE__);

        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, 1.0f);
        const auto st = sony2fuji_apply_params_binary(fresh.ptr, b.build().data(), b.build().size());
        const auto cur = inspectCommitted(fresh.ptr, &hasFresh, &revFresh);
        require(st == SONY2FUJI_STATUS_OK && hasFresh && revFresh == 1 && !cur.isHdr && cur.exposureEv == 1.0f,
            "valid IncrementalPatch on uncommitted session must initialize from canonical defaults", __FILE__, __LINE__);
    }
    {
        const auto st = sony2fuji_apply_params_json(s.ptr, "{bad json");
        uint64_t revCur = 0;
        inspectCommitted(s.ptr, nullptr, &revCur);
        require(st == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                revCur == expectedRev,
            "sony2fuji_apply_params_json must rollback on malformed JSON", __FILE__, __LINE__);
    }
    {
        SessionGuard v5Sess;
        CanonicalEditState v5State;
        v5State.isHdr = false;
        v5State.schemaVersion = 27;
        v5State.processingVersion = ProcessingVersion::BasicV5;
        v5State.wavelet.processingVersion = ProcessingVersion::BasicV5;
        v5State.rawDetail = false;
        v5State.captureSharpening.enabled = false;
        const auto encoded = tlv::encodeFullSnapshot(v5State);
        CanonicalEditState emptyState, decoded;
        tlv::FrameOp decodedOp = tlv::FrameOp::FullSnapshot;
        std::string decodeErr;
        require(tlv::decodeEditStateBinaryFrame(
                    encoded.data(), encoded.size(), false, emptyState, decoded, decodedOp, &decodeErr) &&
                decoded.processingVersion == ProcessingVersion::BasicV5 && !decoded.rawDetail,
            "TLV must roundtrip ProcessingVersion::BasicV5 with v4 front-end raw_detail", __FILE__, __LINE__);
        require(sony2fuji_apply_params_binary(v5Sess.ptr, encoded.data(), encoded.size()) == SONY2FUJI_STATUS_OK,
            "sony2fuji_apply_params_binary must accept BasicV5", __FILE__, __LINE__);
        ProcessingVersion committedPv = ProcessingVersion::Legacy;
        const auto committed = inspectCommitted(v5Sess.ptr, nullptr, nullptr, &committedPv);
        require(committed.processingVersion == ProcessingVersion::BasicV5 &&
                committedPv == ProcessingVersion::BasicV5,
            "BasicV5 must survive binary commit without clamping to 4", __FILE__, __LINE__);

        tlv::FrameBuilder badV6(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        badV6.addU32(tlv::Tag::ProcessingVersion, 6u);
        const auto v6Bytes = badV6.build();
        require(sony2fuji_apply_params_binary(v5Sess.ptr, v6Bytes.data(), v6Bytes.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "ProcessingVersion 6 must be rejected by binary TLV", __FILE__, __LINE__);
        const auto afterV6 = inspectCommitted(v5Sess.ptr, nullptr, nullptr, &committedPv);
        require(afterV6.processingVersion == ProcessingVersion::BasicV5 &&
                committedPv == ProcessingVersion::BasicV5,
            "Rejected version 6 must keep committed BasicV5 intact", __FILE__, __LINE__);
    }
}

}

TEST_MAIN(
    TempDir dir;
    const fs::path dngPath = dir.path / "synthetic_cal.dng";
    writeSyntheticDng(dngPath);
    testSdrSnapshotParity(dngPath);
    testHdrSnapshotAndCommittedEntrypointsParity(dir.path, dngPath);
    testHdrJsonUnificationCrossModeAndGpuForce(dngPath);
    testIncrementalPatchesSnapshotResetAndRoiCache(dngPath);
    testTransactionalRollbackAndMalformedFrames();
)
