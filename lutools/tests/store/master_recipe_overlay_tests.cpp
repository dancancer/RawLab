#include "domain/recipe/adjustment_transfer.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/master_recipe_overlay.h"
#include "domain/recipe/params_binary_tlv.h"
#include "domain/store/batch_journal.h"
#include "sony2fuji/gui_store.h"
#include "nlohmann/json.hpp"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace sony2fuji;

namespace {

void require(bool cond, const char* msg, const char* file, int line) {
    if (!cond) {
        std::cerr << file << ":" << line << ": FAILED: " << msg << "\n";
        std::exit(1);
    }
}

struct SessionGuard {
    sony2fuji_session* ptr = nullptr;
    SessionGuard() {
        require(sony2fuji_session_create(&ptr) == SONY2FUJI_STATUS_OK && ptr != nullptr,
            "create session", __FILE__, __LINE__);
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        require(sony2fuji_session_set_gpu_config(ptr, &gpu) == SONY2FUJI_STATUS_OK,
            "disable gpu for deterministic overlay test", __FILE__, __LINE__);
    }
    ~SessionGuard() { sony2fuji_session_destroy(ptr); }
};

struct BufferGuard {
    sony2fuji_buffer value{};
    ~BufferGuard() { sony2fuji_release_buffer(&value); }
};

struct TempDir {
    fs::path path;
    TempDir()
        : path(fs::temp_directory_path() /
               ("rawlab-overlay-v6-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        require(fs::create_directories(path), "create temp dir", __FILE__, __LINE__);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::vector<uint8_t> bufferBytes(const sony2fuji_buffer& buf) {
    if (!buf.data || buf.size_bytes == 0) return {};
    const auto* p = static_cast<const uint8_t*>(buf.data);
    return std::vector<uint8_t>(p, p + buf.size_bytes);
}

void writeU16LE(std::vector<uint8_t>& dst, size_t offset, uint16_t v) {
    dst[offset] = static_cast<uint8_t>(v & 0xffu);
    dst[offset + 1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
}

void writeU32LE(std::vector<uint8_t>& dst, size_t offset, uint32_t v) {
    dst[offset] = static_cast<uint8_t>(v & 0xffu);
    dst[offset + 1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
    dst[offset + 2] = static_cast<uint8_t>((v >> 16u) & 0xffu);
    dst[offset + 3] = static_cast<uint8_t>((v >> 24u) & 0xffu);
}

void writeSyntheticCalibratedDng(const fs::path& path) {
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
            const uint16_t base = static_cast<uint16_t>(450 + ((x * 3 + y * 5) & 63) * 35);
            const uint16_t chBias = ((y & 1) == 0 && (x & 1) == 0) ? 140u : (((y & 1) == 1 && (x & 1) == 1) ? 40u : 90u);
            writeU16LE(rawBytes, (static_cast<size_t>(y) * rawW + x) * 2, static_cast<uint16_t>(base + chBias));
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
    require(static_cast<bool>(out), "open temp dng", __FILE__, __LINE__);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    require(static_cast<bool>(out), "write temp dng", __FILE__, __LINE__);
}

std::vector<uint8_t> renderRawState(sony2fuji_session* sess, const std::string& rawPath, const Json& doc) {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.input_path = rawPath.c_str();
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    BufferGuard buf;
    const std::string text = doc.dump();
    require(sony2fuji_session_render(sess, &opts, text.c_str(), &buf.value, nullptr) == SONY2FUJI_STATUS_OK,
        "renderRawState failed", __FILE__, __LINE__);
    return bufferBytes(buf.value);
}

std::vector<uint8_t> renderRasterState(
    sony2fuji_session* sess,
    const std::vector<uint8_t>& rgba,
    uint32_t w,
    uint32_t h,
    const Json& doc
) {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    opts.input_pixels = rgba.data();
    opts.input_width = w;
    opts.input_height = h;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.input_is_linear = 0;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    BufferGuard buf;
    const std::string text = doc.dump();
    require(sony2fuji_session_render(sess, &opts, text.c_str(), &buf.value, nullptr) == SONY2FUJI_STATUS_OK,
        "renderRasterState failed", __FILE__, __LINE__);
    return bufferBytes(buf.value);
}

void testRawCameraAutoCustomWbAndStrengths(const TempDir& dir) {
    const fs::path dngPath = dir.path / "overlay_cal.dng";
    writeSyntheticCalibratedDng(dngPath);
    const std::string rawStr = dngPath.u8string();
    SessionGuard sess;

    sony2fuji_recipe_wb_request wbReq{};
    wbReq.version = SONY2FUJI_RECIPE_WB_REQUEST_VERSION;
    wbReq.struct_size = sizeof(wbReq);
    wbReq.input_path = rawStr.c_str();
    wbReq.processing_version = SONY2FUJI_PROCESSING_BASIC_V5;
    wbReq.x3f_mode = SONY2FUJI_X3F_LEGACY;
    wbReq.exposure_mode = SONY2FUJI_EXPOSURE_PREVIEW;
    wbReq.recipe_active = 1;
    wbReq.recipe_strength = 1.0f;
    wbReq.custom_wb = 0;
    wbReq.temperature = 6500.0f;
    wbReq.tint = 10.0f;
    sony2fuji_recipe_wb_result wbRes{};
    require(sony2fuji_session_resolve_recipe_wb(sess.ptr, &wbReq, &wbRes) == SONY2FUJI_STATUS_OK &&
            wbRes.camera_calibrated == 1,
        "resolve camera WB failed", __FILE__, __LINE__);

    const auto makeRawDoc = [&](const Json& wb, double ev, double hl, double sh, const Json* mr) {
        Json edits = {
            {"exposure", {{"mode", "preview"}, {"ev", ev}, {"brightness", 1.0}}},
            {"white_balance", wb},
            {"tone", {{"contrast", 1.0}, {"saturation", 1.0}, {"highlights", hl}, {"shadows", sh}, {"s_curve", 0.0}}},
        };
        if (mr) edits["master_recipe"] = *mr;
        return Json{
            {"schema_version", 25},
            {"processing", {{"family", "rawlab"}, {"version", 5}, {"quality", "standard"}}},
            {"input", {{"path", rawStr}, {"type", "raw"}}},
            {"edits", std::move(edits)},
        };
    };

    const auto makeOverlay = [&](double strength, double expD, double hlD, double shD, double tintD) {
        return Json{
            {"active", true},
            {"strength", strength},
            {"custom_wb", false},
            {"temperature_kelvin", 6500.0},
            {"tint", 0.0},
            {"uncalibrated_fallback", "error"},
            {"stacks_base", true},
            {"exposure_delta_ev", expD},
            {"highlights_delta", hlD},
            {"shadows_delta", shD},
            {"tint_delta", tintD},
        };
    };

    // 1. RAW Camera WB: 0% == pure base; 100% and 200% match stacked base + delta * strength
    const Json camWb = {{"mode", "camera"}};
    const auto pureCamBase = renderRawState(sess.ptr, rawStr, makeRawDoc(camWb, 0.35, 0.15, 0.10, nullptr));
    const Json ov0 = makeOverlay(0.0, 0.25, 0.30, 0.20, 12.0);
    const Json ov100 = makeOverlay(1.0, 0.25, 0.30, 0.20, 12.0);
    const Json ov200 = makeOverlay(2.0, 0.25, 0.30, 0.20, 12.0);

    require(renderRawState(sess.ptr, rawStr, makeRawDoc(camWb, 0.35, 0.15, 0.10, &ov0)) == pureCamBase,
        "RAW Camera WB at 0% strength must match pure base byte-for-byte", __FILE__, __LINE__);

    const Json expectedCam100Wb = {{"mode", "temperature"}, {"temperature_kelvin", wbRes.camera_temperature}, {"tint", std::clamp(wbRes.camera_tint + 12.0f, -150.0f, 150.0f)}};
    const Json expectedCam200Wb = {{"mode", "temperature"}, {"temperature_kelvin", wbRes.camera_temperature}, {"tint", std::clamp(wbRes.camera_tint + 24.0f, -150.0f, 150.0f)}};
    const auto renderedCam100 = renderRawState(sess.ptr, rawStr, makeRawDoc(camWb, 0.35, 0.15, 0.10, &ov100));
    const auto expectedCam100 = renderRawState(sess.ptr, rawStr, makeRawDoc(expectedCam100Wb, 0.60, 0.45, 0.30, nullptr));
    require(renderedCam100 == expectedCam100 && renderedCam100 != pureCamBase,
        "RAW Camera WB at 100% must stack exposure/highlights/shadows/tint on top of camera WB", __FILE__, __LINE__);

    const auto renderedCam200 = renderRawState(sess.ptr, rawStr, makeRawDoc(camWb, 0.35, 0.15, 0.10, &ov200));
    const auto expectedCam200 = renderRawState(sess.ptr, rawStr, makeRawDoc(expectedCam200Wb, 0.85, 0.75, 0.50, nullptr));
    require(renderedCam200 == expectedCam200 && renderedCam200 != renderedCam100,
        "RAW Camera WB at 200% must scale only overlay deltas by 2.0", __FILE__, __LINE__);

    // 2. RAW Auto WB: 0% == pure Auto WB; 100% with tint_delta shifts tint cleanly
    const Json autoWb = {{"mode", "auto"}};
    const auto pureAutoBase = renderRawState(sess.ptr, rawStr, makeRawDoc(autoWb, 0.20, 0.0, 0.0, nullptr));
    const Json autoOv0 = makeOverlay(0.0, 0.20, 0.0, 0.0, 25.0);
    const Json autoOv100ZeroTint = makeOverlay(1.0, 0.0, 0.0, 0.0, 0.0);
    const Json autoOv100Tint = makeOverlay(1.0, 0.0, 0.0, 0.0, 25.0);
    require(renderRawState(sess.ptr, rawStr, makeRawDoc(autoWb, 0.20, 0.0, 0.0, &autoOv0)) == pureAutoBase,
        "RAW Auto WB at 0% must match pure Auto WB byte-for-byte", __FILE__, __LINE__);
    require(renderRawState(sess.ptr, rawStr, makeRawDoc(autoWb, 0.20, 0.0, 0.0, &autoOv100ZeroTint)) == pureAutoBase,
        "RAW Auto WB with zero deltas at 100% must match pure Auto WB byte-for-byte", __FILE__, __LINE__);
    const auto autoTinted1 = renderRawState(sess.ptr, rawStr, makeRawDoc(autoWb, 0.20, 0.0, 0.0, &autoOv100Tint));
    const auto autoTinted2 = renderRawState(sess.ptr, rawStr, makeRawDoc(autoWb, 0.20, 0.0, 0.0, &autoOv100Tint));
    require(autoTinted1 != pureAutoBase && autoTinted1 == autoTinted2,
        "RAW Auto WB with tint_delta must apply Auto WB + tint delta deterministically", __FILE__, __LINE__);

    // 3. RAW Custom WB: preserves user temp & stacks tint_delta on user tint
    const Json customWb = {{"mode", "temperature"}, {"temperature_kelvin", 5400.0}, {"tint", -8.0}};
    const auto pureCustomBase = renderRawState(sess.ptr, rawStr, makeRawDoc(customWb, -0.25, -0.10, 0.15, nullptr));
    require(renderRawState(sess.ptr, rawStr, makeRawDoc(customWb, -0.25, -0.10, 0.15, &ov0)) == pureCustomBase,
        "RAW Custom WB at 0% must match pure custom base byte-for-byte", __FILE__, __LINE__);
    const Json expCustom100Wb = {{"mode", "temperature"}, {"temperature_kelvin", 5400.0}, {"tint", 4.0}};
    const Json expCustom200Wb = {{"mode", "temperature"}, {"temperature_kelvin", 5400.0}, {"tint", 16.0}};
    require(renderRawState(sess.ptr, rawStr, makeRawDoc(customWb, -0.25, -0.10, 0.15, &ov100)) ==
            renderRawState(sess.ptr, rawStr, makeRawDoc(expCustom100Wb, 0.0, 0.20, 0.35, nullptr)),
        "RAW Custom WB at 100% must preserve temp and stack tint_delta onto user tint", __FILE__, __LINE__);
    require(renderRawState(sess.ptr, rawStr, makeRawDoc(customWb, -0.25, -0.10, 0.15, &ov200)) ==
            renderRawState(sess.ptr, rawStr, makeRawDoc(expCustom200Wb, 0.25, 0.50, 0.55, nullptr)),
        "RAW Custom WB at 200% must stack 2x overlay deltas onto user custom base", __FILE__, __LINE__);

    // 4. Legacy record (stacks_base == false): pixel-exact zero change
    const Json legacyMr = {
        {"active", true},
        {"strength", 1.0},
        {"custom_wb", false},
        {"temperature_kelvin", 6500.0},
        {"tint", 10.0},
        {"uncalibrated_fallback", "error"},
    };
    const auto legacyRendered = renderRawState(sess.ptr, rawStr, makeRawDoc(camWb, 0.18, 0.20, 0.10, &legacyMr));
    const Json legacyExpectedWb = {{"mode", "temperature"}, {"temperature_kelvin", wbRes.temperature}, {"tint", wbRes.tint}};
    const auto legacyExpected = renderRawState(sess.ptr, rawStr, makeRawDoc(legacyExpectedWb, 0.18, 0.20, 0.10, nullptr));
    require(legacyRendered == legacyExpected,
        "Legacy master_recipe without stacks_base must produce zero pixel change", __FILE__, __LINE__);

    // 5. RFB1 Binary TLV 0x0108..0x010C round-trip & identical render vs JSON
    CanonicalEditState parsed;
    std::string err;
    const Json v6Json = makeRawDoc(customWb, -0.25, -0.10, 0.15, &ov100);
    require(parseCanonicalEditState(v6Json.dump(), parsed, err, {RecipeParseMode::SessionState, true}),
        "parse v6 SessionState JSON failed", __FILE__, __LINE__);
    const auto frame = tlv::encodeFullSnapshot(parsed);
    CanonicalEditState decoded;
    tlv::FrameOp op = tlv::FrameOp::FullSnapshot;
    require(tlv::decodeEditStateBinaryFrame(frame.data(), frame.size(), false, CanonicalEditState{}, decoded, op, &err),
        "decode RFB1 v6 snapshot failed", __FILE__, __LINE__);
    require(decoded.masterRecipe.stacksBase &&
            std::abs(decoded.masterRecipe.exposureDeltaEv - 0.25f) < 1e-6f &&
            std::abs(decoded.masterRecipe.highlightsDelta - 0.30f) < 1e-6f &&
            std::abs(decoded.masterRecipe.shadowsDelta - 0.20f) < 1e-6f &&
            std::abs(decoded.masterRecipe.tintDelta - 12.0f) < 1e-6f,
        "RFB1 TLV 0x0108..0x010C round-trip mismatch", __FILE__, __LINE__);
    require(sony2fuji_apply_params_binary(sess.ptr, frame.data(), frame.size()) == SONY2FUJI_STATUS_OK,
        "apply_params_binary v6 failed", __FILE__, __LINE__);
    sony2fuji_render_options_v1 rawOpts{};
    rawOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    rawOpts.struct_size = sizeof(rawOpts);
    rawOpts.input_type = SONY2FUJI_INPUT_RAW;
    rawOpts.input_path = rawStr.c_str();
    rawOpts.intent = SONY2FUJI_INTENT_FINAL;
    rawOpts.size_mode = SONY2FUJI_SIZE_NATIVE;
    rawOpts.output_target = SONY2FUJI_TARGET_BUFFER;
    rawOpts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    BufferGuard binBuf;
    require(sony2fuji_session_render(sess.ptr, &rawOpts, nullptr, &binBuf.value, nullptr) == SONY2FUJI_STATUS_OK,
        "render after binary apply failed", __FILE__, __LINE__);
    require(bufferBytes(binBuf.value) == renderRawState(sess.ptr, rawStr, v6Json),
        "RFB1 binary v6 overlay render must match JSON render byte-for-byte", __FILE__, __LINE__);

    // Reject SDR-only 0x0108..0x010C tags in HDR frames
    tlv::FrameBuilder badHdr(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
    badHdr.addU32(tlv::Tag::SchemaVersion, 16u);
    badHdr.addBool(tlv::Tag::MasterRecipeStacksBase, true);
    const auto badHdrBytes = badHdr.build();
    require(!tlv::decodeEditStateBinaryFrame(badHdrBytes.data(), badHdrBytes.size(), false, CanonicalEditState{}, decoded, op, &err),
        "HDR frame must reject SDR-only MasterRecipeStacksBase tag", __FILE__, __LINE__);
}

void testRasterRelativeWbAndExtremeClamping() {
    SessionGuard sess;
    const uint32_t w = 32, h = 24;
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            rgba[i + 0] = static_cast<uint8_t>(40 + x * 6);
            rgba[i + 1] = static_cast<uint8_t>(60 + y * 6);
            rgba[i + 2] = static_cast<uint8_t>(80 + ((x + y) * 3));
            rgba[i + 3] = 255;
        }
    }

    const auto makeRasterDoc = [&](const Json& wb, double ev, double hl, double sh, const Json* mr) {
        Json edits = {
            {"exposure", {{"mode", "sensor"}, {"ev", ev}, {"brightness", 1.0}}},
            {"white_balance", wb},
            {"tone", {{"contrast", 1.0}, {"saturation", 1.0}, {"highlights", hl}, {"shadows", sh}, {"s_curve", 0.0}}},
        };
        if (mr) edits["master_recipe"] = *mr;
        return Json{
            {"schema_version", 25},
            {"processing", {{"family", "rawlab"}, {"version", 5}, {"quality", "standard"}}},
            {"input", {{"path", "sample.jpg"}, {"type", "raster"}}},
            {"edits", std::move(edits)},
        };
    };
    const auto makeOv = [&](double strength, double expD, double hlD, double shD, double tintD) {
        return Json{
            {"active", true}, {"strength", strength}, {"custom_wb", false},
            {"temperature_kelvin", 6500.0}, {"tint", 0.0}, {"uncalibrated_fallback", "camera"},
            {"stacks_base", true}, {"exposure_delta_ev", expD}, {"highlights_delta", hlD},
            {"shadows_delta", shD}, {"tint_delta", tintD},
        };
    };

    const Json relBaseWb = {{"mode", "relative"}, {"relative_temperature", 5800.0}, {"relative_tint", -10.0}};
    const auto pureRel = renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(relBaseWb, 0.30, 0.10, 0.05, nullptr));
    const Json ov0 = makeOv(0.0, 0.20, 0.25, 0.15, 15.0);
    const Json ov100 = makeOv(1.0, 0.20, 0.25, 0.15, 15.0);
    const Json ov200 = makeOv(2.0, 0.20, 0.25, 0.15, 15.0);

    require(renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(relBaseWb, 0.30, 0.10, 0.05, &ov0)) == pureRel,
        "Raster relative WB at 0% must match pure base byte-for-byte", __FILE__, __LINE__);
    const Json expRel100 = {{"mode", "relative"}, {"relative_temperature", 5800.0}, {"relative_tint", 5.0}};
    const Json expRel200 = {{"mode", "relative"}, {"relative_temperature", 5800.0}, {"relative_tint", 20.0}};
    const auto ren100 = renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(relBaseWb, 0.30, 0.10, 0.05, &ov100));
    require(ren100 == renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(expRel100, 0.50, 0.35, 0.20, nullptr)) &&
            ren100 != pureRel,
        "Raster relative WB at 100% must preserve temp and stack tint/tone deltas", __FILE__, __LINE__);
    require(renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(relBaseWb, 0.30, 0.10, 0.05, &ov200)) ==
            renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(expRel200, 0.70, 0.60, 0.35, nullptr)),
        "Raster relative WB at 200% must stack 2x deltas", __FILE__, __LINE__);

    // Raster 'none' base + tint_delta activates relative WB at 100% and stays neutral at 0%
    const Json noneWb = {{"mode", "none"}};
    const auto pureNone = renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(noneWb, 0.0, 0.0, 0.0, nullptr));
    const Json tintOnly0 = makeOv(0.0, 0.0, 0.0, 0.0, 14.0);
    const Json tintOnly100 = makeOv(1.0, 0.0, 0.0, 0.0, 14.0);
    require(renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(noneWb, 0.0, 0.0, 0.0, &tintOnly0)) == pureNone,
        "Raster none WB at 0% must stay pure neutral", __FILE__, __LINE__);
    require(renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc(noneWb, 0.0, 0.0, 0.0, &tintOnly100)) ==
            renderRasterState(sess.ptr, rgba, w, h, makeRasterDoc({{"mode", "relative"}, {"relative_temperature", 6500.0}, {"relative_tint", 14.0}}, 0.0, 0.0, 0.0, nullptr)),
        "Raster none WB + overlay tint_delta must activate relative WB", __FILE__, __LINE__);

    // Extreme clamping verification (single source in lutools)
    CanonicalSdrRecipe rec{};
    rec.rasterInput = true;
    rec.exposureEv = 4.8f;
    rec.highlights = 0.9f;
    rec.shadows = -0.9f;
    rec.whiteBalanceMode = RenderWhiteBalanceMode::Relative;
    rec.temperatureKelvin = 6500.0f;
    rec.tint = 145.0f;
    rec.masterRecipe.active = true;
    rec.masterRecipe.stacksBase = true;
    rec.masterRecipe.strength = 2.0f;
    rec.masterRecipe.exposureDeltaEv = 5.0f;
    rec.masterRecipe.highlightsDelta = 0.8f;
    rec.masterRecipe.shadowsDelta = -0.8f;
    rec.masterRecipe.tintDelta = 40.0f;
    RenderParams rp = rec.toRenderParams();
    require(std::abs(rp.exposureEV - 14.8f) < 1e-5f, "exposureEV must NOT clip prematurely at 5 EV", __FILE__, __LINE__);
    require(rp.highlights == 1.0f && rp.shadows == -1.0f && rp.tint == 150.0f,
        "highlights/shadows/tint must clamp to [-1,1] and [-150,150]", __FILE__, __LINE__);

    rec.exposureEv = 18.0f;
    rp = rec.toRenderParams();
    require(rp.exposureEV == 20.0f, "exposureEV upper clamp at +20 EV", __FILE__, __LINE__);
    rec.exposureEv = -18.0f;
    rec.masterRecipe.exposureDeltaEv = -5.0f;
    rp = rec.toRenderParams();
    require(rp.exposureEV == -20.0f, "exposureEV lower clamp at -20 EV", __FILE__, __LINE__);
}

void testBatchJournalAcceptsV6AndRejectsV7() {
    auto frozenJob = [](const Json& settings) {
        return Json{
            {"version", 3},
            {"id", "recipe-v6-gate"},
            {"rows", {{
                {"id", "r1"},
                {"frozen", {{"version", 1}, {"settings", settings}}},
            }}},
        }.dump();
    };
    require(!batch::isUnsupportedFutureJournal(frozenJob({{"masterRecipeSettingsVersion", 6}})),
        "batch_journal must accept Mac/canonical v6", __FILE__, __LINE__);
    require(!batch::isUnsupportedFutureJournal(frozenJob({{"MasterRecipeSettingsVersion", 6}})),
        "batch_journal must accept Windows v6", __FILE__, __LINE__);
    require(batch::isUnsupportedFutureJournal(frozenJob({{"masterRecipeSettingsVersion", 7}})),
        "batch_journal must reject Mac/canonical v7", __FILE__, __LINE__);
    require(batch::isUnsupportedFutureJournal(frozenJob({{"MasterRecipeSettingsVersion", 7}})),
        "batch_journal must reject Windows v7", __FILE__, __LINE__);
}

void testTransferLooksOnlyV6AndLegacySwitch() {
    Json bands = Json::object();
    for (const char* b : {"reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"}) {
        bands[b] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
    }
    bands["reds"] = {{"cyan", -8.0}, {"magenta", 4.0}, {"yellow", 6.0}, {"black", 0.0}};
    const Json defaultWheel = {{"hue", 0.0}, {"saturation", 0.0}, {"luminance", 0.0}};

    Json looksOnlyValues = {
        {"looks.reference", {{"kind", "recipe"}, {"id", "iwona_fairy_tale"}}},
        {"looks.strength", 1.0},
        {"looks.optical_diffusion", {{"enabled", true}, {"family", "black_mist"}, {"preset", "1_4"}, {"intensity", 0.45}}},
        {"looks.film_emulsion", {{"enabled", true}, {"stock", "Portra 400"}, {"print_profile", "kodak_2383"}, {"strength", 0.72}}},
        {"light.contrast", 1.08},
        {"color.saturation", 0.96},
        {"light.s_curve", 0.0},
        {"tone.black_point", -3.0},
        {"tone.white_point", 2.0},
        {"color.vibrance", 5.0},
        {"effects.clarity", -4.0},
        {"effects.dehaze", 2.0},
        {"light.curve", {{"mode", "legacy"}, {"points", Json::array()}}},
        {"color.grading.shadows", defaultWheel},
        {"color.grading.midtones", defaultWheel},
        {"color.grading.highlights", defaultWheel},
        {"effects.texture", 0.0},
        {"color.calibration.shadow_tint", 0.0},
        {"color.calibration.red_hue", 2.0},
        {"color.calibration.red_saturation", 0.0},
        {"color.calibration.green_hue", 0.0},
        {"color.calibration.green_saturation", 0.0},
        {"color.calibration.blue_hue", -6.0},
        {"color.calibration.blue_saturation", 0.0},
        {"effects.halation.amount", 0.0},
        {"effects.halation.threshold", 75.0},
        {"effects.halation.radius", 35.0},
        {"effects.halation.hue", 0.0},
        {"effects.bloom.amount", 0.0},
        {"effects.bloom.threshold", 70.0},
        {"effects.bloom.radius", 40.0},
        {"effects.grain.amount", 0.0},
        {"effects.grain.size", 25.0},
        {"effects.grain.roughness", 50.0},
        {"effects.grain.tone_curve", "legacy"},
        {"effects.grain.format_preset", "custom"},
        {"light.curve.apply_to_luminosity", false},
        {"color.grading.blending", 50.0},
        {"color.grading.balance", 0.0},
        {"color.selective_color", {{"method", "relative"}, {"bands", bands}}},
    };
    for (const char* axis : {"hue", "saturation", "lightness"}) {
        for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
            looksOnlyValues[std::string("color.hsl.") + axis + "." + ch] = 0.0;
        }
    }

    const Json overlay = {{"id", "iwona_fairy_tale"}, {"exposure", -0.10}, {"highlights", 0.25}, {"shadows", 0.12}, {"tint", 0.0}};
    const Json payload = {
        {"payload_version", 1},
        {"scope_version", 1},
        {"source", {
            {"identifier", "src-v6.ARW"},
            {"is_raw", true},
            {"processing_version", 5},
            {"recipe", {
                {"id", "iwona_fairy_tale"},
                {"strength", 1.0},
                {"settings_version", 6},
                {"recipe_overlay", overlay},
            }},
        }},
        {"values", looksOnlyValues},
    };

    // RAW target keeps its 5 base values and receives complete v6 recipe
    const Json rawTarget = {
        {"kind", "sdr_raw"},
        {"processing_version", 5},
        {"available_looks", Json::array({"recipe:iwona_fairy_tale"})},
        {"as_shot_wb", Json::array({5500.0, 4.0})},
        {"values", {
            {"light.exposure", 0.65},
            {"light.highlights", 0.22},
            {"light.shadows", 0.18},
            {"color.white_balance.mode", "temperature"},
            {"color.white_balance.temperature_kelvin", 5900.0},
            {"color.white_balance.tint", -6.0},
        }},
    };
    const Json rawRes = transfer::prepareTransferJson(payload, rawTarget);
    require(rawRes.at("status") == "applied", "Looks-only v6 paste must apply", __FILE__, __LINE__);
    const Json& rs = rawRes.at("state");
    require(rs.at("looks.reference").at("kind") == "recipe" && rs.at("looks.reference").at("id") == "iwona_fairy_tale",
        "Looks-only v6 paste must keep full recipe without requiring 5 base fields", __FILE__, __LINE__);
    require(rawRes.contains("recipe") && rawRes.at("recipe").at("settings_version") == 6 &&
            rawRes.at("recipe").at("recipe_overlay") == overlay,
        "Looks-only v6 paste must emit resulting v6 recipe_overlay", __FILE__, __LINE__);
    require(std::abs(rs.at("light.exposure").get<double>() - 0.65) < 1e-6 &&
            std::abs(rs.at("light.highlights").get<double>() - 0.22) < 1e-6 &&
            std::abs(rs.at("light.shadows").get<double>() - 0.18) < 1e-6 &&
            rs.at("color.white_balance.mode") == "temperature" &&
            std::abs(rs.at("color.white_balance.temperature_kelvin").get<double>() - 5900.0) < 1e-6 &&
            std::abs(rs.at("color.white_balance.tint").get<double>() - (-6.0)) < 1e-6,
        "Looks-only v6 paste must preserve all 5 base values on target RAW", __FILE__, __LINE__);
    require(rs.at("looks.optical_diffusion").at("intensity") == 0.45 &&
            rs.at("looks.film_emulsion").at("stock") == "Portra 400",
        "Looks-only v6 paste must transfer optical_diffusion and film_emulsion", __FILE__, __LINE__);

    // Raster target keeps relative WB + base values and receives complete v6 recipe
    const Json rasterTarget = {
        {"kind", "sdr_raster"},
        {"processing_version", 5},
        {"available_looks", Json::array({"recipe:iwona_fairy_tale"})},
        {"values", {
            {"light.exposure", -0.30},
            {"light.highlights", -0.15},
            {"light.shadows", 0.25},
            {"color.white_balance.mode", "relative"},
            {"color.white_balance.temperature_kelvin", 5600.0},
            {"color.white_balance.tint", 8.0},
        }},
    };
    const Json rasterRes = transfer::prepareTransferJson(payload, rasterTarget);
    const Json& js = rasterRes.at("state");
    require(js.at("looks.reference").at("kind") == "recipe" &&
            js.at("color.white_balance.mode") == "relative" &&
            std::abs(js.at("color.white_balance.temperature_kelvin").get<double>() - 5600.0) < 1e-6 &&
            std::abs(js.at("color.white_balance.tint").get<double>() - 8.0) < 1e-6 &&
            std::abs(js.at("light.exposure").get<double>() - (-0.30)) < 1e-6,
        "Looks-only v6 paste must preserve raster relative WB and base values", __FILE__, __LINE__);

    // Legacy v5 RAW target switched to v6 recipe starts from clean base preserving custom RAW temperature
    const Json legacyTarget = {
        {"kind", "sdr_raw"},
        {"processing_version", 5},
        {"available_looks", Json::array({"recipe:iwona_fairy_tale", "recipe:hamada_daylight_v2"})},
        {"as_shot_wb", Json::array({5500.0, 4.0})},
        {"seed_payload", {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {
                {"identifier", "legacy.ARW"},
                {"is_raw", true},
                {"processing_version", 5},
                {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", 1.0}, {"settings_version", 5}}},
            }},
            {"values", {
                {"looks.reference", {{"kind", "recipe"}, {"id", "hamada_daylight_v2"}}},
                {"looks.strength", 1.0},
                {"light.exposure", 0.18},
                {"light.highlights", 0.35},
                {"light.shadows", 0.12},
                {"color.white_balance.mode", "temperature"},
                {"color.white_balance.temperature_kelvin", 5200.0},
                {"color.white_balance.tint", 4.0},
            }},
        }},
    };
    const Json swRes = transfer::prepareTransferJson(payload, legacyTarget);
    const Json& ss = swRes.at("state");
    require(ss.at("looks.reference").at("id") == "iwona_fairy_tale" &&
            ss.at("light.exposure").get<double>() == 0.0 &&
            ss.at("light.highlights").get<double>() == 0.0 &&
            ss.at("light.shadows").get<double>() == 0.0 &&
            ss.at("color.white_balance.mode") == "temperature" &&
            std::abs(ss.at("color.white_balance.temperature_kelvin").get<double>() - 5200.0) < 1e-6 &&
            ss.at("color.white_balance.tint").get<double>() == 0.0,
        "Legacy->v6 switch must reset legacy exposure/highlights/shadows/tint while preserving custom RAW temperature", __FILE__, __LINE__);
}

void testRawV6FullCopyToRasterValidatesRecopiesAndSavesPreset(const TempDir& dir) {
    Json bands = Json::object();
    for (const char* b : {"reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"}) {
        bands[b] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
    }
    const Json defaultWheel = {{"hue", 0.0}, {"saturation", 0.0}, {"luminance", 0.0}};
    Json fullValues = {
        {"looks.reference", {{"kind", "recipe"}, {"id", "hamada_daylight_v2"}}},
        {"looks.strength", 1.0},
        {"light.exposure", 0.25},
        {"light.exposure_mode", "preview_display"},
        {"light.contrast", 0.94},
        {"light.highlights", 0.15},
        {"light.shadows", 0.10},
        {"light.s_curve", 0.0},
        {"light.curve", {{"mode", "legacy"}, {"points", Json::array()}}},
        {"light.curve.apply_to_luminosity", false},
        {"tone.black_point", 0.0},
        {"tone.white_point", 0.0},
        {"color.vibrance", 0.0},
        {"color.saturation", 1.0},
        {"color.white_balance.mode", "camera"},
        {"color.white_balance.temperature_kelvin", nullptr},
        {"color.white_balance.tint", nullptr},
        {"color.grading.shadows", defaultWheel},
        {"color.grading.midtones", defaultWheel},
        {"color.grading.highlights", defaultWheel},
        {"color.grading.blending", 50.0},
        {"color.grading.balance", 0.0},
        {"color.calibration.shadow_tint", 0.0},
        {"color.calibration.red_hue", 0.0},
        {"color.calibration.red_saturation", 0.0},
        {"color.calibration.green_hue", 0.0},
        {"color.calibration.green_saturation", 0.0},
        {"color.calibration.blue_hue", 0.0},
        {"color.calibration.blue_saturation", 0.0},
        {"color.selective_color", {{"method", "relative"}, {"bands", bands}}},
        {"effects.clarity", 0.0},
        {"effects.dehaze", 0.0},
        {"effects.texture", 0.0},
        {"effects.halation.amount", 0.0},
        {"effects.halation.threshold", 75.0},
        {"effects.halation.radius", 35.0},
        {"effects.halation.hue", 0.0},
        {"effects.bloom.amount", 0.0},
        {"effects.bloom.threshold", 70.0},
        {"effects.bloom.radius", 40.0},
        {"effects.grain.amount", 0.0},
        {"effects.grain.size", 25.0},
        {"effects.grain.roughness", 50.0},
        {"effects.grain.tone_curve", "legacy"},
        {"effects.grain.format_preset", "custom"},
    };
    for (const char* axis : {"hue", "saturation", "lightness"}) {
        for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
            fullValues[std::string("color.hsl.") + axis + "." + ch] = 0.0;
        }
    }

    const Json ov = {{"id", "hamada_daylight_v2"}, {"exposure", 0.16}, {"highlights", 0.42}, {"shadows", 0.20}, {"tint", -3.0}};
    const Json rawPayload = {
        {"payload_version", 1},
        {"scope_version", 1},
        {"source", {
            {"identifier", "raw-full.ARW"},
            {"is_raw", true},
            {"processing_version", 5},
            {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", 1.0}, {"settings_version", 6}, {"recipe_overlay", ov}}},
        }},
        {"values", fullValues},
    };
    const Json rasterTarget = {
        {"kind", "sdr_raster"},
        {"processing_version", 5},
        {"available_looks", Json::array({"recipe:hamada_daylight_v2"})},
    };
    const Json copied = transfer::prepareTransferJson(rawPayload, rasterTarget);
    const Json& st = copied.at("state");
    require(st.at("color.white_balance.mode") == "none" &&
            st.at("color.white_balance.temperature_kelvin").is_null() &&
            st.at("color.white_balance.tint").is_null(),
        "RAW->JPG full v6 copy must emit mode=none with null temp and null tint", __FILE__, __LINE__);

    // 1. Resulting raster state must pass TransferPayload::parseAndValidate
    const Json rasterCopyPayload = {
        {"payload_version", 1},
        {"scope_version", 1},
        {"source", {
            {"identifier", "copied.JPG"},
            {"is_raw", false},
            {"processing_version", 5},
            {"recipe", copied.at("recipe")},
        }},
        {"values", st},
    };
    (void)transfer::TransferPayload::parseAndValidate(rasterCopyPayload);

    // 2. Resulting raster payload can be re-copied onto another JPG
    const Json recopied = transfer::prepareTransferJson(rasterCopyPayload, rasterTarget);
    require(recopied.at("state").at("color.white_balance.tint").is_null() &&
            recopied.at("recipe").at("recipe_overlay") == ov,
        "Re-copying the raster v6 payload onto another JPG must succeed cleanly", __FILE__, __LINE__);

    // 3. Resulting raster state can be saved as a preset without strict-JSON failure
    const fs::path presetDir = dir.path / "preset-raw-to-jpg";
    const Json presetReq = {
        {"data_dir", presetDir.u8string()},
        {"name", "RawToJpgV6Preset"},
        {"is_raw", false},
        {"values", st},
        {"recipe_context", copied.at("recipe")},
    };
    const auto presetRes = gui_store::savePresetFromRequestJson(presetReq.dump());
    require(presetRes.ok, "Saving preset from RAW->JPG v6 copied raster state must succeed", __FILE__, __LINE__);
}

}

int main() {
    TempDir dir;
    testRawCameraAutoCustomWbAndStrengths(dir);
    testRasterRelativeWbAndExtremeClamping();
    testBatchJournalAcceptsV6AndRejectsV7();
    testTransferLooksOnlyV6AndLegacySwitch();
    testRawV6FullCopyToRasterValidatesRecopiesAndSavesPreset(dir);
    std::cout << "master_recipe_overlay_tests passed\n";
    return 0;
}
