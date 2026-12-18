// ROI halo query through the engine's exported provider table: the padding the host adds around a viewport render.
// The halo grows with every spatial radius parameter and is 0 when neither stage does any spatial work.

#include "analog_engine_entry.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "analog_synthetic_assets.h"

#include <atomic>
#include <cmath>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

rawlab_analog_v1 gProvider{};

constexpr int32_t kFullW = 6000;
constexpr int32_t kFullH = 4000;

int32_t queryHalo(const char* diffusion, const char* film, int32_t& out, int32_t fullW = kFullW,
                  int32_t fullH = kFullH, float focal = 50.0f) {
    rawlab_analog_halo_query_v1 q{};
    q.struct_size = sizeof(q);
    q.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
    q.diffusion_json = diffusion;
    q.film_json = film;
    q.full_width = fullW;
    q.full_height = fullH;
    q.exif_focal_35mm = focal;
    out = -1;
    return gProvider.query_roi_halo_px(gProvider.context, &q, &out);
}

int32_t halo(const std::string& diffusion, const std::string& film, int32_t fullW = kFullW, int32_t fullH = kFullH,
             float focal = 50.0f) {
    int32_t out = -1;
    const int32_t rc = queryHalo(diffusion.empty() ? nullptr : diffusion.c_str(),
                                 film.empty() ? nullptr : film.c_str(), out, fullW, fullH, focal);
    check(rc == RAWLAB_ANALOG_OK, "halo query succeeds for diffusion=" + diffusion + " film=" + film);
    return out;
}

std::string diffusionJson(const std::string& extra) {
    return R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide","intensity":1.0,"edge_mode":"vignette")" +
           extra + "}";
}

std::string filmJson(const std::string& extra) {
    return R"({"enabled":true,"stock":"Synthetic Neg 160","grain":{"enabled":true,"amount":1.0})" + extra + "}";
}

void checkNonDecreasing(const std::vector<int32_t>& values, const std::string& what) {
    for (size_t i = 1; i < values.size(); ++i) {
        check(values[i] >= values[i - 1], what + ": halo must not shrink as the radius grows (step " +
                                              std::to_string(i) + ": " + std::to_string(values[i - 1]) + " -> " +
                                              std::to_string(values[i]) + ")");
    }
    check(!values.empty() && values.back() > values.front(), what + ": halo grows over the swept range");
}

void zeroWhenNoSpatialWork() {
    int32_t out = -1;
    check(queryHalo(nullptr, nullptr, out) == RAWLAB_ANALOG_OK && out == 0, "both stages absent -> 0");
    check(halo(R"({"enabled":false})", R"({"enabled":false})") == 0, "both stages disabled -> 0");
    check(halo(R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide","intensity":0.0})", "") == 0,
          "zero-intensity diffusion -> 0");
    check(halo("", filmJson("")) == 0, "film without halation or acutance -> 0");
}

void positiveWhenSpatial() {
    const int32_t diff = halo(diffusionJson(""), "");
    const int32_t hal = halo("", filmJson(R"(,"halation":{"enabled":true,"amount":0.7})"));
    const int32_t acu = halo("", filmJson(R"(,"acutance":{"enabled":true,"amount":0.4,"radius":2.0})"));
    check(diff > 0, "diffusion halo > 0 (got " + std::to_string(diff) + ")");
    check(hal > 0, "halation halo > 0 (got " + std::to_string(hal) + ")");
    check(acu > 0, "acutance halo > 0 (got " + std::to_string(acu) + ")");

    // Synthetic Diffusion Wide's widest sigma is 18.0 (normalized to 512 px long edge at 50 mm).
    // The engine truncates its Gaussians at 3 sigma, so the halo must reach at least that far.
    const double widestSigmaPx = 18.0 * (kFullW / 512.0);
    const auto threeSigma = static_cast<int32_t>(std::ceil(3.0 * widestSigmaPx));
    check(diff >= threeSigma, "diffusion halo covers 3 sigma of the widest PSF scale (got " + std::to_string(diff) +
                                  ", want >= " + std::to_string(threeSigma) + ")");

    const int32_t both = halo(diffusionJson(""), filmJson(R"(,"halation":{"enabled":true,"amount":0.7})"));
    check(both == diff + hal, "diffusion + film halo is the sum of the two stages (got " + std::to_string(both) +
                                  ", want " + std::to_string(diff + hal) + ")");

    // A2 spatial EXT1 stocks (MTF + DIR + per-stock halation mm + 2048px canvas mip reach)
    const std::string a2Neg400Base = R"({"enabled":true,"stock":"Synthetic Neg 400","format":"35mm","grain":{"enabled":true,"amount":1.0}})";
    const std::string a2Neg400Hal = R"({"enabled":true,"stock":"Synthetic Neg 400","format":"35mm","halation":{"enabled":true,"amount":0.7}})";
    const std::string a2Neg800Hal = R"({"enabled":true,"stock":"Synthetic Neg 800","format":"35mm","halation":{"enabled":true,"amount":0.7}})";
    const int32_t a2BaseHalo = halo("", a2Neg400Base);
    const int32_t a2Hal400 = halo("", a2Neg400Hal);
    const int32_t a2Hal800 = halo("", a2Neg800Hal);
    check(a2BaseHalo > 0, "A2 stock with MTF+DIR reports positive ROI halo even with halation/acutance off (got " + std::to_string(a2BaseHalo) + ")");
    check(a2Hal400 > a2BaseHalo, "A2 halation adds spatial reach on top of MTF+DIR (" + std::to_string(a2Hal400) + " > " + std::to_string(a2BaseHalo) + ")");
    check(a2Hal800 > a2Hal400, "A2 unbacked 800 stock with wider hal_sigma_mm reports larger ROI halo than 400 (" + std::to_string(a2Hal800) + " > " + std::to_string(a2Hal400) + ")");
}

void monotonicInRadii() {
    std::vector<int32_t> v;
    for (float r : {1.0f, 4.0f, 8.0f, 16.0f, 24.0f, 32.0f}) {
        v.push_back(halo(diffusionJson(R"(,"highlight_recovery":{"enabled":true,"radius":)" + std::to_string(r) + "}"),
                         ""));
    }
    checkNonDecreasing(v, "highlight_recovery.radius");

    v.clear();
    for (float f : {12.0f, 24.0f, 35.0f, 50.0f, 85.0f, 135.0f, 300.0f}) {
        v.push_back(halo(diffusionJson(R"(,"focal_mm":)" + std::to_string(f)), ""));
    }
    checkNonDecreasing(v, "diffusion focal_mm");

    v.clear();
    for (float f : {12.0f, 35.0f, 85.0f, 200.0f}) {
        v.push_back(halo(R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide"})", "", kFullW, kFullH, f));
    }
    checkNonDecreasing(v, "EXIF focal length");

    v.clear();
    for (float s : {0.25f, 0.5f, 1.0f, 2.0f, 3.0f, 4.0f}) {
        v.push_back(halo("", filmJson(R"(,"halation":{"enabled":true,"radius_scale":)" + std::to_string(s) + "}")));
    }
    checkNonDecreasing(v, "halation.radius_scale");

    v.clear();
    for (float r : {0.4f, 1.0f, 2.0f, 3.5f, 6.0f}) {
        v.push_back(halo("", filmJson(R"(,"acutance":{"enabled":true,"amount":0.5,"ringing":0.0,"radius":)" +
                                      std::to_string(r) + "}")));
    }
    checkNonDecreasing(v, "acutance.radius");

    v.clear();
    for (float r : {0.4f, 1.0f, 2.0f, 3.5f, 6.0f}) {
        v.push_back(halo("", filmJson(R"(,"acutance":{"enabled":true,"amount":0.5,"ringing":0.5,"radius":)" +
                                      std::to_string(r) + "}")));
    }
    checkNonDecreasing(v, "acutance.radius with ringing");

    v.clear();
    for (int32_t longEdge : {512, 1024, 2048, 4096, 8192}) {
        v.push_back(halo(diffusionJson(""), filmJson(R"(,"halation":{"enabled":true})"), longEdge, longEdge * 2 / 3));
    }
    checkNonDecreasing(v, "frame size");
}

void rejectsBadInput() {
    int32_t out = 7;
    const std::string diff = diffusionJson("");
    check(gProvider.query_roi_halo_px(gProvider.context, nullptr, &out) == RAWLAB_ANALOG_INVALID_ARGUMENT,
          "NULL query is rejected");
    rawlab_analog_halo_query_v1 q{};
    q.struct_size = sizeof(q);
    q.diffusion_json = diff.c_str();
    q.full_width = kFullW;
    q.full_height = kFullH;
    check(gProvider.query_roi_halo_px(gProvider.context, &q, nullptr) == RAWLAB_ANALOG_INVALID_ARGUMENT,
          "NULL out pointer is rejected");
    auto bad = q;
    bad.struct_size = 4;
    check(gProvider.query_roi_halo_px(gProvider.context, &bad, &out) == RAWLAB_ANALOG_INVALID_ARGUMENT,
          "wrong struct_size is rejected");
    bad = q;
    bad.full_width = 0;
    check(gProvider.query_roi_halo_px(gProvider.context, &bad, &out) == RAWLAB_ANALOG_INVALID_ARGUMENT,
          "empty frame is rejected");
    check(queryHalo("{not json", nullptr, out) == RAWLAB_ANALOG_INVALID_ARGUMENT, "malformed diffusion JSON is rejected");
    check(queryHalo(R"({"enabled":true,"family":"No Such Filter","preset":"One"})", nullptr, out) ==
              RAWLAB_ANALOG_INVALID_ARGUMENT,
          "unknown diffusion preset is rejected");
}

void threadSafe() {
    const std::string diff = diffusionJson(R"(,"highlight_recovery":{"enabled":true,"radius":12})");
    const std::string film = filmJson(R"(,"halation":{"enabled":true},"acutance":{"enabled":true,"amount":0.3})");
    const int32_t expected = halo(diff, film);
    std::atomic<int> mismatches{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < 8; ++t) {
        pool.emplace_back([&]() {
            for (int i = 0; i < 200; ++i) {
                int32_t out = -1;
                if (queryHalo(diff.c_str(), film.c_str(), out) != RAWLAB_ANALOG_OK || out != expected) ++mismatches;
            }
        });
    }
    for (auto& th : pool) th.join();
    check(mismatches.load() == 0, "concurrent halo queries agree (" + std::to_string(mismatches.load()) + " mismatches)");
}

} // namespace

int main() {
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    if (rawlab_analog_get_provider_v1(&gProvider) != RAWLAB_ANALOG_OK) {
        std::cerr << "[FAIL] rawlab_analog_get_provider_v1\n";
        return 1;
    }
    if (!gProvider.query_roi_halo_px) {
        std::cerr << "[FAIL] provider has no query_roi_halo_px\n";
        return 1;
    }
    if ((gProvider.capabilities & (RAWLAB_ANALOG_CAP_METAL | RAWLAB_ANALOG_CAP_GLES | RAWLAB_ANALOG_CAP_D3D11)) != 0u) {
        check(gProvider.release_gpu_device != nullptr, "GPU-capable provider has release_gpu_device");
    }

    zeroWhenNoSpatialWork();
    positiveWhenSpatial();
    monotonicInRadii();
    rejectsBadInput();
    threadSafe();

    if (gFailures == 0) std::cout << "analog_engine_halo_tests: ALL PASSED\n";
    return gFailures == 0 ? 0 : 1;
}
