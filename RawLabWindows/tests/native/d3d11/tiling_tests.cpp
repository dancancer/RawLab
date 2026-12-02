#include "gpu/d3d11_photo.h"
#include "core/photo_atmosphere.h"
#include "core/photo_film_optics.h"
#include "core/photo_rendering.h"
#include "sony2fuji/dcp_look.h"
#include "d3d11_test_hooks.h"
#undef RGB
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

using namespace sony2fuji;
namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
RGB mix(RGB a, RGB b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}
RGB tone(RGB p) { return {neutralDisplay(p.r), neutralDisplay(p.g), neutralDisplay(p.b)}; }
RGB sample(const ImageData& input, int x, int y, int width, int height, bool final, bool display = false) {
    const float sx = width == 1 ? 0 : float(x) * (float(input.width - 1) / float(width - 1));
    const float sy = height == 1 ? 0 : float(y) * (float(input.height - 1) / float(height - 1));
    const int x0 = int(sx), y0 = int(sy), x1 = std::min(x0 + 1, input.width - 1), y1 = std::min(y0 + 1, input.height - 1);
    auto read = [&](int px, int py) { return final && !display ? tone(input.at(px, py)) : input.at(px, py); };
    auto result = mix(mix(read(x0, y0), read(x1, y0), sx - x0), mix(read(x0, y1), read(x1, y1), sx - x0), sy - y0);
    return final || display ? result : tone(result);
}
void check(const ImageData& input, int width, int height, bool final, bool preserve = false) {
    RenderParams params{};
    params.intent = final ? RenderIntent::Final : RenderIntent::Preview;
    params.preserveSourceResolution = preserve;
    D3D11PhotoRenderer renderer;
    ImageData output;
    d3d11_test::largestPhotoBuffer = 0;
    require(renderer.render(input, ColorSpace::sRGB, params, width, height, 0,
        output), "C6: tiled photo render failed");
    require(d3d11_test::largestPhotoBuffer > 0 && d3d11_test::largestPhotoBuffer <= 16 * 1024 * 1024,
        "C6: renderer allocated a full-frame buffer above the tile budget");
    float maximum = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const auto expected = sample(input, x, y, width, height, final || preserve);
        const auto actual = output.at(x, y);
        require(std::isfinite(actual.r) && std::isfinite(actual.g) && std::isfinite(actual.b), "nonfinite tiled pixel");
        maximum = std::max({maximum, std::abs(expected.r - actual.r), std::abs(expected.g - actual.g), std::abs(expected.b - actual.b)});
    }
    std::cout << "tiled " << width << 'x' << height << " final=" << final << " preserve=" << preserve
              << " maxDiff=" << maximum << " largestBuffer=" << d3d11_test::largestPhotoBuffer << '\n';
    require(maximum <= 2e-4f, "C6: tiled/CPU pixels differ at a band boundary or resize");
}
ImageData detail(const ImageData& input, float strength, bool sharpen) {
    ImageData output(input.width, input.height);
    for (int y = 0; y < input.height; ++y) for (int x = 0; x < input.width; ++x) {
        RGB sum{};
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
            const auto p = input.at(std::clamp(x + dx, 0, input.width - 1), std::clamp(y + dy, 0, input.height - 1));
            sum.r += p.r; sum.g += p.g; sum.b += p.b;
        }
        const auto p = input.at(x, y);
        const auto channel = [&](float value, float total) {
            return sharpen ? std::clamp(value + strength * (value - total / 9), 0.f, 1.f)
                : value + (total / 9 - value) * strength * .4f;
        };
        output.at(x, y) = {channel(p.r, sum.r), channel(p.g, sum.g), channel(p.b, sum.b)};
    }
    return output;
}
void nativeFilters(bool resize) {
    ImageData input(65, 49), expected(65, 49);
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        input.pixels[i] = {.03f + .3f * float(i % 13) / 12, .11f, .31f};
        expected.pixels[i] = tone(input.pixels[i]);
    }
    RenderParams params{};
    params.intent = RenderIntent::Preview;
    params.noiseReduction = .35f; params.sharpening = .6f;
    PhotoEffectsOptions effects;
    effects.vignetteAmount = -30; effects.grainAmount = 15;
    params.effects = effects;
    expected = detail(detail(expected, .35f, false), .6f, true);
    applyPhotoEffects(expected, effects);
    D3D11PhotoRenderer renderer;
    ImageData output;
    const int width = resize ? 33 : 65, height = resize ? 25 : 49;
    const int filterInitsBefore = d3d11_test::filterInitializations;
    require(renderer.render(input, ColorSpace::sRGB, params, width, height, 51, output),
        "C6: source-resolution shared filter chain failed");
    require(renderer.lastRenderResident(),
        "T1-B: native filter chain within budget must execute GPU-resident");
    require(d3d11_test::filterInitializations == filterInitsBefore,
        "T1-B: resident native filter chain must not create a secondary FilterDevice");
    require(renderer.sourceUploadCount() == 1 && renderer.readbackCount() == 1,
        "T1-B: resident native filter chain must perform 1 upload and 1 final readback");
    float maximum = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const auto a = output.at(x, y), b = sample(expected, x, y, width, height, false, true);
        require(std::isfinite(a.r) && std::isfinite(a.g) && std::isfinite(a.b), "nonfinite filtered pixel");
        maximum = std::max({maximum, std::abs(a.r-b.r), std::abs(a.g-b.g), std::abs(a.b-b.b)});
    }
    std::cout << "native shared filters maxDiff=" << maximum << '\n';
    require(maximum <= 2e-4f, "C6: shared noise/sharpen/effects chain differs from CPU");
    // Second slider render with same revision must reuse cached source (0 extra uploads, +1 readback).
    ImageData output2;
    require(renderer.render(input, ColorSpace::sRGB, params, width, height, 51, output2),
        "T1-B: second resident native filter render failed");
    require(renderer.sourceUploadCount() == 1 && renderer.readbackCount() == 2,
        "T1-B: repeated native filter render with same revision must reuse cached source");
    renderer.releaseSourceCache();
    ImageData output3;
    require(renderer.render(input, ColorSpace::sRGB, params, width, height, 51, output3),
        "T1-B: render after releaseSourceCache failed");
    require(renderer.sourceUploadCount() == 2,
        "T1-B: releaseSourceCache must invalidate cached source buffer");
}
void residentFilmOpticsAndAtmosphere() {
    ImageData input(96, 64), expected(96, 64);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 96; ++x) {
            float r = 0.04f + 0.55f * float(x) / 95.0f;
            float g = 0.05f + 0.45f * float(y) / 63.0f;
            float b = 0.08f + 0.35f * float((x + y) % 29) / 28.0f;
            if (x >= 18 && x < 30 && y >= 14 && y < 26) { r = 1.8f; g = 1.5f; b = 1.2f; }
            input.at(x, y) = {r, g, b};
            expected.at(x, y) = tone(input.at(x, y));
        }
    }
    RenderParams params{};
    params.intent = RenderIntent::Preview;
    params.processingVersion = ProcessingVersion::BasicV3;
    params.atmosphere.dehaze = 0.35f;
    params.atmosphere.clarity = 0.40f;
    params.filmOptics.halationAmount = 55.0f;
    params.filmOptics.halationThreshold = 60.0f;
    params.filmOptics.halationRadius = 38.0f;
    params.filmOptics.halationHue = -15.0f;
    params.filmOptics.bloomAmount = 45.0f;
    params.filmOptics.bloomThreshold = 58.0f;
    params.filmOptics.bloomRadius = 42.0f;

    DehazeAnalysis dehazeCache;
    params.dehazeCache = &dehazeCache;

    // CPU reference: neutral -> dehaze -> clarity -> filmOptics (halation + bloom).
    applyDehaze(expected, params.atmosphere.dehaze, nullptr, 96, 64, params.processingVersion);
    applyClarity(expected, params.atmosphere.clarity, 96, 64, params.processingVersion);
    applyFilmOptics(expected, params.filmOptics);

    D3D11PhotoRenderer renderer;
    ImageData output;
    const int filterInitsBefore = d3d11_test::filterInitializations;
    require(renderer.render(input, ColorSpace::sRGB, params, 96, 64, 77, output),
        "T1-B: resident FilmOptics (halation+bloom) + Dehaze + Clarity failed");
    require(renderer.lastRenderResident(),
        "T1-B: FilmOptics + Atmosphere chain must execute GPU-resident");
    require(d3d11_test::filterInitializations == filterInitsBefore,
        "T1-B: resident FilmOptics must not spin up secondary FilterDevice");
    require(renderer.sourceUploadCount() == 1 && renderer.readbackCount() == 1,
        "T1-B: resident FilmOptics + Atmosphere must do 1 source upload and 1 final readback");
    require(dehazeCache.builds == 1,
        "T1-B: resident Dehaze must populate Pipeline dehazeCache via withMappedRead");

    float maximum = 0.0f;
    for (size_t i = 0; i < expected.pixels.size(); ++i) {
        const auto& a = output.pixels[i];
        const auto& b = expected.pixels[i];
        require(std::isfinite(a.r) && std::isfinite(a.g) && std::isfinite(a.b), "nonfinite film optics pixel");
        maximum = std::max({maximum, std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
    }
    std::cout << "resident FilmOptics(hal+bloom)+Dehaze+Clarity maxDiff=" << maximum << '\n';
    require(maximum <= 2e-3f, "T1-B: resident FilmOptics + Atmosphere differs from CPU");

    // Second render tweaking dehaze only must reuse source cache AND dehazeCache.
    params.atmosphere.dehaze = 0.55f;
    ImageData output2;
    require(renderer.render(input, ColorSpace::sRGB, params, 96, 64, 77, output2),
        "T1-B: second resident FilmOptics + Atmosphere render failed");
    require(renderer.sourceUploadCount() == 1 && renderer.readbackCount() == 2 && dehazeCache.builds == 1,
        "T1-B: repeated FilmOptics + Atmosphere render must reuse cached source and dehaze analysis");

    // Releasing workspace + source cache must cleanly allow fresh re-allocation on next render.
    renderer.releaseWorkspace();
    renderer.releaseSourceCache();
    ImageData output3;
    require(renderer.render(input, ColorSpace::sRGB, params, 96, 64, 77, output3),
        "T1-B: render after releaseWorkspace + releaseSourceCache failed");
    require(renderer.sourceUploadCount() == 2,
        "T1-B: render after cache release must re-upload source cleanly");
}
void dcpAfterWorkspaceRelease() {
    // Build a minimal valid RLOOKDCP v2 look (identity matrices, non-zero tone curve) so
    // an unbound/zeroed dcpData SRV after releaseWorkspace() immediately collapses output to black.
    std::vector<unsigned char> blob;
    blob.reserve(56 + 19 * 8 + 4097 * 8);
    const char magic[8] = {'R','L','O','O','K','D','C','P'};
    blob.insert(blob.end(), magic, magic + 8);
    auto appendU32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) blob.push_back(static_cast<unsigned char>((v >> (i * 8)) & 0xFFu));
    };
    auto appendF64 = [&](double v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        for (int i = 0; i < 8; ++i) blob.push_back(static_cast<unsigned char>((bits >> (i * 8)) & 0xFFu));
    };
    appendU32(2u);    // version = 2
    appendU32(0u);    // flags = 0
    for (int i = 0; i < 4; ++i) appendU32(0u); // optional look table (empty)
    appendU32(4097u); // toneCount
    appendU32(0u);    // metadataSize
    for (int i = 0; i < 4; ++i) appendU32(0u); // optional calibration table (empty)
    const double identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (double v : identity) appendF64(v); // input matrix
    for (double v : identity) appendF64(v); // output matrix
    appendF64(1.0);                         // exposure
    for (int i = 0; i < 4097; ++i) {
        appendF64(std::pow(static_cast<double>(i) / 4096.0, 0.75));
    }

    const auto tmpPath = std::filesystem::temp_directory_path() / "rawlab_d3d11_release_ws_test.rlook";
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() { std::error_code ec; std::filesystem::remove(p, ec); }
    } cleanup{tmpPath};
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        require(out.good(), "B2-followup: failed to create temporary .rlook fixture");
        out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
        require(out.good(), "B2-followup: failed to write temporary .rlook fixture");
    }

    const auto dcp = DcpLook::loadCached(tmpPath.u8string());
    require(dcp != nullptr, "B2-followup: DcpLook::loadCached failed on synthetic v2 .rlook");

    ImageData input(64, 48);
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 64; ++x) {
            input.at(x, y) = {
                0.08f + 0.50f * float(x) / 63.0f,
                0.10f + 0.45f * float(y) / 47.0f,
                0.12f + 0.35f * float((x + y) % 31) / 30.0f
            };
        }
    }

    RenderParams params{};
    params.intent = RenderIntent::Preview;
    params.dcp = dcp;
    params.lutStrength = 1.0f;

    D3D11PhotoRenderer renderer;
    ImageData firstOut, secondOut;
    require(renderer.render(input, ColorSpace::sRGB, params, 64, 48, 91, firstOut),
        "B2-followup: initial DCP render failed");
    float cpuDiff = 0.0f;
    float maxLuma = 0.0f;
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        const RGB exp = dcp->apply(input.pixels[i]);
        const RGB& act = firstOut.pixels[i];
        maxLuma = std::max(maxLuma, act.g);
        cpuDiff = std::max({cpuDiff, std::abs(act.r - exp.r), std::abs(act.g - exp.g), std::abs(act.b - exp.b)});
    }
    require(maxLuma > 0.3f && cpuDiff <= 2e-3f,
        "B2-followup: initial DCP render differs from CPU DcpLook::apply");

    // Simulate post-export / input-switch workspace release, then re-render with the SAME DcpLook instance.
    renderer.releaseWorkspace();
    require(renderer.render(input, ColorSpace::sRGB, params, 64, 48, 91, secondOut),
        "B2-followup: DCP render after releaseWorkspace failed");

    float postReleaseDiff = 0.0f;
    for (size_t i = 0; i < firstOut.pixels.size(); ++i) {
        const RGB& a = firstOut.pixels[i];
        const RGB& b = secondOut.pixels[i];
        require(std::isfinite(b.r) && std::isfinite(b.g) && std::isfinite(b.b),
            "B2-followup: non-finite DCP pixel after releaseWorkspace");
        postReleaseDiff = std::max({postReleaseDiff, std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
    }
    std::cout << "dcp after releaseWorkspace cpuDiff=" << cpuDiff << " postReleaseDiff=" << postReleaseDiff << '\n';
    require(postReleaseDiff <= 1e-4f,
        "B2-followup: cachedDcp stayed stale after releaseWorkspace (unbound dcpData SRV)");
}
void cacheTransitions() {
    ImageData input(65, 49), output;
    for (int y = 0; y < 49; ++y) for (int x = 0; x < 65; ++x)
        input.at(x, y) = {.01f + .3f * float(y) / 48, .1f + .2f * float(x) / 64, .3f};
    RenderParams params{};
    params.intent = RenderIntent::Preview;
    D3D11PhotoRenderer renderer;
    auto run = [&](int width, int height, uint64_t revision) {
        require(renderer.render(input, ColorSpace::sRGB, params, width, height, revision, output),
            "C6: revision-cache transition failed");
    };
    auto verify = [&](float gain) {
        require(output.width == input.width && output.height == input.height && output.pixels.size() == input.pixels.size(),
            "C6: cache transition published incorrect dimensions");
        for (size_t i = 0; i < input.pixels.size(); ++i) {
            const auto p = input.pixels[i], a = output.pixels[i];
            const auto b = tone({p.r * gain, p.g * gain, p.b * gain});
            require(std::max({std::abs(a.r-b.r), std::abs(a.g-b.g), std::abs(a.b-b.b)}) < 2e-4f,
                "C6: revision cache retained a tiled prefix or a stale source");
        }
    };
    run(65, 49, 41); verify(1);
    params.exposureEV = 1;
    run(65, 49, 41); verify(2);
    params.exposureEV = 0;
    run(1024, 1367, 41); // 超过分带阈值，最后两行只上传原图末尾的少数行。
    run(65, 49, 41); verify(1);
    for (auto& p : input.pixels) p = {.13f, .27f, .41f};
    run(65, 49, 42); verify(1);
}
}
int main() {
    try {
        ImageData input(4096, 385);
        for (int y = 0; y < input.height; ++y) for (int x = 0; x < input.width; ++x)
            input.at(x, y) = {.001f + .7f * float((x * 17 + y * 13) % 257) / 256,
                .1f + .2f * float(y) / 384, .01f + .4f * float(x) / 4095};
        check(input, 4096, 385, true);
        check(input, 193, 137, false);
        check(input, 193, 137, true);
        check(input, 193, 137, false, true);
        check(input, 1, 19, false);
        check(input, 113, 1, true);
        nativeFilters(false);
        nativeFilters(true);
        residentFilmOpticsAndAtmosphere();
        dcpAfterWorkspaceRelease();
        cacheTransitions();
        std::cout << "PASS: D3D11 bounded tiling (WARP software adapter)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
