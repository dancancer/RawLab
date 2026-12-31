#include "domain/effects/wavelet_cache.h"
#include "pipeline/sdr/pipeline.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <random>
#include <string>
#include <utility>
#include <iostream>
#include <vector>

using namespace sony2fuji;

static bool nativeOutputFitsCache(const sony2fuji_session* session) {
    uint32_t width = 0, height = 0;
    assert(sony2fuji_session_get_geometry_size(session, &width, &height) == SONY2FUJI_STATUS_OK);
    return uint64_t(width) * height * sizeof(RGB) <= WaveletRenderCache::defaultPreviewBudget;
}

static void checkPreviewExposureRoundTrip(const char* path, bool viewport, bool strengthChange, int initialFbdd) {
    sony2fuji_session* session = nullptr;
    assert(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK);
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
    assert(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_viewport_preview(session, viewport ? 1 : 0) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
    sony2fuji_wavelet_denoise_config config{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION, sizeof(config), 1, 40, 46, 50};
    if (!viewport) { config.chroma = 0; config.coarse = 0; }
    assert(sony2fuji_session_set_wavelet_denoise(session, &config) == SONY2FUJI_STATUS_OK);
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path;
    request.temperature = 8000; request.brightness = request.contrast = request.saturation = 1;
    request.wb_mode = SONY2FUJI_WB_CAMERA; request.intent = SONY2FUJI_INTENT_PREVIEW;
    request.size_mode = SONY2FUJI_SIZE_NATIVE; request.preview_long_edge = 512;
    request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGB8;
    auto render = [&](sony2fuji_session* target) {
        sony2fuji_buffer buffer{};
        assert(sony2fuji_process(target, &request, &buffer) == SONY2FUJI_STATUS_OK);
        const auto* bytes = static_cast<const uint8_t*>(buffer.data);
        std::vector<uint8_t> pixels(bytes, bytes + buffer.size_bytes);
        sony2fuji_release_buffer(&buffer);
        return pixels;
    };
    assert(sony2fuji_session_set_raw_noise_reduction(session, initialFbdd) == SONY2FUJI_STATUS_OK);
    render(session);
    float oldEV = 0, metadata = 0;
    assert(sony2fuji_session_get_raw_exposure(session, &oldEV, &metadata) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_raw_noise_reduction(session, 1) == SONY2FUJI_STATUS_OK);
    request.wb_mode = SONY2FUJI_WB_TEMPERATURE;
    render(session);
    if (!viewport) {
        config.enabled = 0;
        assert(sony2fuji_session_set_wavelet_denoise(session, &config) == SONY2FUJI_STATUS_OK);
    }
    request.wb_mode = SONY2FUJI_WB_CAMERA;
    render(session);
    float newEV = 0;
    assert(sony2fuji_session_get_raw_exposure(session, &newEV, &metadata) == SONY2FUJI_STATUS_OK);
    request.wb_mode = SONY2FUJI_WB_TEMPERATURE;
    config.enabled = 1;
    if (strengthChange) config.chroma = 72;
    assert(sony2fuji_session_set_wavelet_denoise(session, &config) == SONY2FUJI_STATUS_OK);
    const auto before = waveletCacheDiagnostics(session);
    const auto restored = render(session);
    const auto after = waveletCacheDiagnostics(session);
    sony2fuji_session* fresh = nullptr;
    assert(sony2fuji_session_create(&fresh) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_gpu_config(fresh, &gpu) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_viewport_preview(fresh, viewport ? 1 : 0) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_raw_exposure_mode(fresh, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_raw_noise_reduction(fresh, 1) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_wavelet_denoise(fresh, &config) == SONY2FUJI_STATUS_OK);
    const auto expected = render(fresh);
    assert(expected.size() == restored.size());
    size_t differences = 0;
    for (size_t i = 0; i < expected.size(); ++i) differences += expected[i] != restored[i];
    std::cout << (viewport ? "Viewport" : "Exact") << " anchor FBDD " << initialFbdd << "->1: " << oldEV << " -> " << newEV
              << ", output hits=" << after.outputHits - before.outputHits
              << ", analysis hits=" << after.analysisHits - before.analysisHits
              << ", different bytes=" << differences << std::endl;
    assert(restored == expected);
    if (strengthChange) {
        assert(after.outputHits == before.outputHits);
        assert(after.filterRuns == before.filterRuns + 1);
    } else {
        const bool retained = viewport || nativeOutputFitsCache(session);
        assert(after.outputHits == before.outputHits + (retained ? 1 : 0));
        assert(after.filterRuns == before.filterRuns + (retained ? 0 : 1));
    }
    sony2fuji_session_destroy(fresh);
    sony2fuji_session_destroy(session);
}

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        const auto base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const uint64_t nonce = (uint64_t(rd()) << 32) ^ uint64_t(rd());
            const auto candidate = base /
                ("rawtools-wavelet-cache-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                 "-" + std::to_string(nonce));
            std::error_code ec;
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path = candidate;
                return;
            }
        }
        assert(false && "failed to create unique temp directory");
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

struct SyntheticPreviewDng {
    std::filesystem::path path;
    uint32_t thumbOffset = 0;
    uint32_t thumbBytes = 0;
};

void putU16(std::vector<uint8_t>& dst, size_t offset, uint16_t v) {
    dst[offset] = static_cast<uint8_t>(v & 0xffu);
    dst[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

void putU32(std::vector<uint8_t>& dst, size_t offset, uint32_t v) {
    dst[offset] = static_cast<uint8_t>(v & 0xffu);
    dst[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    dst[offset + 2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    dst[offset + 3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

struct DngTag {
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    std::vector<uint8_t> payload;
};

DngTag tagU16(uint16_t tag, std::initializer_list<uint16_t> values) {
    DngTag e{tag, 3, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values.size() * 2)};
    size_t i = 0;
    for (uint16_t v : values) { putU16(e.payload, i, v); i += 2; }
    return e;
}

DngTag tagU32(uint16_t tag, std::initializer_list<uint32_t> values) {
    DngTag e{tag, 4, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values.size() * 4)};
    size_t i = 0;
    for (uint32_t v : values) { putU32(e.payload, i, v); i += 4; }
    return e;
}

DngTag tagBytes(uint16_t tag, std::initializer_list<uint8_t> values) {
    return DngTag{tag, 1, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values)};
}

DngTag tagAscii(uint16_t tag, const std::string& text) {
    std::vector<uint8_t> bytes(text.begin(), text.end());
    bytes.push_back(0);
    return DngTag{tag, 2, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
}

DngTag tagRationals(uint16_t tag, uint16_t type, const std::vector<std::pair<int32_t, int32_t>>& pairs) {
    DngTag e{tag, type, static_cast<uint32_t>(pairs.size()), std::vector<uint8_t>(pairs.size() * 8)};
    for (size_t i = 0; i < pairs.size(); ++i) {
        putU32(e.payload, i * 8, static_cast<uint32_t>(pairs[i].first));
        putU32(e.payload, i * 8 + 4, static_cast<uint32_t>(pairs[i].second));
    }
    return e;
}

SyntheticPreviewDng writeSyntheticPreviewDng(
    const std::filesystem::path& path, const std::vector<uint16_t>& cfa, int rawW, int rawH, uint8_t thumbGray
) {
    assert(cfa.size() == size_t(rawW) * size_t(rawH));
    constexpr int thumbW = 16, thumbH = 16;
    const uint32_t thumbBytes = uint32_t(thumbW * thumbH * 3);
    const uint32_t rawBytes = uint32_t(cfa.size() * 2);

    std::vector<DngTag> ifd0 = {
        tagU32(254, {0}),
        tagU32(256, {uint32_t(rawW)}),
        tagU32(257, {uint32_t(rawH)}),
        tagU16(258, {16}),
        tagU16(259, {1}),
        tagU16(262, {32803}),
        tagAscii(271, "RawLab"),
        tagAscii(272, "AnchorTest"),
        tagU32(273, {0}),
        tagU16(274, {1}),
        tagU16(277, {1}),
        tagU32(278, {uint32_t(rawH)}),
        tagU32(279, {rawBytes}),
        tagU16(284, {1}),
        tagU32(330, {0}),
        tagU16(33421, {2, 2}),
        tagBytes(33422, {0, 1, 1, 2}),
        tagBytes(50706, {1, 4, 0, 0}),
        tagBytes(50707, {1, 3, 0, 0}),
        tagAscii(50708, "RawLab AnchorTest"),
        tagBytes(50710, {0, 1, 2}),
        tagU16(50711, {1}),
        tagU16(50713, {1, 1}),
        tagRationals(50714, 5, {{64, 1}}),
        tagU32(50717, {4095}),
        tagRationals(50721, 10, {
            {32406, 10000}, {-15372, 10000}, {-4986, 10000},
            {-9689, 10000}, {18758, 10000}, {415, 10000},
            {557, 10000}, {-2040, 10000}, {10570, 10000}
        }),
        tagRationals(50728, 5, {{1, 2}, {1, 1}, {2, 3}}),
        tagU16(50778, {21}),
    };
    std::vector<DngTag> subIfd = {
        tagU32(254, {1}),
        tagU32(256, {uint32_t(thumbW)}),
        tagU32(257, {uint32_t(thumbH)}),
        tagU16(258, {8, 8, 8}),
        tagU16(259, {1}),
        tagU16(262, {2}),
        tagU32(273, {0}),
        tagU16(277, {3}),
        tagU32(278, {uint32_t(thumbH)}),
        tagU32(279, {thumbBytes}),
        tagU16(284, {1}),
    };

    auto ifdSize = [](const std::vector<DngTag>& entries) {
        size_t s = 2 + entries.size() * 12 + 4;
        for (const auto& e : entries)
            if (e.payload.size() > 4) s += (e.payload.size() + 1) & ~size_t(1);
        return s;
    };
    const uint32_t ifd0Offset = 8;
    const uint32_t subIfdOffset = uint32_t(ifd0Offset + ifdSize(ifd0));
    const uint32_t thumbOffset = uint32_t((subIfdOffset + ifdSize(subIfd) + 3) & ~size_t(3));
    const uint32_t rawOffset = uint32_t((thumbOffset + thumbBytes + 3) & ~size_t(3));

    auto patch = [](std::vector<DngTag>& entries, uint16_t id, uint32_t val) {
        for (auto& e : entries) if (e.tag == id) { putU32(e.payload, 0, val); return; }
    };
    patch(ifd0, 273, rawOffset);
    patch(ifd0, 330, subIfdOffset);
    patch(subIfd, 273, thumbOffset);

    std::vector<uint8_t> file(rawOffset + rawBytes, 0);
    file[0] = 'I'; file[1] = 'I';
    putU16(file, 2, 42);
    putU32(file, 4, ifd0Offset);
    auto emitIfd = [&](const std::vector<DngTag>& entries, uint32_t base) {
        putU16(file, base, uint16_t(entries.size()));
        uint32_t entryOff = base + 2;
        uint32_t dataOff = entryOff + uint32_t(entries.size()) * 12 + 4;
        for (const auto& e : entries) {
            putU16(file, entryOff, e.tag);
            putU16(file, entryOff + 2, e.type);
            putU32(file, entryOff + 4, e.count);
            if (e.payload.size() <= 4) {
                std::copy(e.payload.begin(), e.payload.end(), file.begin() + entryOff + 8);
            } else {
                putU32(file, entryOff + 8, dataOff);
                std::copy(e.payload.begin(), e.payload.end(), file.begin() + dataOff);
                dataOff += uint32_t((e.payload.size() + 1) & ~size_t(1));
            }
            entryOff += 12;
        }
    };
    emitIfd(ifd0, ifd0Offset);
    emitIfd(subIfd, subIfdOffset);
    std::fill_n(file.begin() + thumbOffset, thumbBytes, thumbGray);
    for (size_t i = 0; i < cfa.size(); ++i) putU16(file, rawOffset + i * 2, cfa[i]);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
    assert(out.good());
    return {path, thumbOffset, thumbBytes};
}

std::vector<uint16_t> makeNoisyAnchorCfa(int w, int h) {
    std::mt19937_64 rng(0x5241574c41423831ULL);
    std::vector<uint16_t> cfa(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int c = (y & 1) == 0 ? ((x & 1) == 0 ? 0 : 1) : ((x & 1) == 0 ? 1 : 2);
            const double u = double(rng() >> 11) * (1.0 / 9007199254740992.0);
            const int base = (c == 1) ? 760 : (c == 0 ? 520 : 610);
            const int stripe = (((x >> 1) ^ (y >> 1)) & 1) ? (c == 1 ? 180 : -110) : (c == 0 ? 220 : -90);
            const int impulse = (u > 0.72) ? int(900.0 * (u - 0.72) / 0.28) : int(-220.0 * u);
            const int v = std::clamp(base + stripe + impulse, 65, 3900);
            cfa[size_t(y) * size_t(w) + size_t(x)] = uint16_t(v);
        }
    }
    return cfa;
}

void checkResidentFbddAnchorConsistency(const std::filesystem::path& dir) {
    const auto dng = writeSyntheticPreviewDng(dir / "fbdd-anchor.dng", makeNoisyAnchorCfa(128, 96), 128, 96, 128);
    const std::string pathStr = dng.path.u8string();

    auto measureAsShotEv = [&](int fbdd) {
        sony2fuji_session* s = nullptr;
        assert(sony2fuji_session_create(&s) == SONY2FUJI_STATUS_OK);
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        assert(sony2fuji_session_set_gpu_config(s, &gpu) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_set_raw_exposure_mode(s, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_set_raw_noise_reduction(s, fbdd) == SONY2FUJI_STATUS_OK);
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW; req.input_path = pathStr.c_str();
        req.temperature = 8000; req.brightness = req.contrast = req.saturation = 1;
        req.wb_mode = SONY2FUJI_WB_CAMERA; req.intent = SONY2FUJI_INTENT_PREVIEW;
        req.size_mode = SONY2FUJI_SIZE_NATIVE; req.preview_long_edge = 128;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGB8;
        sony2fuji_buffer buf{};
        assert(sony2fuji_process(s, &req, &buf) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&buf);
        float ev = 0, meta = 0;
        assert(sony2fuji_session_get_raw_exposure(s, &ev, &meta) == SONY2FUJI_STATUS_OK);
        sony2fuji_session_destroy(s);
        return ev;
    };

    const float ev0 = measureAsShotEv(0);
    const float ev1 = measureAsShotEv(1);
    const float ev2 = measureAsShotEv(2);
    std::cout << "Synthetic FBDD preview EV: nr0=" << ev0 << ", nr1=" << ev1 << ", nr2=" << ev2 << std::endl;
    assert(std::abs(ev0 - 0.7f) > 0.05f);
    assert(std::abs(ev0 - ev1) > 1e-4f);
    assert(std::abs(ev2 - ev1) > 1e-4f);

    {
        sony2fuji_session* tempFirst = nullptr;
        assert(sony2fuji_session_create(&tempFirst) == SONY2FUJI_STATUS_OK);
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        assert(sony2fuji_session_set_gpu_config(tempFirst, &gpu) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_set_raw_exposure_mode(tempFirst, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_set_raw_noise_reduction(tempFirst, 1) == SONY2FUJI_STATUS_OK);
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW; req.input_path = pathStr.c_str();
        req.temperature = 8000; req.brightness = req.contrast = req.saturation = 1;
        req.wb_mode = SONY2FUJI_WB_TEMPERATURE; req.intent = SONY2FUJI_INTENT_PREVIEW;
        req.size_mode = SONY2FUJI_SIZE_NATIVE; req.preview_long_edge = 128;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGB8;
        sony2fuji_buffer buf{};
        assert(sony2fuji_process(tempFirst, &req, &buf) == SONY2FUJI_STATUS_OK);
        std::vector<uint8_t> tempFirstPixels(static_cast<const uint8_t*>(buf.data),
                                             static_cast<const uint8_t*>(buf.data) + buf.size_bytes);
        sony2fuji_release_buffer(&buf);
        float evTempFirst = 0, meta = 0;
        assert(sony2fuji_session_get_raw_exposure(tempFirst, &evTempFirst, &meta) == SONY2FUJI_STATUS_OK);
        assert(std::abs(evTempFirst - ev1) < 1e-5f);
        sony2fuji_session_destroy(tempFirst);

        for (int initialFbdd : {0, 2}) {
            sony2fuji_session* switched = nullptr;
            assert(sony2fuji_session_create(&switched) == SONY2FUJI_STATUS_OK);
            assert(sony2fuji_session_set_gpu_config(switched, &gpu) == SONY2FUJI_STATUS_OK);
            assert(sony2fuji_session_set_raw_exposure_mode(switched, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
            assert(sony2fuji_session_set_raw_noise_reduction(switched, initialFbdd) == SONY2FUJI_STATUS_OK);
            req.wb_mode = SONY2FUJI_WB_CAMERA;
            assert(sony2fuji_process(switched, &req, &buf) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&buf);
            assert(sony2fuji_session_set_raw_noise_reduction(switched, 1) == SONY2FUJI_STATUS_OK);
            req.wb_mode = SONY2FUJI_WB_TEMPERATURE;
            assert(sony2fuji_process(switched, &req, &buf) == SONY2FUJI_STATUS_OK);
            std::vector<uint8_t> switchedPixels(static_cast<const uint8_t*>(buf.data),
                                                static_cast<const uint8_t*>(buf.data) + buf.size_bytes);
            sony2fuji_release_buffer(&buf);
            float evSwitched = 0;
            assert(sony2fuji_session_get_raw_exposure(switched, &evSwitched, &meta) == SONY2FUJI_STATUS_OK);
            assert(std::abs(evSwitched - ev1) < 1e-5f);
            assert(switchedPixels == tempFirstPixels);
            sony2fuji_session_destroy(switched);
        }
    }

    checkPreviewExposureRoundTrip(pathStr.c_str(), true, false, 2);
    checkPreviewExposureRoundTrip(pathStr.c_str(), true, true, 2);
    checkPreviewExposureRoundTrip(pathStr.c_str(), false, false, 2);
    checkPreviewExposureRoundTrip(pathStr.c_str(), true, false, 0);
}

void checkWaveletCacheInvalidatesOnBaselineChange(const std::filesystem::path& dir, bool viewport) {
    const std::string tag = viewport ? "vp" : "exact";
    const auto cfa = makeNoisyAnchorCfa(128, 96);
    const auto target = writeSyntheticPreviewDng(dir / ("baseline-" + tag + ".dng"), cfa, 128, 96, 70);
    const std::string targetPath = target.path.u8string();
    const auto origStamp = std::filesystem::last_write_time(target.path);
    const auto origSize = std::filesystem::file_size(target.path);

    std::vector<std::string> evictPaths;
    evictPaths.reserve(8);
    const std::vector<uint16_t> flatCfa(size_t(128) * 96, 900);
    for (int i = 0; i < 8; ++i) {
        const auto p = dir / ("evict-" + tag + "-" + std::to_string(i) + ".dng");
        writeSyntheticPreviewDng(p, flatCfa, 128, 96, uint8_t(90 + i * 10));
        evictPaths.push_back(p.u8string());
    }

    sony2fuji_session* session = nullptr;
    assert(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK);
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
    assert(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_viewport_preview(session, viewport ? 1 : 0) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_raw_exposure_mode(session, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
    sony2fuji_wavelet_denoise_config wlOn{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION, sizeof(wlOn), 1, 40, 46, 50};
    sony2fuji_wavelet_denoise_config wlOff{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION, sizeof(wlOff), 0, 40, 46, 50};

    auto makeReq = [](const char* path) {
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW; req.input_path = path;
        req.temperature = 6500; req.brightness = req.contrast = req.saturation = 1;
        req.wb_mode = SONY2FUJI_WB_CAMERA; req.intent = SONY2FUJI_INTENT_PREVIEW;
        req.size_mode = SONY2FUJI_SIZE_NATIVE; req.preview_long_edge = 128;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGB8;
        return req;
    };
    auto render = [&](sony2fuji_session* s, const char* path) {
        auto req = makeReq(path);
        sony2fuji_buffer buf{};
        assert(sony2fuji_process(s, &req, &buf) == SONY2FUJI_STATUS_OK);
        std::vector<uint8_t> pixels(static_cast<const uint8_t*>(buf.data),
                                    static_cast<const uint8_t*>(buf.data) + buf.size_bytes);
        sony2fuji_release_buffer(&buf);
        return pixels;
    };
    auto evictPreviewAndRawCaches = [&]() {
        assert(sony2fuji_session_set_wavelet_denoise(session, &wlOff) == SONY2FUJI_STATUS_OK);
        for (const auto& ep : evictPaths) (void)render(session, ep.c_str());
        assert(sony2fuji_session_set_wavelet_denoise(session, &wlOn) == SONY2FUJI_STATUS_OK);
    };

    assert(sony2fuji_session_set_wavelet_denoise(session, &wlOn) == SONY2FUJI_STATUS_OK);
    const auto firstPixels = render(session, targetPath.c_str());
    float ev1 = 0, meta = 0;
    assert(sony2fuji_session_get_raw_exposure(session, &ev1, &meta) == SONY2FUJI_STATUS_OK);

    evictPreviewAndRawCaches();
    const auto beforeControl = waveletCacheDiagnostics(session);
    const auto controlPixels = render(session, targetPath.c_str());
    const auto afterControl = waveletCacheDiagnostics(session);
    assert(controlPixels == firstPixels);
    assert(afterControl.outputHits == beforeControl.outputHits + 1);
    assert(afterControl.filterRuns == beforeControl.filterRuns);

    evictPreviewAndRawCaches();
    {
        std::fstream patch(target.path, std::ios::binary | std::ios::in | std::ios::out);
        assert(patch.good());
        patch.seekp(std::streamoff(target.thumbOffset));
        std::vector<uint8_t> brighter(target.thumbBytes, 180);
        patch.write(reinterpret_cast<const char*>(brighter.data()), std::streamsize(brighter.size()));
        assert(patch.good());
    }
    std::filesystem::last_write_time(target.path, origStamp);
    assert(std::filesystem::file_size(target.path) == origSize);
    assert(std::filesystem::last_write_time(target.path) == origStamp);

    const auto beforeChange = waveletCacheDiagnostics(session);
    const auto updatedPixels = render(session, targetPath.c_str());
    const auto afterChange = waveletCacheDiagnostics(session);
    float ev2 = 0;
    assert(sony2fuji_session_get_raw_exposure(session, &ev2, &meta) == SONY2FUJI_STATUS_OK);
    assert(ev2 > ev1 + 1.0f);
    assert(afterChange.outputHits == beforeChange.outputHits);
    assert(afterChange.analysisHits == beforeChange.analysisHits);
    assert(afterChange.filterRuns == beforeChange.filterRuns + 1);
    assert(updatedPixels != firstPixels);

    sony2fuji_session* fresh = nullptr;
    assert(sony2fuji_session_create(&fresh) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_gpu_config(fresh, &gpu) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_viewport_preview(fresh, viewport ? 1 : 0) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_raw_exposure_mode(fresh, SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_wavelet_denoise(fresh, &wlOn) == SONY2FUJI_STATUS_OK);
    const auto expectedPixels = render(fresh, targetPath.c_str());
    assert(updatedPixels == expectedPixels);
    sony2fuji_session_destroy(fresh);
    sony2fuji_session_destroy(session);
}

void checkRoiWaveletDenoiseCache(const std::filesystem::path& dir) {
    constexpr int rawW = 640, rawH = 480;
    auto makeCfa = [&](uint32_t seed) {
        std::vector<uint16_t> cfa(size_t(rawW) * size_t(rawH), 0);
        for (int y = 0; y < rawH; ++y) {
            for (int x = 0; x < rawW; ++x) {
                uint32_t h = (uint32_t(x) * 73856093u) ^ (uint32_t(y) * 19349663u) ^ seed;
                h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15;
                cfa[size_t(y) * rawW + x] = static_cast<uint16_t>(600 + ((x * 5 + y * 3) % 1400) + (h & 511u));
            }
        }
        return cfa;
    };
    const auto dngA = dir / "roi_wavelet_a.dng";
    const auto dngB = dir / "roi_wavelet_b.dng";
    writeSyntheticPreviewDng(dngA, makeCfa(11u), rawW, rawH, 96);
    writeSyntheticPreviewDng(dngB, makeCfa(97u), rawW, rawH, 128);

    auto makeReq = [](const std::string& path) {
        RenderParams req;
        req.inputType = RenderInputType::Raw;
        req.inputPath = path;
        req.wbMode = RenderWhiteBalanceMode::Camera;
        req.intent = RenderIntent::Preview;
        req.sizeMode = RenderSizeMode::Native;
        req.previewLongEdge = 1600;
        req.outputTarget = RenderOutputTarget::Buffer;
        req.outputFormat = RenderOutputFormat::RGB8;
        return req;
    };
    auto renderPipe = [](Pipeline& p, const RenderParams& req) {
        OwnedPixelBuffer buf;
        assert(p.process(req, &buf) == RenderStatus::Ok);
        const auto* bytes = static_cast<const uint8_t*>(buf.data);
        return std::vector<uint8_t>(bytes, bytes + buf.sizeBytes);
    };
    auto renderFresh = [&](const RenderParams& req, ProcessingVersion ver,
                           int luma, int chroma, int coarse,
                           const Pipeline::ViewportRoiConfig& roi, GpuMode mode) {
        Pipeline f;
        f.setGpuConfig(mode);
        f.setProcessingVersion(ver);
        f.setWaveletDenoise(true, luma, chroma, coarse);
        f.setViewportRoi(roi);
        return renderPipe(f, req);
    };

    Pipeline pipe;
    pipe.setGpuConfig(GpuMode::Off);
    pipe.setProcessingVersion(ProcessingVersion::BasicV5);
    pipe.setWaveletDenoise(true, 0, 10, 0);
    Pipeline::ViewportRoiConfig roi{true, 0.05, 0.05, 0.35, 0.35, 512};
    pipe.setViewportRoi(roi);

    auto req = makeReq(dngA.string());
    const auto basePx = renderPipe(pipe, req);
    auto d0 = pipe.waveletCacheDiagnostics();
    assert(d0.filterRuns == 1 && d0.outputHits == 0 && d0.previewBytes > 0);
    assert(d0.previewBytes <= WaveletRenderCache::defaultPreviewBudget);
    assert(basePx == renderFresh(req, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Off));

    // Post-denoise sliders (exposure, contrast, highlights) must hit ROI wavelet cache.
    req.exposureEV = 0.65f;
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Off));
    req.contrast = 1.25f;
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Off));
    req.highlights = -0.55f;
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Off));
    auto d1 = pipe.waveletCacheDiagnostics();
    assert(d1.filterRuns == 1 && d1.outputHits == 3);

    // Wavelet strength, WB, ROI pan, version switch, backend change must invalidate.
    pipe.setWaveletDenoise(true, 0, 46, 0);
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::BasicV5, 0, 46, 0, roi, GpuMode::Off));
    assert(pipe.waveletCacheDiagnostics().filterRuns == 2);

    req.wbMode = RenderWhiteBalanceMode::Temperature; req.temperature = 4200.0f; req.tint = 15.0f;
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::BasicV5, 0, 46, 0, roi, GpuMode::Off));
    assert(pipe.waveletCacheDiagnostics().filterRuns == 3);

    roi = {true, 0.55, 0.55, 0.85, 0.85, 512};
    pipe.setViewportRoi(roi);
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::BasicV5, 0, 46, 0, roi, GpuMode::Off));
    assert(pipe.waveletCacheDiagnostics().filterRuns == 4);

    pipe.setProcessingVersion(ProcessingVersion::FrontEndV4);
    assert(pipe.waveletCacheDiagnostics().previewBytes == 0);
    assert(renderPipe(pipe, req) == renderFresh(req, ProcessingVersion::FrontEndV4, 0, 46, 0, roi, GpuMode::Off));
    assert(pipe.waveletCacheDiagnostics().filterRuns == 5);

    // Workspace release, cache release, and photo switch must clear ROI cache.
    pipe.releaseWorkspaces();
    assert(pipe.waveletCacheDiagnostics().previewBytes == 0);
    renderPipe(pipe, req);
    assert(pipe.waveletCacheDiagnostics().filterRuns == 6);

    pipe.releaseCaches();
    assert(pipe.waveletCacheDiagnostics().previewBytes == 0);
    renderPipe(pipe, req);
    assert(pipe.waveletCacheDiagnostics().filterRuns == 7);

    auto reqB = makeReq(dngB.string());
    assert(renderPipe(pipe, reqB) == renderFresh(reqB, ProcessingVersion::FrontEndV4, 0, 46, 0, roi, GpuMode::Off));
    assert(pipe.waveletCacheDiagnostics().filterRuns == 8);

    // Backend switch (CPU -> Auto) must not silently reuse CPU slot as GPU.
    const uint64_t runsBeforeAuto = pipe.waveletCacheDiagnostics().filterRuns;
    pipe.setGpuConfig(GpuMode::Auto);
    renderPipe(pipe, reqB);
    const uint64_t runsAfterAutoFirst = pipe.waveletCacheDiagnostics().filterRuns;
    assert(runsAfterAutoFirst > runsBeforeAuto);
    const uint64_t autoHitsBefore = pipe.waveletCacheDiagnostics().outputHits;
    reqB.exposureEV = -0.35f;
    renderPipe(pipe, reqB);
    assert(pipe.waveletCacheDiagnostics().filterRuns == runsAfterAutoFirst);
    assert(pipe.waveletCacheDiagnostics().outputHits == autoHitsBefore + 1);

    // Auto/GPU session ROI cache hits on post-denoise drags must match fresh render bit-for-bit.
    Pipeline gpuPipe;
    gpuPipe.setGpuConfig(GpuMode::Auto);
    gpuPipe.setProcessingVersion(ProcessingVersion::BasicV5);
    gpuPipe.setWaveletDenoise(true, 0, 10, 0);
    gpuPipe.setViewportRoi(roi);
    auto gReq = makeReq(dngA.string());
    assert(renderPipe(gpuPipe, gReq) == renderFresh(gReq, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Auto));
    const uint64_t gpuRunsAfterFirst = gpuPipe.waveletCacheDiagnostics().filterRuns;
    assert(gpuRunsAfterFirst >= 1);
    gReq.exposureEV = 0.5f;
    assert(renderPipe(gpuPipe, gReq) == renderFresh(gReq, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Auto));
    gReq.highlights = -0.4f;
    assert(renderPipe(gpuPipe, gReq) == renderFresh(gReq, ProcessingVersion::BasicV5, 0, 10, 0, roi, GpuMode::Auto));
    assert(gpuPipe.waveletCacheDiagnostics().filterRuns == gpuRunsAfterFirst && gpuPipe.waveletCacheDiagnostics().outputHits == 2);

    // Non-RAW DisplayBuffer ROI must also cache wavelet output across post-denoise edits.
    std::vector<uint8_t> rgb(size_t(rawW) * size_t(rawH) * 3u);
    for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<uint8_t>((i * 37u + (i / 3u)) & 0xffu);
    Pipeline dispPipe;
    dispPipe.setGpuConfig(GpuMode::Off);
    dispPipe.setProcessingVersion(ProcessingVersion::BasicV5);
    dispPipe.setWaveletDenoise(true, 0, 20, 0);
    dispPipe.setViewportRoi(roi);
    RenderParams dReq;
    dReq.inputType = RenderInputType::DisplayBuffer;
    dReq.inputPixels = rgb.data(); dReq.inputWidth = rawW; dReq.inputHeight = rawH;
    dReq.inputPixelFormat = PixelBufferFormat::RGB8; dReq.inputColorSpace = ColorSpace::sRGB;
    dReq.intent = RenderIntent::Preview; dReq.previewLongEdge = 1600;
    dReq.outputTarget = RenderOutputTarget::Buffer; dReq.outputFormat = RenderOutputFormat::RGB8;
    const auto dispFirst = renderPipe(dispPipe, dReq);
    assert(dispPipe.waveletCacheDiagnostics().filterRuns == 1);
    dReq.exposureEV = 0.5f;
    assert(renderPipe(dispPipe, dReq) == renderFresh(dReq, ProcessingVersion::BasicV5, 0, 20, 0, roi, GpuMode::Off));
    assert(dispPipe.waveletCacheDiagnostics().filterRuns == 1 && dispPipe.waveletCacheDiagnostics().outputHits == 1);
    rgb[rawW * 60 * 3] ^= 0x7fu;
    assert(renderPipe(dispPipe, dReq) != dispFirst);
    assert(dispPipe.waveletCacheDiagnostics().filterRuns == 2);

    // When wavelet halo clamps srcRect to full image bounds on both sides, panning or flipping
    // changes stageRect origin while srcRect and stageRect dimensions stay identical; ROI cache
    // key must include stageRect so every pan/flip matches a fresh render bit-for-bit.
    {
        const int smallW = 280, smallH = 200;
        std::vector<uint16_t> smallCfa(size_t(smallW) * size_t(smallH), 0);
        for (int y = 0; y < smallH; ++y) {
            for (int x = 0; x < smallW; ++x) {
                uint32_t h = (uint32_t(x) * 2654435761u) ^ (uint32_t(y) * 2246822519u) ^ 73u;
                h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15;
                smallCfa[size_t(y) * smallW + x] = static_cast<uint16_t>(500 + x * 4 + y * 5 + (h & 255u));
            }
        }
        const auto dngSmall = dir / "roi_wavelet_clamped.dng";
        writeSyntheticPreviewDng(dngSmall, smallCfa, smallW, smallH, 96);

        auto renderFreshGeom = [&](const Pipeline::ViewportRoiConfig& r, const GeometryOptions& g) {
            Pipeline f;
            f.setGpuConfig(GpuMode::Off);
            f.setProcessingVersion(ProcessingVersion::BasicV5);
            f.setWaveletDenoise(true, 0, 10, 0);
            f.setGeometry(g);
            f.setViewportRoi(r);
            return renderPipe(f, makeReq(dngSmall.string()));
        };

        Pipeline clampedPipe;
        clampedPipe.setGpuConfig(GpuMode::Off);
        clampedPipe.setProcessingVersion(ProcessingVersion::BasicV5);
        clampedPipe.setWaveletDenoise(true, 0, 10, 0);
        auto cReq = makeReq(dngSmall.string());
        GeometryOptions geom{};

        const Pipeline::ViewportRoiConfig roi1{true, 0.10, 0.10, 0.50, 0.50, 512};
        clampedPipe.setGeometry(geom);
        clampedPipe.setViewportRoi(roi1);
        const auto px1 = renderPipe(clampedPipe, cReq);
        assert(px1 == renderFreshGeom(roi1, geom));

        // Pan to same-sized ROI while srcRect stays clamped to [0,0,280,200].
        const Pipeline::ViewportRoiConfig roi2{true, 0.45, 0.40, 0.85, 0.80, 512};
        clampedPipe.setViewportRoi(roi2);
        const auto pxPan = renderPipe(clampedPipe, cReq);
        assert(pxPan == renderFreshGeom(roi2, geom));

        // Horizontal flip changes stageRect.x0/x1 with same width/height.
        geom.flip_horizontal = true;
        clampedPipe.setGeometry(geom);
        const auto pxFlipH = renderPipe(clampedPipe, cReq);
        assert(pxFlipH == renderFreshGeom(roi2, geom));

        // Vertical flip changes stageRect.y0/y1 with same width/height.
        geom.flip_vertical = true;
        clampedPipe.setGeometry(geom);
        const auto pxFlipV = renderPipe(clampedPipe, cReq);
        assert(pxFlipV == renderFreshGeom(roi2, geom));
    }

    // Depth-3 color-only (luma=0, coarse=0) analysis upgrading to depth-6 (luma>0, coarse>0)
    // must match fresh depth-6 renders bit-for-bit on both full-frame and ROI paths (CPU & Auto).
    for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
        Pipeline p; p.setGpuConfig(mode); p.setProcessingVersion(ProcessingVersion::BasicV5);
        p.setWaveletDenoise(true, 0, 10, 0);
        auto r = makeReq(dngA.string()); r.previewLongEdge = 0;
        assert(renderPipe(p, r) == renderFresh(r, ProcessingVersion::BasicV5, 0, 10, 0, {}, mode));
        p.setWaveletDenoise(true, 15, 46, 50);
        assert(renderPipe(p, r) == renderFresh(r, ProcessingVersion::BasicV5, 15, 46, 50, {}, mode));
        p.setViewportRoi(roi);
        p.setWaveletDenoise(true, 0, 10, 0);
        assert(renderPipe(p, r) == renderFresh(r, ProcessingVersion::BasicV5, 0, 10, 0, roi, mode));
        p.setWaveletDenoise(true, 15, 46, 50);
        assert(renderPipe(p, r) == renderFresh(r, ProcessingVersion::BasicV5, 15, 46, 50, roi, mode));
    }
}

}

int main(int argc, char** argv) {
    WaveletRenderCache small(256);
    ImageData pixels(4,4);
    WaveletDenoiseOptions options{true,40,46,50};
    auto& a=small.select("a",true);
    small.store(a,pixels,options,GpuMode::Off);
    auto& b=small.select("b",true);
    small.store(b,pixels,options,GpuMode::Off);
    assert(small.previewBytes()<=256 && a.image.pixels.empty() && !b.image.pixels.empty());
    auto& r=small.selectRoi("roi-1");
    small.store(r,pixels,options,GpuMode::Off,true,7u);
    assert(small.previewBytes()<=256 && b.image.pixels.empty() && !r.image.pixels.empty() && r.gpuRevision==7u);
    small.clearRoi();
    assert(small.previewBytes()==0 && r.image.pixels.empty());
    auto& exact=small.select("exact",false);
    small.store(exact,pixels,options,GpuMode::Off);
    ImageData oversized(9,9);
    auto& tooLarge = small.select("oversized",false);
    small.store(tooLarge,oversized,options,GpuMode::Off);
    assert(tooLarge.image.pixels.empty() && !tooLarge.completed);
    small.store(small.select("exact",false),pixels,options,GpuMode::Off);
    small.select("c",true);
    assert(!small.select("exact",false).image.pixels.empty());

    {
        TempDir tmp;
        checkResidentFbddAnchorConsistency(tmp.path);
        checkWaveletCacheInvalidatesOnBaselineChange(tmp.path, true);
        checkWaveletCacheInvalidatesOnBaselineChange(tmp.path, false);
        checkRoiWaveletDenoiseCache(tmp.path);
    }

    if (argc < 2) {
        std::cout<<"PASS: cache slots, preview budget, FBDD anchor key, and baseline EV cache invalidation\n";
        return 0;
    }

    const char* argRaw = *argv[1] ? argv[1] : nullptr;
    const char* envRaw = std::getenv("RAWLAB_TEST_RAW");
    if (envRaw && !*envRaw) envRaw = nullptr;
    const char* rawPath = argRaw ? argRaw : envRaw;
    if (!rawPath) {
        std::cout << "SKIP wavelet_exposure_cache: supply SONY2FUJI_TEST_RAW or RAWLAB_TEST_RAW\n";
        return 77;
    }
    if (!std::filesystem::is_regular_file(std::filesystem::u8path(rawPath))) {
        std::cerr << "FAIL wavelet_exposure_cache: RAW sample does not exist: " << rawPath << '\n';
        return 1;
    }

    checkPreviewExposureRoundTrip(rawPath, true, false, 2);
    checkPreviewExposureRoundTrip(rawPath, true, true, 2);
    checkPreviewExposureRoundTrip(rawPath, false, false, 2);
    checkPreviewExposureRoundTrip(rawPath, true, false, 1);

    sony2fuji_session* session=nullptr;
    assert(sony2fuji_session_create(&session)==SONY2FUJI_STATUS_OK);
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION,sizeof(gpu),SONY2FUJI_GPU_OFF};
    assert(sony2fuji_session_set_gpu_config(session,&gpu)==SONY2FUJI_STATUS_OK);
    sony2fuji_wavelet_denoise_config config{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION,sizeof(config),1,40,46,50};
    assert(sony2fuji_session_set_wavelet_denoise(session,&config)==SONY2FUJI_STATUS_OK);
    const std::string path=rawPath;
    sony2fuji_request request{};
    request.version=SONY2FUJI_REQUEST_VERSION; request.struct_size=sizeof(request);
    request.input_type=SONY2FUJI_INPUT_RAW; request.input_path=path.c_str();
    request.temperature=6500; request.brightness=request.contrast=request.saturation=1;
    request.wb_mode=SONY2FUJI_WB_CAMERA; request.intent=SONY2FUJI_INTENT_FINAL;
    request.size_mode=SONY2FUJI_SIZE_NATIVE; request.output_target=SONY2FUJI_TARGET_BUFFER;
    request.output_format=SONY2FUJI_OUTPUT_RGB8;
    auto render=[&]() {
        sony2fuji_buffer buffer{};
        assert(sony2fuji_process(session,&request,&buffer)==SONY2FUJI_STATUS_OK);
        const auto* bytes=static_cast<const uint8_t*>(buffer.data);
        std::vector<uint8_t> result(bytes,bytes+buffer.size_bytes);
        sony2fuji_release_buffer(&buffer);
        return result;
    };
    const auto native=render();
    const uint64_t finalRecomputes = nativeOutputFitsCache(session) ? 0 : 1;
    assert(waveletCacheDiagnostics(session).filterRuns==1);
    assert(sony2fuji_session_set_viewport_preview(session,1)==SONY2FUJI_STATUS_OK);
    request.intent=SONY2FUJI_INTENT_PREVIEW; request.preview_long_edge=16;
    const auto preview=render();
    request.preview_long_edge=24; render();
    assert(waveletCacheDiagnostics(session).filterRuns==3);
    request.preview_long_edge=16;
    assert(render()==preview && waveletCacheDiagnostics(session).filterRuns==3);
    request.exposure_ev=.5f; request.contrast=1.2f; render();
    assert(waveletCacheDiagnostics(session).filterRuns==3);
    request.exposure_ev=0; request.contrast=1;
    request.intent=SONY2FUJI_INTENT_FINAL;
    assert(render()==native);
    auto stats=waveletCacheDiagnostics(session);
    assert(stats.filterRuns==3 + finalRecomputes && stats.analysisHits==finalRecomputes &&
           stats.outputHits==3 - finalRecomputes);
    std::cout << (finalRecomputes ? "Oversized FINAL recomputed with cached analysis" : "FINAL reused cached output")
              << " and matched the original pixels\n";
    config.chroma=72;
    assert(sony2fuji_session_set_wavelet_denoise(session,&config)==SONY2FUJI_STATUS_OK);
    render();
    stats=waveletCacheDiagnostics(session);
    assert(stats.filterRuns==4 + finalRecomputes && stats.analysisHits==1 + finalRecomputes &&
           stats.outputHits==3 - finalRecomputes);
    request.wb_mode=SONY2FUJI_WB_TEMPERATURE; request.temperature=8000; render();
    stats=waveletCacheDiagnostics(session);
    assert(stats.filterRuns==5 + finalRecomputes && stats.analysisHits==1 + finalRecomputes);
    gpu.mode=SONY2FUJI_GPU_AUTO;
    assert(sony2fuji_session_set_gpu_config(session,&gpu)==SONY2FUJI_STATUS_OK);
    render();
    stats=waveletCacheDiagnostics(session);
    assert(stats.filterRuns==6 + finalRecomputes && stats.analysisHits==2 + finalRecomputes);
    assert(stats.previewBytes<=WaveletRenderCache::defaultPreviewBudget);
    sony2fuji_session_destroy(session);
    std::cout<<"PASS: real wavelet call counts, exact/preview slots, size A-B-A, post-filter edits, analysis and backend isolation, memory budget\n";
}
