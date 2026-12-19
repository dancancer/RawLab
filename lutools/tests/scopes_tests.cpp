#include "sony2fuji/ffi/sony2fuji_c.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& msg) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
}

void require(bool cond, const std::string& msg) {
    if (!cond) {
        fail(msg);
    }
}

void requireNear(double actual, double expected, double tol, const std::string& msg) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > tol) {
        fail(msg + " (actual=" + std::to_string(actual) +
             ", expected=" + std::to_string(expected) + ")");
    }
}

sony2fuji_scopes_config_v1 makeDefaultConfig() {
    sony2fuji_scopes_config_v1 cfg{};
    cfg.version = SONY2FUJI_SCOPES_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.flags = SONY2FUJI_SCOPES_LUMA_WAVEFORM |
                SONY2FUJI_SCOPES_RGB_PARADE |
                SONY2FUJI_SCOPES_VECTORSCOPE;
    cfg.waveform_cols = 256;
    cfg.waveform_rows = 256;
    cfg.parade_cols = 256;
    cfg.parade_rows = 256;
    cfg.vectorscope_size = 129;
    cfg.tone_curve_sample_mode = SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT;
    return cfg;
}

sony2fuji_scopes_result_v1 makeDefaultResult(
    std::vector<float>& wf,
    std::vector<float>& pr,
    std::vector<float>& pg,
    std::vector<float>& pb,
    std::vector<float>& vec,
    std::vector<sony2fuji_scope_waveform_col_stats_v1>* colStats = nullptr
) {
    sony2fuji_scopes_result_v1 res{};
    res.version = SONY2FUJI_SCOPES_RESULT_VERSION;
    res.struct_size = sizeof(res);
    res.luma_waveform = wf.empty() ? nullptr : wf.data();
    res.luma_waveform_capacity = static_cast<uint32_t>(wf.size());
    res.parade_r = pr.empty() ? nullptr : pr.data();
    res.parade_g = pg.empty() ? nullptr : pg.data();
    res.parade_b = pb.empty() ? nullptr : pb.data();
    res.parade_capacity = static_cast<uint32_t>(pr.size());
    res.vectorscope = vec.empty() ? nullptr : vec.data();
    res.vectorscope_capacity = static_cast<uint32_t>(vec.size());
    if (colStats && !colStats->empty()) {
        res.waveform_col_stats = colStats->data();
        res.waveform_col_stats_capacity = static_cast<uint32_t>(colStats->size());
    }
    return res;
}

std::vector<uint8_t> makeBufferFromRgb8(
    const std::vector<uint8_t>& rgb,
    uint32_t width,
    uint32_t height,
    sony2fuji_pixel_format fmt,
    uint32_t extraStrideBytes,
    sony2fuji_buffer& outBuf
) {
    uint32_t bpp = 3;
    switch (fmt) {
        case SONY2FUJI_PIXEL_RGB8: bpp = 3; break;
        case SONY2FUJI_PIXEL_RGBA8: bpp = 4; break;
        case SONY2FUJI_PIXEL_BGRA8: bpp = 4; break;
        case SONY2FUJI_PIXEL_RGBA16: bpp = 8; break;
        default: fail("unexpected pixel format in test helper");
    }
    const uint32_t stride = width * bpp + extraStrideBytes;
    std::vector<uint8_t> bytes(static_cast<size_t>(stride) * height, 0x5Au);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* dstRow = bytes.data() + static_cast<size_t>(y) * stride;
        for (uint32_t x = 0; x < width; ++x) {
            const size_t sIdx = (static_cast<size_t>(y) * width + x) * 3u;
            const uint8_t r = rgb[sIdx + 0];
            const uint8_t g = rgb[sIdx + 1];
            const uint8_t b = rgb[sIdx + 2];
            uint8_t* px = dstRow + static_cast<size_t>(x) * bpp;
            if (fmt == SONY2FUJI_PIXEL_RGB8) {
                px[0] = r;
                px[1] = g;
                px[2] = b;
            } else if (fmt == SONY2FUJI_PIXEL_RGBA8) {
                px[0] = r;
                px[1] = g;
                px[2] = b;
                px[3] = 255;
            } else if (fmt == SONY2FUJI_PIXEL_BGRA8) {
                px[0] = b;
                px[1] = g;
                px[2] = r;
                px[3] = 255;
            } else if (fmt == SONY2FUJI_PIXEL_RGBA16) {
                const uint16_t r16 = static_cast<uint16_t>(r) * 257u;
                const uint16_t g16 = static_cast<uint16_t>(g) * 257u;
                const uint16_t b16 = static_cast<uint16_t>(b) * 257u;
                px[0] = static_cast<uint8_t>(r16 & 0xFFu);
                px[1] = static_cast<uint8_t>((r16 >> 8) & 0xFFu);
                px[2] = static_cast<uint8_t>(g16 & 0xFFu);
                px[3] = static_cast<uint8_t>((g16 >> 8) & 0xFFu);
                px[4] = static_cast<uint8_t>(b16 & 0xFFu);
                px[5] = static_cast<uint8_t>((b16 >> 8) & 0xFFu);
                px[6] = 0xFFu;
                px[7] = 0xFFu;
            }
        }
    }
    outBuf = {};
    outBuf.size_bytes = bytes.size();
    outBuf.width = width;
    outBuf.height = height;
    outBuf.stride_bytes = stride;
    outBuf.pixel_format = fmt;
    return bytes;
}

void testGrayscaleRampAndColStats() {
    const uint32_t w = 256;
    const uint32_t h = 16;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t v = static_cast<uint8_t>(x);
            const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
            rgb[idx + 0] = v;
            rgb[idx + 1] = v;
            rgb[idx + 2] = v;
        }
    }

    sony2fuji_buffer buf{};
    auto storage = makeBufferFromRgb8(rgb, w, h, SONY2FUJI_PIXEL_RGBA8, 0, buf);
    buf.data = storage.data();

    auto cfg = makeDefaultConfig();
    cfg.flags |= SONY2FUJI_SCOPES_WAVEFORM_STATS;
    std::vector<float> wf(256u * 256u, -1.0f);
    std::vector<float> pr(256u * 256u, -1.0f);
    std::vector<float> pg(256u * 256u, -1.0f);
    std::vector<float> pb(256u * 256u, -1.0f);
    std::vector<float> vec(129u * 129u, -1.0f);
    std::vector<sony2fuji_scope_waveform_col_stats_v1> colStats(256);
    auto res = makeDefaultResult(wf, pr, pg, pb, vec, &colStats);

    require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
            "grayscale ramp compute_scopes succeeds");
    require(res.sampled_width == w && res.sampled_height == h && res.effective_stride == 1u,
            "grayscale ramp reports exact sampling metadata");
    require(res.sampled_pixels == static_cast<uint64_t>(w) * h, "sampled_pixels exact");

    for (uint32_t row = 0; row < 256; ++row) {
        for (uint32_t col = 0; col < 256; ++col) {
            const float expected = (row == col) ? 1.0f : 0.0f;
            const size_t idx = static_cast<size_t>(row) * 256u + col;
            requireNear(wf[idx], expected, 1e-6, "waveform diagonal");
            requireNear(pr[idx], expected, 1e-6, "parade R diagonal");
            requireNear(pg[idx], expected, 1e-6, "parade G diagonal");
            requireNear(pb[idx], expected, 1e-6, "parade B diagonal");
        }
    }

    // Center of 129x129 vectorscope is (64, 64)
    for (uint32_t y = 0; y < 129; ++y) {
        for (uint32_t x = 0; x < 129; ++x) {
            const float expected = (x == 64 && y == 64) ? 1.0f : 0.0f;
            requireNear(vec[static_cast<size_t>(y) * 129u + x], expected, 1e-6,
                        "neutral ramp lands exclusively at vectorscope center");
        }
    }

    for (uint32_t col = 0; col < 256; ++col) {
        const double expected = static_cast<double>(col) / 255.0;
        requireNear(colStats[col].min_luma, expected, 1e-5, "colStats min");
        requireNear(colStats[col].p10_luma, expected, 1e-5, "colStats p10");
        requireNear(colStats[col].p50_luma, expected, 1e-5, "colStats p50");
        requireNear(colStats[col].p90_luma, expected, 1e-5, "colStats p90");
        requireNear(colStats[col].max_luma, expected, 1e-5, "colStats max");
        requireNear(colStats[col].mean_luma, expected, 1e-5, "colStats mean");
    }

    // Also verify vertical column quantiles with asymmetric 11-row column [0..10] / 10.
    const uint32_t vh = 11;
    const uint32_t vw = 4;
    std::vector<uint8_t> vrgb(static_cast<size_t>(vw) * vh * 3u);
    for (uint32_t y = 0; y < vh; ++y) {
        const uint8_t val = static_cast<uint8_t>(std::lround((static_cast<double>(y) / 10.0) * 255.0));
        for (uint32_t x = 0; x < vw; ++x) {
            const size_t idx = (static_cast<size_t>(y) * vw + x) * 3u;
            vrgb[idx + 0] = val;
            vrgb[idx + 1] = val;
            vrgb[idx + 2] = val;
        }
    }
    sony2fuji_buffer vbuf{};
    auto vstorage = makeBufferFromRgb8(vrgb, vw, vh, SONY2FUJI_PIXEL_RGB8, 0, vbuf);
    vbuf.data = vstorage.data();
    cfg.flags = SONY2FUJI_SCOPES_WAVEFORM_STATS;
    cfg.waveform_cols = 4;
    std::vector<sony2fuji_scope_waveform_col_stats_v1> vstats(4);
    sony2fuji_scopes_result_v1 vres{};
    vres.version = SONY2FUJI_SCOPES_RESULT_VERSION;
    vres.struct_size = sizeof(vres);
    vres.waveform_col_stats = vstats.data();
    vres.waveform_col_stats_capacity = static_cast<uint32_t>(vstats.size());
    require(sony2fuji_compute_scopes(&vbuf, &cfg, &vres) == SONY2FUJI_STATUS_OK,
            "vertical gradient colStats succeeds");
    requireNear(vstats[0].min_luma, 0.0, 1e-5, "vstats min");
    requireNear(vstats[0].p10_luma, 26.0 / 255.0, 1e-5, "vstats p10");
    requireNear(vstats[0].p50_luma, 128.0 / 255.0, 1e-5, "vstats p50");
    requireNear(vstats[0].p90_luma, 230.0 / 255.0, 1e-5, "vstats p90");
    requireNear(vstats[0].max_luma, 1.0, 1e-5, "vstats max");
    requireNear(vstats[0].mean_luma, 0.5, 5e-3, "vstats mean");
}

void testPrimariesColorCheckerAndRatio() {
    // 4x1 image with 3 Red pixels (255,0,0) and 1 Blue pixel (0,0,255):
    // Checks 3:1 density ratio and exact primary target positions on Vectorscope + Parade.
    const uint32_t w = 4;
    const uint32_t h = 1;
    const std::vector<uint8_t> rgb = {
        255, 0, 0,
        255, 0, 0,
        255, 0, 0,
        0,   0, 255,
    };
    sony2fuji_buffer buf{};
    auto storage = makeBufferFromRgb8(rgb, w, h, SONY2FUJI_PIXEL_RGB8, 0, buf);
    buf.data = storage.data();

    auto cfg = makeDefaultConfig();
    cfg.waveform_cols = 4;
    cfg.waveform_rows = 256;
    cfg.parade_cols = 4;
    cfg.parade_rows = 256;
    cfg.vectorscope_size = 256;

    std::vector<float> wf(4u * 256u);
    std::vector<float> pr(4u * 256u);
    std::vector<float> pg(4u * 256u);
    std::vector<float> pb(4u * 256u);
    std::vector<float> vec(256u * 256u);
    auto res = makeDefaultResult(wf, pr, pg, pb, vec);

    require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
            "primary 3:1 test succeeds");

    const uint32_t redTargetX = static_cast<uint32_t>(std::floor(res.vectorscope_targets[0].x_100 * 256.0f));
    const uint32_t redTargetY = static_cast<uint32_t>(std::floor(res.vectorscope_targets[0].y_100 * 256.0f));
    const uint32_t blueTargetX = static_cast<uint32_t>(std::floor(res.vectorscope_targets[4].x_100 * 256.0f));
    const uint32_t blueTargetY = static_cast<uint32_t>(std::floor(res.vectorscope_targets[4].y_100 * 256.0f));

    requireNear(vec[static_cast<size_t>(redTargetY) * 256u + redTargetX], 1.0, 1e-6,
                "Red target bin has max normalized density 1.0");
    requireNear(vec[static_cast<size_t>(blueTargetY) * 256u + blueTargetX], 1.0 / 3.0, 1e-6,
                "Blue target bin has exact 1/3 density relative to Red");

    // Verify all 6 100% and 75% targets match Rec.709 math and skin-tone line is 123 deg.
    const double dx = static_cast<double>(res.skin_line_x1) - static_cast<double>(res.skin_line_x0);
    const double dy = static_cast<double>(res.skin_line_y0) - static_cast<double>(res.skin_line_y1);
    const double angleDeg = std::atan2(dy, dx) * (180.0 / 3.14159265358979323846);
    requireNear(angleDeg, 123.0, 1e-4, "skin-tone I-line angle is 123 degrees in (Cb, Cr)");
    requireNear(std::hypot(dx, dy), 0.5, 1e-5, "skin-tone line reaches radius 0.5");

    // ColorChecker patches: Neutral 5, Light Skin, Foliage, Blue Sky.
    struct Patch { uint8_t r, g, b; };
    const std::array<Patch, 6> patches = {{
        {122, 122, 121}, // Neutral 5
        {194, 150, 130}, // Light Skin
        {87,  108, 67},  // Foliage
        {98,  122, 157}, // Blue Sky
        {175, 54,  60},  // Red
        {231, 199, 31},  // Yellow
    }};
    for (size_t i = 0; i < patches.size(); ++i) {
        sony2fuji_scope_probe_result_v1 p{};
        const double r = patches[i].r / 255.0;
        const double g = patches[i].g / 255.0;
        const double b = patches[i].b / 255.0;
        require(sony2fuji_scopes_project_rgb(
                    static_cast<float>(r), static_cast<float>(g), static_cast<float>(b),
                    0.5f, nullptr, SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT, &p) == SONY2FUJI_STATUS_OK,
                "ColorChecker patch project_rgb succeeds");
        const double expectedLuma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        const double expectedCb = (b - expectedLuma) / 1.8556;
        const double expectedCr = (r - expectedLuma) / 1.5748;
        requireNear(p.luma, expectedLuma, 1e-5, "ColorChecker luma");
        requireNear(p.cb, expectedCb, 1e-5, "ColorChecker cb");
        requireNear(p.cr, expectedCr, 1e-5, "ColorChecker cr");
        requireNear(p.vectorscope_x, 0.5 + expectedCb * 0.8, 1e-5, "ColorChecker vx");
        requireNear(p.vectorscope_y, 0.5 - expectedCr * 0.8, 1e-5, "ColorChecker vy");
        if (i == 1) {
            // Light skin patch must fall near the 123 deg skin-tone line (within +/-10 deg).
            const double skinAngle = std::atan2(p.cr, p.cb) * (180.0 / 3.14159265358979323846);
            require(std::abs(skinAngle - 123.0) < 10.0, "Light Skin patch aligns with skin-tone line");
        }
    }
}

void testPixelFormatParityAndSmallImageUpsample() {
    // 6x4 test image with distinct colored quadrants + non-tight row stride.
    const uint32_t w = 6;
    const uint32_t h = 4;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
            rgb[idx + 0] = static_cast<uint8_t>(x * 40u + 15u);
            rgb[idx + 1] = static_cast<uint8_t>(y * 60u + 20u);
            rgb[idx + 2] = static_cast<uint8_t>((x + y) * 25u + 10u);
        }
    }

    auto runFormat = [&](sony2fuji_pixel_format fmt, uint32_t extraStride,
                         std::vector<float>& wf, std::vector<float>& pr,
                         std::vector<float>& pg, std::vector<float>& pb,
                         std::vector<float>& vec,
                         std::vector<sony2fuji_scope_waveform_col_stats_v1>& stats,
                         sony2fuji_scopes_result_v1& res) {
        sony2fuji_buffer buf{};
        auto storage = makeBufferFromRgb8(rgb, w, h, fmt, extraStride, buf);
        buf.data = storage.data();

        auto cfg = makeDefaultConfig();
        cfg.flags |= SONY2FUJI_SCOPES_WAVEFORM_STATS;
        cfg.waveform_cols = 32; // Intentionally larger than w=6 to test small-width coverage!
        cfg.waveform_rows = 64;
        cfg.parade_cols = 32;
        cfg.parade_rows = 64;
        cfg.vectorscope_size = 64;
        cfg.anchor_count = 2;
        cfg.anchors[0] = {0.2f, 0.25f, 0u, 1u};
        cfg.anchors[1] = {0.8f, 0.75f, 1u, 1u};
        cfg.live_probe = {0.5f, 0.5f, 1u, 1u};

        wf.assign(32u * 64u, 0.0f);
        pr.assign(32u * 64u, 0.0f);
        pg.assign(32u * 64u, 0.0f);
        pb.assign(32u * 64u, 0.0f);
        vec.assign(64u * 64u, 0.0f);
        stats.assign(32u, {});
        res = makeDefaultResult(wf, pr, pg, pb, vec, &stats);
        require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
                "format parity compute_scopes succeeds");
    };

    std::vector<float> wfRef, prRef, pgRef, pbRef, vecRef;
    std::vector<sony2fuji_scope_waveform_col_stats_v1> statsRef;
    sony2fuji_scopes_result_v1 resRef{};
    runFormat(SONY2FUJI_PIXEL_RGB8, 5, wfRef, prRef, pgRef, pbRef, vecRef, statsRef, resRef);

    // Every column 0..31 must be populated even when image width is 6 < 32.
    for (uint32_t col = 0; col < 32; ++col) {
        require(statsRef[col].max_luma >= statsRef[col].min_luma && statsRef[col].mean_luma > 0.0f,
                "small-width image fills every waveform column without gaps");
    }

    for (auto fmt : {SONY2FUJI_PIXEL_RGBA8, SONY2FUJI_PIXEL_BGRA8, SONY2FUJI_PIXEL_RGBA16}) {
        std::vector<float> wf, pr, pg, pb, vec;
        std::vector<sony2fuji_scope_waveform_col_stats_v1> stats;
        sony2fuji_scopes_result_v1 res{};
        runFormat(fmt, 12, wf, pr, pg, pb, vec, stats, res);
        require(wf == wfRef, "waveform exact parity across pixel formats");
        require(pr == prRef && pg == pgRef && pb == pbRef, "parade exact parity across pixel formats");
        require(vec == vecRef, "vectorscope exact parity across pixel formats");
        for (size_t i = 0; i < statsRef.size(); ++i) {
            requireNear(stats[i].min_luma, statsRef[i].min_luma, 1e-6, "colStats min parity");
            requireNear(stats[i].p50_luma, statsRef[i].p50_luma, 1e-6, "colStats p50 parity");
            requireNear(stats[i].max_luma, statsRef[i].max_luma, 1e-6, "colStats max parity");
        }
        for (size_t a = 0; a < 2; ++a) {
            requireNear(res.anchors[a].luma, resRef.anchors[a].luma, 1e-6, "anchor luma parity");
            requireNear(res.anchors[a].vectorscope_x, resRef.anchors[a].vectorscope_x, 1e-6, "anchor vx parity");
            requireNear(res.anchors[a].vectorscope_y, resRef.anchors[a].vectorscope_y, 1e-6, "anchor vy parity");
        }
        requireNear(res.live_probe.luma, resRef.live_probe.luma, 1e-6, "live probe luma parity");
        require(res.live_probe.sample_count == resRef.live_probe.sample_count, "live probe count parity");
    }
}

void testAnchorsAndToneCurveLocus() {
    // 5x5 image with distinct corners and center.
    const uint32_t w = 5;
    const uint32_t h = 5;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u, 128);
    // Top-left (0,0): dark (51, 51, 51) -> 0.2
    rgb[0] = 51; rgb[1] = 51; rgb[2] = 51;
    // Top-right (4,0): pure red (255, 0, 0)
    rgb[(4) * 3 + 0] = 255; rgb[(4) * 3 + 1] = 0; rgb[(4) * 3 + 2] = 0;
    // Bottom-left (0,4): pure green (0, 255, 0)
    rgb[(4 * 5) * 3 + 0] = 0; rgb[(4 * 5) * 3 + 1] = 255; rgb[(4 * 5) * 3 + 2] = 0;
    // Bottom-right (4,4): bright (204, 204, 204) -> 0.8
    rgb[(4 * 5 + 4) * 3 + 0] = 204; rgb[(4 * 5 + 4) * 3 + 1] = 204; rgb[(4 * 5 + 4) * 3 + 2] = 204;

    sony2fuji_buffer buf{};
    auto storage = makeBufferFromRgb8(rgb, w, h, SONY2FUJI_PIXEL_BGRA8, 0, buf);
    buf.data = storage.data();

    // Custom tone curve v2: lift midtones on Master (0.5 -> 0.72), adjust Red/Blue.
    sony2fuji_tone_curve_set_v2_config tc{};
    tc.version = SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION;
    tc.struct_size = sizeof(tc);
    tc.apply_to_luminosity = 0;
    for (int i = 0; i < 4; ++i) {
        tc.curves[i].version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
        tc.curves[i].struct_size = sizeof(tc.curves[i]);
        tc.curves[i].mode = SONY2FUJI_CURVE_LEGACY;
    }
    tc.curves[0].mode = SONY2FUJI_CURVE_CUSTOM;
    tc.curves[0].count = 3;
    tc.curves[0].points[0] = {0.0, 0.05};
    tc.curves[0].points[1] = {0.5, 0.72};
    tc.curves[0].points[2] = {1.0, 0.95};
    tc.curves[1].mode = SONY2FUJI_CURVE_CUSTOM;
    tc.curves[1].count = 3;
    tc.curves[1].points[0] = {0.0, 0.0};
    tc.curves[1].points[1] = {0.5, 0.35};
    tc.curves[1].points[2] = {1.0, 1.0};

    tc.parametric.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
    tc.parametric.struct_size = sizeof(tc.parametric);
    tc.parametric.lights = 25.0f;
    tc.parametric.split_shadow = 0.25f;
    tc.parametric.split_midtone = 0.50f;
    tc.parametric.split_highlight = 0.75f;

    // Probes-only call (flags == 0) with 4 anchors + 1 live probe
    sony2fuji_scopes_config_v1 cfg{};
    cfg.version = SONY2FUJI_SCOPES_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.flags = 0;
    cfg.tone_curve = &tc;
    cfg.tone_curve_sample_mode = SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT;
    cfg.anchor_count = 4;
    cfg.anchors[0] = {0.0f, 0.0f, 0u, 1u};
    cfg.anchors[1] = {1.0f, 0.0f, 0u, 1u};
    cfg.anchors[2] = {0.0f, 1.0f, 0u, 1u};
    cfg.anchors[3] = {1.0f, 1.0f, 0u, 1u};
    cfg.live_probe = {0.5f, 0.5f, 1u, 1u}; // 3x3 around (2,2), all 128

    sony2fuji_scopes_result_v1 res{};
    res.version = SONY2FUJI_SCOPES_RESULT_VERSION;
    res.struct_size = sizeof(res);

    require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
            "probes-only compute_scopes succeeds");
    require(res.sampled_pixels == 0u, "flags=0 reports sampled_pixels=0");

    for (size_t i = 0; i < 4; ++i) {
        require(res.anchors[i].valid == 1 && res.anchors[i].sample_count == 1u, "anchor valid 1x1");
    }
    require(res.live_probe.valid == 1 && res.live_probe.sample_count == 9u, "live probe 3x3 box");
    requireNear(res.live_probe.rgb[0], 128.0 / 255.0, 1e-5, "live probe R");
    requireNear(res.live_probe.waveform_x, 0.5, 1e-6, "live probe waveform_x");
    requireNear(res.live_probe.waveform_y, 128.0 / 255.0, 1e-5, "live probe waveform_y");
    requireNear(res.live_probe.tone_curve_y[0], 128.0 / 255.0, 1e-5, "OUTPUT mode y matches pixel");

    // Verify invert/eval consistency against sony2fuji_sample_tone_curve_v2!
    const double masterInX = static_cast<double>(res.live_probe.tone_curve_x[0]);
    double evalMasterOut = 0.0;
    require(sony2fuji_sample_tone_curve_v2(&tc.curves[0], &tc.parametric, &masterInX, &evalMasterOut, 1) ==
                SONY2FUJI_STATUS_OK,
            "sample_tone_curve_v2 succeeds");
    requireNear(evalMasterOut, res.live_probe.tone_curve_y[0], 1e-4,
                "ToneCurve OUTPUT mode inverse satisfies f(x) == y");

    const double redInX = static_cast<double>(res.live_probe.tone_curve_x[1]);
    double evalRedOut = 0.0;
    require(sony2fuji_sample_tone_curve_v2(&tc.curves[1], nullptr, &redInX, &evalRedOut, 1) ==
                SONY2FUJI_STATUS_OK,
            "sample_tone_curve_v2 red channel succeeds");
    requireNear(evalRedOut, res.live_probe.tone_curve_y[1], 1e-4,
                "ToneCurve OUTPUT mode red channel inverse satisfies f(x) == y");

    // Verify INPUT mode forward evaluation matches sony2fuji_sample_tone_curve_v2!
    cfg.tone_curve_sample_mode = SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT;
    require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
            "INPUT mode compute_scopes succeeds");
    const double liveVal = static_cast<double>(res.live_probe.luma);
    double expectedForward = 0.0;
    require(sony2fuji_sample_tone_curve_v2(&tc.curves[0], &tc.parametric, &liveVal, &expectedForward, 1) ==
                SONY2FUJI_STATUS_OK,
            "sample_tone_curve_v2 forward succeeds");
    requireNear(res.live_probe.tone_curve_x[0], liveVal, 1e-5, "INPUT mode x equals luma");
    requireNear(res.live_probe.tone_curve_y[0], expectedForward, 1e-5,
                "INPUT mode y equals sample_tone_curve_v2(x)");

    // Inactive anchor slot zeroes out its result cleanly.
    cfg.anchor_count = 2;
    cfg.anchors[1].active = 0;
    require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
            "inactive anchor slot succeeds");
    require(res.anchors[0].valid == 1 && res.anchors[1].valid == 0 &&
            res.anchors[2].valid == 0 && res.anchors[3].valid == 0,
            "inactive/unrequested anchor slots stay invalid");
}

void testConcurrencyAndLargeParallelBuffer() {
    // 512x256 (>65k pixels -> exercises parallelRowRanges multi-partition path).
    const uint32_t w = 512;
    const uint32_t h = 256;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
            rgb[idx + 0] = static_cast<uint8_t>((x * 255u) / (w - 1u));
            rgb[idx + 1] = static_cast<uint8_t>((y * 255u) / (h - 1u));
            rgb[idx + 2] = static_cast<uint8_t>(((x + y) * 255u) / (w + h - 2u));
        }
    }

    sony2fuji_buffer buf{};
    auto storage = makeBufferFromRgb8(rgb, w, h, SONY2FUJI_PIXEL_RGBA8, 0, buf);
    buf.data = storage.data();

    auto runOnce = [&](std::vector<float>& wf, std::vector<float>& pr,
                       std::vector<float>& vec,
                       std::vector<sony2fuji_scope_waveform_col_stats_v1>& stats) {
        auto cfg = makeDefaultConfig();
        cfg.flags |= SONY2FUJI_SCOPES_WAVEFORM_STATS;
        cfg.waveform_cols = 128;
        cfg.waveform_rows = 128;
        cfg.parade_cols = 128;
        cfg.parade_rows = 128;
        cfg.vectorscope_size = 128;
        cfg.anchor_count = 1;
        cfg.anchors[0] = {0.3f, 0.7f, 2u, 1u};
        cfg.live_probe = {0.6f, 0.4f, 0u, 1u};

        wf.assign(128u * 128u, 0.0f);
        pr.assign(128u * 128u, 0.0f);
        std::vector<float> pg(128u * 128u, 0.0f);
        std::vector<float> pb(128u * 128u, 0.0f);
        vec.assign(128u * 128u, 0.0f);
        stats.assign(128u, {});
        auto res = makeDefaultResult(wf, pr, pg, pb, vec, &stats);
        require(sony2fuji_compute_scopes(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
                "concurrent compute_scopes succeeds");
    };

    std::vector<float> wfRef, prRef, vecRef;
    std::vector<sony2fuji_scope_waveform_col_stats_v1> statsRef;
    runOnce(wfRef, prRef, vecRef, statsRef);

    constexpr int kThreads = 8;
    std::vector<std::thread> threads;
    std::vector<std::vector<float>> wfs(kThreads), prs(kThreads), vecs(kThreads);
    std::vector<std::vector<sony2fuji_scope_waveform_col_stats_v1>> statss(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            for (int iter = 0; iter < 4; ++iter) {
                runOnce(wfs[t], prs[t], vecs[t], statss[t]);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    for (int t = 0; t < kThreads; ++t) {
        require(wfs[t] == wfRef && prs[t] == prRef && vecs[t] == vecRef,
                "concurrent runs match reference deterministically");
    }
}

void testInvalidArgumentsAndErrorPaths() {
    std::vector<uint8_t> px(16u * 4u, 128u);
    sony2fuji_buffer buf{px.data(), px.size(), 4, 4, 16, SONY2FUJI_PIXEL_RGBA8};
    auto cfg = makeDefaultConfig();
    cfg.waveform_cols = 4;
    cfg.waveform_rows = 4;
    cfg.parade_cols = 4;
    cfg.parade_rows = 4;
    cfg.vectorscope_size = 4;
    std::vector<float> wf(16), pr(16), pg(16), pb(16), vec(16);
    auto res = makeDefaultResult(wf, pr, pg, pb, vec);

    require(sony2fuji_compute_scopes(nullptr, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null image");
    require(sony2fuji_compute_scopes(&buf, nullptr, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null cfg");
    require(sony2fuji_compute_scopes(&buf, &cfg, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null res");

    {
        auto bad = buf;
        bad.width = 0;
        require(sony2fuji_compute_scopes(&bad, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "zero width");
    }
    {
        auto bad = buf;
        bad.height = 0;
        require(sony2fuji_compute_scopes(&bad, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "zero height");
    }
    {
        auto bad = buf;
        bad.stride_bytes = 8;
        require(sony2fuji_compute_scopes(&bad, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "short stride");
    }
    {
        auto bad = buf;
        bad.size_bytes = buf.size_bytes - 1u;
        require(sony2fuji_compute_scopes(&bad, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "short size_bytes");
    }
    {
        auto bad = buf;
        bad.pixel_format = static_cast<sony2fuji_pixel_format>(99);
        require(sony2fuji_compute_scopes(&bad, &cfg, &res) == SONY2FUJI_STATUS_UNSUPPORTED, "unknown pixel format");
    }
    {
        auto badCfg = cfg;
        badCfg.version = 99;
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "bad cfg version");
    }
    {
        auto badCfg = cfg;
        badCfg.reserved0 = 1;
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "nonzero reserved0");
    }
    {
        auto badCfg = cfg;
        badCfg.flags = 1u << 10;
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "unknown flags");
    }
    {
        auto badCfg = cfg;
        badCfg.waveform_cols = 0;
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "zero waveform_cols");
    }
    {
        auto badCfg = cfg;
        badCfg.waveform_cols = 513;
        std::vector<float> bigWf(513u * 4u);
        auto bigRes = res;
        bigRes.luma_waveform = bigWf.data();
        bigRes.luma_waveform_capacity = static_cast<uint32_t>(bigWf.size());
        require(sony2fuji_compute_scopes(&buf, &badCfg, &bigRes) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "oversized dim");
    }
    {
        auto badCfg = cfg;
        badCfg.anchor_count = 5;
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "anchor_count > 4");
    }
    {
        auto badCfg = cfg;
        badCfg.live_probe = {-0.1f, 0.5f, 0u, 1u};
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "negative norm_x");
    }
    {
        auto badCfg = cfg;
        badCfg.live_probe = {std::numeric_limits<float>::quiet_NaN(), 0.5f, 0u, 1u};
        require(sony2fuji_compute_scopes(&buf, &badCfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "NaN norm_x");
    }
    {
        auto badRes = res;
        badRes.luma_waveform_capacity = 15;
        require(sony2fuji_compute_scopes(&buf, &cfg, &badRes) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "short wf capacity");
    }
    {
        auto badRes = res;
        badRes.parade_g = res.parade_r; // Overlapping output arrays
        require(sony2fuji_compute_scopes(&buf, &cfg, &badRes) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "overlapping outputs");
    }
    {
        sony2fuji_scope_probe_result_v1 probe{};
        require(sony2fuji_scopes_project_rgb(0.5f, 0.5f, 0.5f, 1.5f, nullptr,
                    SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "project_rgb norm_x > 1");
        require(sony2fuji_scopes_project_rgb(std::numeric_limits<float>::infinity(), 0.5f, 0.5f, 0.5f, nullptr,
                    SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "project_rgb inf");
        require(sony2fuji_scopes_project_rgb(0.5f, 0.5f, 0.5f, 0.5f, nullptr,
                    SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "project_rgb null out");
    }
}

void requirePremultipliedBgraParity(
    const std::vector<uint8_t>& rgba,
    const std::vector<uint8_t>& pbgra,
    const std::string& label
) {
    require(rgba.size() == pbgra.size() && (rgba.size() % 4u) == 0u, label + " buffer size match");
    for (size_t off = 0; off < rgba.size(); off += 4u) {
        const uint32_t r = rgba[off + 0];
        const uint32_t g = rgba[off + 1];
        const uint32_t b = rgba[off + 2];
        const uint32_t a = rgba[off + 3];
        const uint8_t expB = static_cast<uint8_t>((b * a + 127u) / 255u);
        const uint8_t expG = static_cast<uint8_t>((g * a + 127u) / 255u);
        const uint8_t expR = static_cast<uint8_t>((r * a + 127u) / 255u);
        require(pbgra[off + 0] == expB && pbgra[off + 1] == expG &&
                pbgra[off + 2] == expR && pbgra[off + 3] == static_cast<uint8_t>(a),
                label + " premultiplied BGRA byte parity at offset " + std::to_string(off));
    }
}

void testRenderTraceLumaWaveformAndParade() {
    // 1. Luma Waveform: vertical flip (density row 0 = bottom -> output row rows-1),
    // exact colour/alpha ramp, clamping, non-finite/non-positive zeroing, and PBGRA8 parity.
    const uint32_t wfCols = 4;
    const uint32_t wfRows = 3;
    std::vector<float> wf(wfCols * wfRows, 0.0f);
    wf[0u * wfCols + 0u] = 1.0f;                                  // bottom-left -> outRow 2, col 0
    wf[2u * wfCols + 3u] = 0.5f;                                  // top-right -> outRow 0, col 3
    wf[1u * wfCols + 1u] = 2.5f;                                  // clamped to 1.0 -> outRow 1, col 1
    wf[1u * wfCols + 2u] = -0.25f;                                // negative -> transparent
    wf[0u * wfCols + 1u] = std::numeric_limits<float>::quiet_NaN();
    wf[0u * wfCols + 2u] = std::numeric_limits<float>::infinity();

    std::vector<uint8_t> wfRgba(wfCols * wfRows * 4u, 0xCCu);
    std::vector<uint8_t> wfPbgra(wfCols * wfRows * 4u, 0xDDu);
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                wfCols, wfRows,
                wf.data(), nullptr, nullptr,
                wfRgba.data(), wfRgba.size()) == SONY2FUJI_STATUS_OK,
            "waveform RGBA8 render succeeds");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_PBGRA8,
                wfCols, wfRows,
                wf.data(), nullptr, nullptr,
                wfPbgra.data(), wfPbgra.size()) == SONY2FUJI_STATUS_OK,
            "waveform PBGRA8 render succeeds");

    auto checkPx = [&](const std::vector<uint8_t>& buf, uint32_t strideCols, uint32_t x, uint32_t y,
                       uint8_t er, uint8_t eg, uint8_t eb, uint8_t ea, const std::string& msg) {
        const size_t off = (static_cast<size_t>(y) * strideCols + x) * 4u;
        require(buf[off + 0] == er && buf[off + 1] == eg && buf[off + 2] == eb && buf[off + 3] == ea,
                msg + " got=(" + std::to_string(buf[off + 0]) + "," + std::to_string(buf[off + 1]) + "," +
                std::to_string(buf[off + 2]) + "," + std::to_string(buf[off + 3]) + ")");
    };

    // Peak (v=1.0) at outRow=2, col=0 and clamped (v=2.5) at outRow=1, col=1
    checkPx(wfRgba, wfCols, 0, 2, 225, 255, 215, 255, "waveform peak bottom-left flipped");
    checkPx(wfRgba, wfCols, 1, 1, 225, 255, 215, 255, "waveform >1.0 clamped to peak");

    // Mid density (v=0.5) at outRow=0, col=3
    const double lifted05 = std::pow(0.5, 0.45);
    checkPx(wfRgba, wfCols, 3, 0,
            static_cast<uint8_t>(std::llround(40.0 + 185.0 * lifted05)),
            static_cast<uint8_t>(std::llround(155.0 + 100.0 * lifted05)),
            static_cast<uint8_t>(std::llround(70.0 + 145.0 * lifted05)),
            static_cast<uint8_t>(std::llround(90.0 + 165.0 * lifted05)),
            "waveform 0.5 gamma lift");

    // Zero, negative, NaN, and +inf cells must be cleared to transparent (0,0,0,0)
    checkPx(wfRgba, wfCols, 0, 0, 0, 0, 0, 0, "waveform zero cell cleared");
    checkPx(wfRgba, wfCols, 2, 1, 0, 0, 0, 0, "waveform negative cell cleared");
    checkPx(wfRgba, wfCols, 1, 2, 0, 0, 0, 0, "waveform NaN cell cleared");
    checkPx(wfRgba, wfCols, 2, 2, 0, 0, 0, 0, "waveform inf cell cleared");
    requirePremultipliedBgraParity(wfRgba, wfPbgra, "waveform");

    // 2. RGB Parade: 3 side-by-side panels (width * 3), vertical flip, distinct R/G/B hues
    const uint32_t pdCols = 2;
    const uint32_t pdRows = 2;
    const uint32_t pdTotalCols = pdCols * 3u;
    std::vector<float> pr(pdCols * pdRows, 0.0f);
    std::vector<float> pg(pdCols * pdRows, 0.0f);
    std::vector<float> pb(pdCols * pdRows, 0.0f);
    pr[0u * pdCols + 0u] = 1.0f; // R panel, bottom-left -> outRow 1, x=0
    pg[1u * pdCols + 1u] = 0.5f; // G panel, top-right -> outRow 0, x=3
    pb[0u * pdCols + 1u] = 1.0f; // B panel, bottom-right -> outRow 1, x=5

    std::vector<uint8_t> pdRgba(pdTotalCols * pdRows * 4u, 0xAAu);
    std::vector<uint8_t> pdPbgra(pdTotalCols * pdRows * 4u, 0xBBu);
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                pdCols, pdRows,
                pr.data(), pg.data(), pb.data(),
                pdRgba.data(), pdRgba.size()) == SONY2FUJI_STATUS_OK,
            "parade RGBA8 render succeeds");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_PBGRA8,
                pdCols, pdRows,
                pr.data(), pg.data(), pb.data(),
                pdPbgra.data(), pdPbgra.size()) == SONY2FUJI_STATUS_OK,
            "parade PBGRA8 render succeeds");

    checkPx(pdRgba, pdTotalCols, 0, 1, 255, 198, 190, 255, "parade R panel peak");
    checkPx(pdRgba, pdTotalCols, 3, 0,
            static_cast<uint8_t>(std::llround(55.0 + 145.0 * lifted05)),
            static_cast<uint8_t>(std::llround(175.0 + 80.0 * lifted05)),
            static_cast<uint8_t>(std::llround(78.0 + 130.0 * lifted05)),
            static_cast<uint8_t>(std::llround(95.0 + 160.0 * lifted05)),
            "parade G panel 0.5");
    checkPx(pdRgba, pdTotalCols, 5, 1, 195, 230, 255, 255, "parade B panel peak");
    checkPx(pdRgba, pdTotalCols, 1, 0, 0, 0, 0, 0, "parade empty pixel cleared");
    checkPx(pdRgba, pdTotalCols, 2, 1, 0, 0, 0, 0, "parade empty G pixel cleared");
    checkPx(pdRgba, pdTotalCols, 4, 0, 0, 0, 0, 0, "parade empty B pixel cleared");
    requirePremultipliedBgraParity(pdRgba, pdPbgra, "parade");
}

void testRenderTraceVectorscopeRec709PrimariesAndNeutral() {
    // Obtain canonical Rec.709 targets via sony2fuji_compute_scopes
    std::vector<uint8_t> dummyPx(16u * 4u, 128u);
    sony2fuji_buffer dummyBuf{dummyPx.data(), dummyPx.size(), 4, 4, 16, SONY2FUJI_PIXEL_RGBA8};
    sony2fuji_scopes_config_v1 cfg{};
    cfg.version = SONY2FUJI_SCOPES_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    sony2fuji_scopes_result_v1 metaRes{};
    metaRes.version = SONY2FUJI_SCOPES_RESULT_VERSION;
    metaRes.struct_size = sizeof(metaRes);
    require(sony2fuji_compute_scopes(&dummyBuf, &cfg, &metaRes) == SONY2FUJI_STATUS_OK,
            "compute_scopes graticule metadata succeeds");

    // Odd size 129 puts exact neutral (cb=0, cr=0) at pixel center (64, 64).
    const uint32_t size = 129;
    std::vector<float> vec(size * size, 0.0f);
    vec[64u * size + 64u] = 1.0f;  // neutral center, peak density
    vec[64u * size + 63u] = 0.15f; // near-center low density (gain test)
    vec[64u * size + 65u] = 0.50f; // near-center mid density (gain test)

    std::array<std::pair<uint32_t, uint32_t>, 6> targetBins{};
    for (size_t i = 0; i < 6; ++i) {
        const uint32_t tx = std::min<uint32_t>(size - 1u,
            static_cast<uint32_t>(std::floor(metaRes.vectorscope_targets[i].x_100 * static_cast<float>(size))));
        const uint32_t ty = std::min<uint32_t>(size - 1u,
            static_cast<uint32_t>(std::floor(metaRes.vectorscope_targets[i].y_100 * static_cast<float>(size))));
        targetBins[i] = {tx, ty};
        vec[static_cast<size_t>(ty) * size + tx] = 1.0f;
    }

    std::vector<uint8_t> rgba(size * size * 4u, 0xEEu);
    std::vector<uint8_t> pbgra(size * size * 4u, 0xFFu);
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_VECTORSCOPE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                size, size,
                vec.data(), nullptr, nullptr,
                rgba.data(), rgba.size()) == SONY2FUJI_STATUS_OK,
            "vectorscope RGBA8 render succeeds");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_VECTORSCOPE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_PBGRA8,
                size, size,
                vec.data(), nullptr, nullptr,
                pbgra.data(), pbgra.size()) == SONY2FUJI_STATUS_OK,
            "vectorscope PBGRA8 render succeeds");

    auto at = [&](uint32_t x, uint32_t y) -> const uint8_t* {
        return rgba.data() + (static_cast<size_t>(y) * size + x) * 4u;
    };

    // Neutral center: exact neutral gray/white (R == G == B) and peak alpha 255.
    const uint8_t* center = at(64, 64);
    const uint8_t expectedNeutral = static_cast<uint8_t>(std::llround((0.72 * (1.0 - 0.70 * 0.35) + 0.70 * 0.35) * 255.0));
    require(center[0] == expectedNeutral && center[1] == expectedNeutral &&
            center[2] == expectedNeutral && center[3] == 255u,
            "vectorscope neutral center has exact neutral tint and alpha=255");

    // Monotonic density gain (v=0.15 < v=0.50 < v=1.0) increases alpha strictly.
    const uint8_t alphaLow = at(63, 64)[3];
    const uint8_t alphaMid = at(65, 64)[3];
    const uint8_t alphaPeak = at(64, 64)[3];
    require(alphaLow > 115u && alphaLow < alphaMid && alphaMid < alphaPeak && alphaPeak == 255u,
            "vectorscope density gain monotonically lifts alpha");

    // Verify all 6 Rec.709 primaries/secondaries carry their expected chromatic hue dominance.
    const uint8_t* redPx = at(targetBins[0].first, targetBins[0].second);
    const uint8_t* yelPx = at(targetBins[1].first, targetBins[1].second);
    const uint8_t* grnPx = at(targetBins[2].first, targetBins[2].second);
    const uint8_t* cynPx = at(targetBins[3].first, targetBins[3].second);
    const uint8_t* bluPx = at(targetBins[4].first, targetBins[4].second);
    const uint8_t* magPx = at(targetBins[5].first, targetBins[5].second);

    require(redPx[0] == 255u && redPx[0] > redPx[1] + 50u && redPx[0] > redPx[2] + 50u && redPx[3] == 255u,
            "vectorscope Red primary is strongly red");
    require(yelPx[0] > yelPx[2] + 50u && yelPx[1] > yelPx[2] + 50u && yelPx[3] == 255u,
            "vectorscope Yellow target has R,G >> B");
    require(grnPx[1] == 255u && grnPx[1] > grnPx[0] + 50u && grnPx[1] > grnPx[2] + 50u && grnPx[3] == 255u,
            "vectorscope Green primary is strongly green");
    require(cynPx[1] > cynPx[0] + 50u && cynPx[2] > cynPx[0] + 50u && cynPx[3] == 255u,
            "vectorscope Cyan target has G,B >> R");
    require(bluPx[2] == 255u && bluPx[2] > bluPx[0] + 40u && bluPx[2] > bluPx[1] + 40u && bluPx[3] == 255u,
            "vectorscope Blue primary is strongly blue");
    require(magPx[0] > magPx[1] + 50u && magPx[2] > magPx[1] + 50u && magPx[3] == 255u,
            "vectorscope Magenta target has R,B >> G");

    // Empty cell cleared cleanly from pre-filled 0xEE.
    const uint8_t* emptyPx = at(0, 0);
    require(emptyPx[0] == 0u && emptyPx[1] == 0u && emptyPx[2] == 0u && emptyPx[3] == 0u,
            "vectorscope unpopulated cell is transparent");

    requirePremultipliedBgraParity(rgba, pbgra, "vectorscope");
}

void testRenderTraceInvalidArguments() {
    std::vector<float> plane0(16, 0.5f);
    std::vector<float> plane1(16, 0.5f);
    std::vector<float> plane2(16, 0.5f);
    std::vector<uint8_t> out(4u * 3u * 4u * 4u, 0u);

    require(sony2fuji_scopes_render_trace(
                static_cast<sony2fuji_scope_trace_kind>(99),
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), nullptr, nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects invalid kind");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                static_cast<sony2fuji_scope_trace_pixel_format>(99),
                4, 4, plane0.data(), nullptr, nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects invalid pixel format");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                0, 4, plane0.data(), nullptr, nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects zero width");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 0, plane0.data(), nullptr, nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects zero height");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                513, 4, plane0.data(), nullptr, nullptr, out.data(), 513u * 4u * 4u) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects oversized width > 512");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_VECTORSCOPE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 3, plane0.data(), nullptr, nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects non-square vectorscope");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, nullptr, nullptr, nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects null plane0");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), plane1.data(), nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace waveform rejects unexpected plane1");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_VECTORSCOPE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), nullptr, plane2.data(), out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace vectorscope rejects unexpected plane2");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), nullptr, plane2.data(), out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace parade rejects null plane1");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), plane1.data(), nullptr, out.data(), out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace parade rejects null plane2");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), nullptr, nullptr, nullptr, out.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects null out_pixels");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), nullptr, nullptr, out.data(), 4u * 4u * 4u - 1u) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace waveform rejects undersized output buffer");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), plane1.data(), plane2.data(), out.data(), 4u * 3u * 4u * 4u - 1u) ==
                SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace parade rejects undersized output buffer");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                4, 4, plane0.data(), nullptr, nullptr,
                reinterpret_cast<uint8_t*>(plane0.data()), plane0.size() * sizeof(float)) ==
                SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects overlapping plane0/out");
    require(sony2fuji_scopes_render_trace(
                SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                2, 2, plane0.data(), plane1.data(), plane2.data(),
                reinterpret_cast<uint8_t*>(plane1.data()), 2u * 3u * 2u * 4u) ==
                SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_trace rejects overlapping parade plane1/out");
}

} // namespace

int main() {
    testGrayscaleRampAndColStats();
    testPrimariesColorCheckerAndRatio();
    testPixelFormatParityAndSmallImageUpsample();
    testAnchorsAndToneCurveLocus();
    testConcurrencyAndLargeParallelBuffer();
    testInvalidArgumentsAndErrorPaths();
    testRenderTraceLumaWaveformAndParade();
    testRenderTraceVectorscopeRec709PrimariesAndNeutral();
    testRenderTraceInvalidArguments();
    std::cout << "scopes_tests: PASS\n";
    return 0;
}
