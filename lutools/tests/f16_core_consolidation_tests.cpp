#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/edit_recipe_transfer.h"

#include "domain/recipe/adjustment_transfer.h"
#include "domain/store/ai_model_package.h"
#include "domain/store/batch_journal.h"
#include "domain/store/diagnostics.h"
#include "base/sha256.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

struct TempDirGuard {
    fs::path path;
    explicit TempDirGuard(const std::string& name) {
        const char* overrideRoot = std::getenv("RAWLAB_TEST_SCRATCH_DIR");
        fs::path base = (overrideRoot && overrideRoot[0] != '\0')
            ? fs::path(overrideRoot)
            : fs::temp_directory_path();
        path = base / (name + "-" + sony2fuji::platform::generateUuidV4Lowercase());
        fs::create_directories(path);
    }
    ~TempDirGuard() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string blobToString(const sony2fuji_blob& b) {
    if (!b.data || b.size_bytes == 0) return {};
    return std::string(static_cast<const char*>(b.data), b.size_bytes);
}

fs::path repoRoot() {
    return fs::path(__FILE__).parent_path().parent_path().parent_path();
}

std::string readTextFile(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    assert(ifs.is_open());
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

bool approxEqualJson(const Json& a, const Json& b, double tol = 1e-4) {
    if (a.is_number() && b.is_number()) {
        return std::abs(a.get<double>() - b.get<double>()) <= tol;
    }
    if (a.type() != b.type()) return false;
    if (a.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (!approxEqualJson(a[i], b[i], tol)) return false;
        }
        return true;
    }
    if (a.is_object()) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items()) {
            if (!b.contains(k) || !approxEqualJson(v, b.at(k), tol)) return false;
        }
        return true;
    }
    return a == b;
}

void testAdjustmentTransferAndFixtures() {
    using namespace sony2fuji::transfer;

    assert(allTransferFieldIds().size() == 117);

    {
        Json v1 = {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {{"identifier", "src-1"}, {"is_raw", true}, {"processing_version", 3}}},
            {"values", {{"light.exposure", 0.35}, {"color.white_balance.temperature_kelvin", 5250.5}}}
        };
        auto parsed = TransferPayload::parseAndValidate(v1);
        assert(parsed.values.at("light.exposure").get<double>() == 0.35);
        assert(parsed.values.at("color.white_balance.temperature_kelvin").get<double>() == 5250.5);

        Json badInt = v1;
        badInt["values"]["color.white_balance.mode"] = 1.5;
        bool threw = false;
        try {
            (void)TransferPayload::parseAndValidate(badInt);
        } catch (const TransferError& e) {
            threw = (e.reason == TransferErrorReason::InvalidPayload);
        }
        assert(threw);

        Json badHdrVer = {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {{"identifier", "hdr-1"}, {"is_raw", false}, {"processing_version", 3}, {"hdr_processing_version", 10}}},
            {"values", {{"hdr.peak_limit_ev", 2.5}}}
        };
        threw = false;
        try {
            (void)TransferPayload::parseAndValidate(badHdrVer);
        } catch (const TransferError& e) {
            threw = (e.reason == TransferErrorReason::UnsupportedVersion);
        }
        assert(threw);
    }

    {
        Json req = {
            {"identifier", "img-1"},
            {"is_raw", true},
            {"processing_version", 3},
            {"scope", "modified"},
            {"values", {
                {"light.exposure", 0.5},
                {"detail.denoise.post_rgb", 0.25},
                {"detail.denoise.raw_level", 2}
            }}
        };
        sony2fuji_blob payloadBlob{};
        sony2fuji_blob errBlob{};
        auto st = sony2fuji_transfer_capture_json(req.dump().c_str(), &payloadBlob, &errBlob);
        if (st != SONY2FUJI_STATUS_OK) {
            std::cerr << "capture failed st=" << st << " err=" << blobToString(errBlob) << "\n";
        }
        assert(st == SONY2FUJI_STATUS_OK);
        assert(errBlob.size_bytes == 0);

        Json payload = Json::parse(blobToString(payloadBlob));
        assert(payload.at("values").contains("light.exposure"));
        assert(payload.at("values").contains("detail.denoise.post_rgb"));

        Json targetRaster = {
            {"kind", "sdr_raster"},
            {"processing_version", 3}
        };
        sony2fuji_blob prepBlob{};
        st = sony2fuji_transfer_prepare_json(
            blobToString(payloadBlob).c_str(),
            targetRaster.dump().c_str(),
            &prepBlob, &errBlob);
        if (st != SONY2FUJI_STATUS_OK) {
            std::cerr << "prepare failed st=" << st << " err=" << blobToString(errBlob) << "\n";
        }
        assert(st == SONY2FUJI_STATUS_OK);
        Json prep = Json::parse(blobToString(prepBlob));
        assert(prep.at("status") == "applied");
        assert(approxEqualJson(prep.at("values").at("light.exposure"), Json(0.5)));
        assert(approxEqualJson(prep.at("values").at("detail.denoise.post_rgb"), Json(0.0)));
        bool sawRawNotice = false;
        bool sawPostRgbNotice = false;
        for (const auto& n : prep.at("notices")) {
            if (n == "ignored_raw_denoise") sawRawNotice = true;
            if (n == "ignored_post_rgb_denoise") sawPostRgbNotice = true;
        }
        assert(sawRawNotice);
        assert(sawPostRgbNotice);

        {
            const Json recipeRef = {{"kind", "recipe"}, {"id", "hamada_daylight_v2"}};
            Json baseValues = {
                {"looks.reference", recipeRef},
                {"looks.strength", 1.0},
                {"light.exposure", 0.0},
                {"light.contrast", 1.0},
                {"light.highlights", 0.0},
                {"light.shadows", 0.0},
                {"color.saturation", 1.0},
                {"color.white_balance.mode", "camera"},
                {"color.white_balance.temperature_kelvin", nullptr},
                {"color.white_balance.tint", 0.0},
            };
            for (const char* axis : {"hue", "saturation", "lightness"}) {
                for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
                    baseValues[std::string("color.hsl.") + axis + "." + ch] = 0.0;
                }
            }
            const Json fullNeutralPayload = {
                {"payload_version", 1},
                {"scope_version", 1},
                {"source", {
                    {"identifier", "raw-recipe.arw"},
                    {"is_raw", true},
                    {"processing_version", 3},
                    {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", 1.0}, {"settings_version", 3}}},
                }},
                {"values", baseValues},
            };
            Json rasterTargetValues = baseValues;
            rasterTargetValues["color.white_balance.mode"] = "none";
            rasterTargetValues["color.white_balance.tint"] = 5.0;
            const Json rasterTargetWithTint = {
                {"kind", "sdr_raster"},
                {"processing_version", 3},
                {"available_looks", Json::array({"recipe:hamada_daylight_v2"})},
                {"seed_payload", {
                    {"payload_version", 1},
                    {"scope_version", 1},
                    {"source", {
                        {"identifier", "target.jpg"},
                        {"is_raw", false},
                        {"processing_version", 3},
                        {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", 1.0}, {"settings_version", 3}}},
                    }},
                    {"values", rasterTargetValues},
                }},
                {"values", rasterTargetValues},
            };
            sony2fuji_blob recipePrepBlob{};
            sony2fuji_blob recipeErrBlob{};
            st = sony2fuji_transfer_prepare_json(
                fullNeutralPayload.dump().c_str(),
                rasterTargetWithTint.dump().c_str(),
                &recipePrepBlob, &recipeErrBlob);
            if (st != SONY2FUJI_STATUS_OK) {
                std::cerr << "full neutral recipe prepare failed st=" << st
                          << " err=" << blobToString(recipeErrBlob) << "\n";
            }
            assert(st == SONY2FUJI_STATUS_OK);
            const Json recipePrep = Json::parse(blobToString(recipePrepBlob));
            assert(recipePrep.at("status") == "applied");
            assert(recipePrep.at("state").at("color.white_balance.mode") == "none");
            assert(recipePrep.at("state").at("color.white_balance.temperature_kelvin").is_null());
            assert(approxEqualJson(recipePrep.at("state").at("color.white_balance.tint"), Json(0.0)));

            Json rasterTargetCleared = rasterTargetWithTint;
            rasterTargetCleared["values"]["color.white_balance.tint"] = 0.0;
            rasterTargetCleared["seed_payload"]["values"]["color.white_balance.tint"] = 0.0;
            sony2fuji_blob repeatBlob{};
            st = sony2fuji_transfer_prepare_json(
                fullNeutralPayload.dump().c_str(),
                rasterTargetCleared.dump().c_str(),
                &repeatBlob, &recipeErrBlob);
            assert(st == SONY2FUJI_STATUS_OK);
            assert(Json::parse(blobToString(repeatBlob)).at("status") == "unchanged");
            sony2fuji_release_blob(&recipePrepBlob);
            sony2fuji_release_blob(&repeatBlob);
            sony2fuji_release_blob(&recipeErrBlob);
        }

        {
            const Json targetRaw = {{"kind", "sdr_raw"}, {"processing_version", 3}, {"lens_valid", true}};
            const Json disabledManual = {
                {"payload_version", 1},
                {"scope_version", 1},
                {"source", {{"identifier", "lens.arw"}, {"is_raw", true}, {"processing_version", 3}}},
                {"values", {{"geometry.lens.profile_id", "__rawlab_manual_selection_required__"}}},
            };
            sony2fuji_blob lensOut{}, lensErr{};
            st = sony2fuji_transfer_prepare_json(
                disabledManual.dump().c_str(), targetRaw.dump().c_str(), &lensOut, &lensErr);
            assert(st == SONY2FUJI_STATUS_OK);
            const Json lensPrep = Json::parse(blobToString(lensOut));
            assert(lensPrep.at("status") == "applied");
            assert(lensPrep.at("state").at("geometry.lens.profile_id") == "__rawlab_manual_selection_required__");

            Json enabledManual = disabledManual;
            enabledManual["values"]["geometry.lens.distortion"] = true;
            st = sony2fuji_transfer_prepare_json(
                enabledManual.dump().c_str(), targetRaw.dump().c_str(), &lensOut, &lensErr);
            assert(st == SONY2FUJI_STATUS_INVALID_ARGUMENT);
            assert(Json::parse(blobToString(lensErr)).at("reason") == "unrepresentable");
            sony2fuji_release_blob(&lensOut);
            sony2fuji_release_blob(&lensErr);
        }

        {
            const Json globalPayload = {
                {"payload_version", 1},
                {"scope_version", 1},
                {"source", {{"identifier", "g.arw"}, {"is_raw", true}, {"processing_version", 3}}},
                {"values", {{"color.grading.global", {{"hue", 180.0}, {"saturation", 20.0}, {"luminance", 10.0}}}}},
            };
            const Json zeroV4Target = {
                {"kind", "sdr_raw"},
                {"processing_version", 3},
                {"as_shot_wb", Json::array({5200.0, 8.0})},
                {"available_looks", Json::array({"recipe:hamada_daylight_v2"})},
                {"seed_payload", {
                    {"payload_version", 1},
                    {"scope_version", 1},
                    {"source", {
                        {"identifier", "target.arw"},
                        {"is_raw", true},
                        {"processing_version", 3},
                        {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", 0.0}, {"settings_version", 4}}},
                    }},
                    {"values", {{"looks.strength", 0.0}}},
                }},
            };
            sony2fuji_blob gOut{}, gErr{};
            st = sony2fuji_transfer_prepare_json(
                globalPayload.dump().c_str(), zeroV4Target.dump().c_str(), &gOut, &gErr);
            assert(st == SONY2FUJI_STATUS_INVALID_ARGUMENT);
            const Json errDoc = Json::parse(blobToString(gErr));
            assert(errDoc.at("reason") == "unrepresentable");
            assert(errDoc.at("message") == "color.grading.global");
            sony2fuji_release_blob(&gOut);
            sony2fuji_release_blob(&gErr);
        }

        sony2fuji_blob sumBlob{};
        st = sony2fuji_transfer_summarize_json(blobToString(payloadBlob).c_str(), &sumBlob, &errBlob);
        assert(st == SONY2FUJI_STATUS_OK);
        Json sum = Json::parse(blobToString(sumBlob));
        assert(sum.at("count").get<int>() >= 3);

        sony2fuji_blob scaledBlob{};
        st = sony2fuji_transfer_refinement_scale_json("light.contrast", "1.4", 0.5, &scaledBlob, &errBlob);
        assert(st == SONY2FUJI_STATUS_OK);
        assert(approxEqualJson(Json::parse(blobToString(scaledBlob)), Json(1.2)));

        sony2fuji_release_blob(&payloadBlob);
        sony2fuji_release_blob(&prepBlob);
        sony2fuji_release_blob(&sumBlob);
        sony2fuji_release_blob(&scaledBlob);
        sony2fuji_release_blob(&errBlob);
    }

    {
        Json hdrPayload = {
            {"payload_version", 2},
            {"scope_version", 2},
            {"source", {{"identifier", "hdr-src"}, {"is_raw", false}, {"processing_version", 3}, {"hdr_processing_version", 10}}},
            {"values", {
                {"hdr.peak_limit_ev", 2.25},
                {"hdr.sdr_exposure_ev", 0.5},
                {"hdr.relative_temperature", 6800.0},
                {"hdr.camera_development", {
                    {"version", 1},
                    {"white_balance_mode", "as_shot"},
                    {"temperature", 0.0},
                    {"tint", 0.0},
                    {"exposure_reference", "metadata"},
                    {"fbdd_level", 1}
                }}
            }}
        };
        sony2fuji_blob legacyBlob{};
        sony2fuji_blob errBlob{};
        auto st = sony2fuji_transfer_hdr_legacy_payload_json(hdrPayload.dump().c_str(), &legacyBlob, &errBlob);
        assert(st == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        assert(Json::parse(blobToString(errBlob)).at("reason") == "incompatible");

        Json hdrConvertible = {
            {"payload_version", 2},
            {"scope_version", 2},
            {"source", {{"identifier", "hdr-src"}, {"is_raw", false}, {"processing_version", 3}, {"hdr_processing_version", 10}}},
            {"values", {
                {"light.exposure", 0.5},
                {"light.contrast", 1.25}
            }}
        };
        st = sony2fuji_transfer_hdr_legacy_payload_json(hdrConvertible.dump().c_str(), &legacyBlob, &errBlob);
        if (st != SONY2FUJI_STATUS_OK) {
            std::cerr << "hdr_legacy failed st=" << st << " err=" << blobToString(errBlob) << "\n";
        }
        assert(st == SONY2FUJI_STATUS_OK);
        Json legacy = Json::parse(blobToString(legacyBlob));
        assert(legacy.at("payload_version") == 1);
        assert(approxEqualJson(legacy.at("values").at("light.exposure"), Json(0.5)));

        Json targetHdr = {{"kind", "hdr"}, {"processing_version", 3}, {"hdr_processing_version", 10}};
        sony2fuji_blob hdrPrepBlob{};
        st = sony2fuji_transfer_hdr_prepare_json(hdrPayload.dump().c_str(), targetHdr.dump().c_str(), 1, &hdrPrepBlob, &errBlob);
        assert(st == SONY2FUJI_STATUS_OK);
        Json hdrPrep = Json::parse(blobToString(hdrPrepBlob));
        assert(approxEqualJson(hdrPrep.at("values").at("hdr.peak_limit_ev"), Json(2.25)));

        sony2fuji_release_blob(&legacyBlob);
        sony2fuji_release_blob(&hdrPrepBlob);
        sony2fuji_release_blob(&errBlob);
    }

    {
        assert(formatHalfUp(0.0, 0, 2, true) == "0");
        assert(formatHalfUp(0.005, 0, 2, false) == "0.01");
        assert(formatHalfUp(-0.005, 0, 2, false) == "-0.01");
        assert(formatHalfUp(0.5, 0, 2, true) == "+0.5");
        assert(formatHalfUp(-1.25, 0, 2, true) == "-1.25");

        fs::path decPath = repoRoot() / "Shared/fixtures/adjustment-transfer-decimals-v1.json";
        assert(fs::exists(decPath));
        Json decDoc = Json::parse(readTextFile(decPath));
        assert(decDoc.contains("scenarios") && decDoc.at("scenarios").is_array());
        int decChecked = 0;
        for (const auto& sc : decDoc.at("scenarios")) {
            const auto& exp = sc.at("expect");
            Json res = prepareTransferJson(sc.at("payload"), sc.at("target"));
            if (exp.contains("status")) assert(res.at("status") == exp.at("status"));
            if (exp.contains("values")) {
                for (const auto& [k, ev] : exp.at("values").items()) {
                    assert(res.at("values").contains(k));
                    assert(approxEqualJson(res.at("values").at(k), ev, 1e-4));
                }
            }
            ++decChecked;
        }
        assert(decDoc.contains("rejected_payloads") && decDoc.at("rejected_payloads").is_array());
        int rejChecked = 0;
        for (const auto& rp : decDoc.at("rejected_payloads")) {
            bool threw = false;
            std::string gotReason;
            try {
                (void)TransferPayload::parseAndValidate(rp.at("payload"));
            } catch (const TransferError& e) {
                gotReason = e.reasonId();
                threw = (gotReason == rp.at("reason").get<std::string>());
            }
            if (!threw) {
                std::cerr << "Rejected payload " << rp.value("id", "") << " exp=" << rp.at("reason")
                          << " got=" << (gotReason.empty() ? "<accepted>" : gotReason) << "\n";
            }
            assert(threw);
            ++rejChecked;
        }
        assert(decChecked > 0 && rejChecked > 0);
        std::cout << "  [OK] decimal fixture scenarios=" << decChecked << " rejected=" << rejChecked << "\n";
    }

    {
        fs::path scenPath = repoRoot() / "Shared/fixtures/adjustment-transfer-scenarios-v1.json";
        assert(fs::exists(scenPath));
        Json scenDoc = Json::parse(readTextFile(scenPath));
        assert(scenDoc.contains("scenarios") && scenDoc.at("scenarios").is_array());
        int checked = 0;
        for (const auto& sc : scenDoc.at("scenarios")) {
            const std::string sid = sc.value("id", "");
            const auto& baseExp = sc.at("expect");
            auto runOne = [&](const Json& tgt, const Json& expObj, const Json* expectedNoticesOpt) {
                try {
                    Json res = prepareTransferJson(sc.at("payload"), tgt);
                    if (expObj.contains("reason")) {
                        std::cerr << "Scenario " << sid << " expected error " << expObj.at("reason") << " but succeeded\n";
                        assert(false);
                    }
                    if (expObj.contains("status")) {
                        if (res.at("status") != expObj.at("status")) {
                            std::cerr << "Scenario " << sid << " status got=" << res.at("status") << " exp=" << expObj.at("status") << "\n";
                            assert(false);
                        }
                    }
                    if (expectedNoticesOpt && expectedNoticesOpt->is_array()) {
                        if (res.at("notices") != *expectedNoticesOpt) {
                            std::cerr << "Scenario " << sid << " notices got=" << res.at("notices") << " exp=" << *expectedNoticesOpt << "\n";
                            assert(false);
                        }
                    }
                    if (expObj.contains("values") && expObj.at("values").is_object()) {
                        for (const auto& [k, ev] : expObj.at("values").items()) {
                            if (!res.at("state").contains(k) || !approxEqualJson(res.at("state").at(k), ev, 1e-3)) {
                                std::cerr << "Scenario " << sid << " field " << k << " got=" << res.at("state").value(k, Json()) << " exp=" << ev << "\n";
                                assert(false);
                            }
                        }
                    }
                    if (expObj.contains("effective") && expObj.at("effective").is_object()) {
                        for (const auto& [k, ev] : expObj.at("effective").items()) {
                            if (!res.at("effective").contains(k) || !approxEqualJson(res.at("effective").at(k), ev, 1e-3)) {
                                std::cerr << "Scenario " << sid << " effective " << k << " got=" << res.at("effective").value(k, Json()) << " exp=" << ev << "\n";
                                assert(false);
                            }
                        }
                    }
                } catch (const TransferError& e) {
                    if (!expObj.contains("reason")) {
                        std::cerr << "Scenario " << sid << " unexpected error " << e.reasonId() << ": " << e.what() << "\n";
                        assert(false);
                    }
                    if (e.reasonId() != expObj.at("reason").get<std::string>()) {
                        std::cerr << "Scenario " << sid << " error reason got=" << e.reasonId() << " exp=" << expObj.at("reason") << "\n";
                        assert(false);
                    }
                }
            };

            if (baseExp.contains("notices_by_platform") && baseExp.at("notices_by_platform").is_object()) {
                for (const auto& [plat, nArr] : baseExp.at("notices_by_platform").items()) {
                    Json tgt = sc.at("target");
                    tgt["platform"] = plat;
                    runOne(tgt, baseExp, &nArr);
                }
            } else if (sc.contains("platforms") && sc.at("platforms").is_array()) {
                for (const auto& pItem : sc.at("platforms")) {
                    const std::string plat = pItem.get<std::string>();
                    Json tgt = sc.at("target");
                    tgt["platform"] = plat;
                    const Json& expObj = (sc.contains("platform_expect") && sc.at("platform_expect").contains(plat))
                        ? sc.at("platform_expect").at(plat)
                        : baseExp;
                    const Json* noticesPtr = expObj.contains("notices") ? &expObj.at("notices") : nullptr;
                    runOne(tgt, expObj, noticesPtr);
                }
            } else {
                const Json* noticesPtr = baseExp.contains("notices") ? &baseExp.at("notices") : nullptr;
                runOne(sc.at("target"), baseExp, noticesPtr);
                if (sc.contains("platform_expect") && sc.at("platform_expect").is_object()) {
                    for (const auto& [plat, pExp] : sc.at("platform_expect").items()) {
                        Json tgt = sc.at("target");
                        tgt["platform"] = plat;
                        const Json* pNotices = pExp.contains("notices") ? &pExp.at("notices") : nullptr;
                        runOne(tgt, pExp, pNotices);
                    }
                }
            }
            ++checked;
        }
        assert(checked == 99);
        std::cout << "  [OK] transfer scenario fixture cases: " << checked << "\n";
    }

    {
        // Modified-scope capture treats legacy preview and preview_display as equivalent preview baseline.
        Json legacyPreviewModifiedReq = {
            {"is_hdr", false},
            {"is_raw", true},
            {"identifier", "legacy.ARW"},
            {"processing_version", 3},
            {"scope", "modified"},
            {"values", {
                {"light.exposure_mode", "preview"},
                {"light.exposure", 0.5},
            }},
        };
        Json captured = captureTransferJson(legacyPreviewModifiedReq);
        assert(!captured.at("values").contains("light.exposure_mode"));
        assert(captured.at("values").at("light.exposure").get<double>() == 0.5);

        Json legacyPreviewOnlyReq = legacyPreviewModifiedReq;
        legacyPreviewOnlyReq["values"] = {{"light.exposure_mode", "preview"}};
        bool threwEmpty = false;
        try {
            (void)captureTransferJson(legacyPreviewOnlyReq);
        } catch (const TransferError& err) {
            threwEmpty = (err.reason == TransferErrorReason::EmptyScope);
        }
        assert(threwEmpty);

        Json sceneModifiedReq = legacyPreviewModifiedReq;
        sceneModifiedReq["values"] = {{"light.exposure_mode", "scene"}};
        Json capturedScene = captureTransferJson(sceneModifiedReq);
        assert(capturedScene.at("values").at("light.exposure_mode") == "scene");
        std::cout << "  [OK] capture modified omits legacy preview exposure_mode\n";
    }

    {
        auto makeSeedTarget = [](double targetStrength) {
            return Json{
                {"kind", "sdr_raw"},
                {"supports_raw_denoise", true},
                {"lens_valid", true},
                {"available_looks", Json::array({"recipe:hamada_daylight_v2"})},
                {"as_shot_wb", Json::array({5200.0, 8.0})},
                {"seed_payload", {
                    {"payload_version", 1},
                    {"scope_version", 1},
                    {"source", {
                        {"identifier", "seed.ARW"},
                        {"is_raw", true},
                        {"processing_version", 3},
                        {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", targetStrength}, {"settings_version", 4}}},
                    }},
                    {"values", {
                        {"looks.reference", {{"kind", "recipe"}, {"id", "hamada_daylight_v2"}}},
                        {"looks.strength", targetStrength},
                        {"light.exposure", 0.0},
                    }},
                }},
            };
        };
        auto makePayload = [](double sourceStrength, double exposure) {
            return Json{
                {"payload_version", 1},
                {"scope_version", 1},
                {"source", {
                    {"identifier", "android-endpoint.ARW"},
                    {"is_raw", true},
                    {"processing_version", 3},
                    {"recipe", {{"id", "hamada_daylight_v2"}, {"strength", sourceStrength}, {"settings_version", 4}}},
                }},
                {"values", {{"light.exposure", exposure}}},
            };
        };

        const Json r63 = prepareTransferJson(makePayload(0.6299999952316284, 5.0), makeSeedTarget(0.63));
        assert(r63.at("status") == "applied");
        assert(r63.at("state").at("light.exposure").get<double>() == 5.0);

        const Json r126 = prepareTransferJson(makePayload(1.2599999904632568, -5.0), makeSeedTarget(1.26));
        assert(r126.at("status") == "applied");
        assert(r126.at("state").at("light.exposure").get<double>() == -5.0);

        const Json r153 = prepareTransferJson(makePayload(1.5299999713897705, 5.0), makeSeedTarget(1.53));
        assert(r153.at("status") == "applied");
        assert(r153.at("state").at("light.exposure").get<double>() == 4.999999750673381);

        bool threw9 = false;
        try {
            (void)prepareTransferJson(makePayload(0.09000000357627869, 5.0), makeSeedTarget(0.09));
        } catch (const std::exception&) {
            threw9 = true;
        }
        assert(threw9);
        std::cout << "  [OK] Android Float32 slider-endpoint exact quantization boundary checks\n";
    }

    {
        Json v5Bands = Json::object();
        for (const char* b : {"reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"}) {
            v5Bands[b] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        }
        v5Bands["blacks"] = {{"cyan", 8.0}, {"magenta", 0.0}, {"yellow", -4.0}, {"black", 6.0}};
        const Json v5Payload = {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {
                {"identifier", "yasui-v5.ARW"},
                {"is_raw", true},
                {"processing_version", 3},
                {"recipe", {{"id", "takashi_yasui_zen"}, {"strength", 0.5}, {"settings_version", 5}}},
            }},
            {"values", {
                {"looks.reference", {{"kind", "recipe"}, {"id", "takashi_yasui_zen"}}},
                {"effects.texture", 10.0},
                {"color.calibration.blue_hue", -14.0},
                {"effects.halation.amount", 20.0},
                {"effects.bloom.amount", 12.0},
                {"effects.grain.amount", 10.0},
                {"color.selective_color", {{"method", "relative"}, {"bands", v5Bands}}},
            }},
        };
        const Json neutralTarget = {
            {"kind", "sdr_raw"},
            {"supports_raw_denoise", true},
            {"lens_valid", true},
            {"available_looks", Json::array({"recipe:takashi_yasui_zen"})},
            {"as_shot_wb", Json::array({5500.0, 10.0})},
        };
        const Json res = prepareTransferJson(v5Payload, neutralTarget);
        assert(res.at("status") == "applied");
        assert(res.at("state").at("looks.reference").at("kind") == "neutral");
        assert(res.at("state").at("looks.reference").at("id").is_null());
        assert(std::abs(res.at("state").at("effects.texture").get<double>() - 5.0) < 1e-6);
        assert(std::abs(res.at("state").at("color.calibration.blue_hue").get<double>() - (-7.0)) < 1e-6);
        assert(std::abs(res.at("state").at("effects.halation.amount").get<double>() - 10.0) < 1e-6);
        assert(std::abs(res.at("state").at("effects.bloom.amount").get<double>() - 6.0) < 1e-6);
        assert(std::abs(res.at("state").at("effects.grain.amount").get<double>() - 5.0) < 1e-6);
        assert(std::abs(res.at("state").at("color.selective_color").at("bands").at("blacks").at("cyan").get<double>() - 4.0) < 1e-6);
        assert(std::abs(res.at("state").at("color.selective_color").at("bands").at("blacks").at("black").get<double>() - 3.0) < 1e-6);

        const Json zeroTarget = {
            {"kind", "sdr_raw"},
            {"supports_raw_denoise", true},
            {"lens_valid", true},
            {"available_looks", Json::array({"recipe:takashi_yasui_zen"})},
            {"as_shot_wb", Json::array({5500.0, 10.0})},
            {"seed_payload", {
                {"payload_version", 1},
                {"scope_version", 1},
                {"source", {
                    {"identifier", "zero.ARW"},
                    {"is_raw", true},
                    {"processing_version", 3},
                    {"recipe", {{"id", "takashi_yasui_zen"}, {"strength", 0.0}, {"settings_version", 5}}},
                }},
                {"values", {
                    {"looks.reference", {{"kind", "recipe"}, {"id", "takashi_yasui_zen"}}},
                    {"looks.strength", 0.0},
                }},
            }},
        };
        const Json scOnlyPayload = {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {
                {"identifier", "src.ARW"},
                {"is_raw", true},
                {"processing_version", 3},
            }},
            {"values", {{"color.selective_color", {{"method", "relative"}, {"bands", v5Bands}}}}},
        };
        bool threwZeroSc = false;
        try {
            (void)prepareTransferJson(scOnlyPayload, zeroTarget);
        } catch (const TransferError& err) {
            threwZeroSc = (err.reason == TransferErrorReason::Unrepresentable);
        }
        assert(threwZeroSc);

        const Json defaultWheel = {{"hue", 0.0}, {"saturation", 0.0}, {"luminance", 0.0}};
        Json v5AllExceptHsl = {
            {"looks.reference", {{"kind", "recipe"}, {"id", "takashi_yasui_zen"}}},
            {"looks.strength", 0.5},
            {"light.exposure", 0.2},
            {"light.contrast", 1.1},
            {"light.highlights", -0.1},
            {"light.shadows", 0.1},
            {"color.saturation", 1.0},
            {"color.white_balance.mode", "camera"},
            {"color.white_balance.temperature_kelvin", nullptr},
            {"color.white_balance.tint", 0.0},
            {"light.s_curve", 0.0},
            {"tone.black_point", -4.0},
            {"tone.white_point", 4.0},
            {"color.vibrance", 6.0},
            {"effects.clarity", 4.0},
            {"effects.dehaze", 2.0},
            {"light.curve", {{"mode", "legacy"}, {"points", Json::array()}}},
            {"color.grading.shadows", defaultWheel},
            {"color.grading.midtones", defaultWheel},
            {"color.grading.highlights", defaultWheel},
            {"effects.texture", 10.0},
            {"color.calibration.shadow_tint", 0.0},
            {"color.calibration.red_hue", 0.0},
            {"color.calibration.red_saturation", 0.0},
            {"color.calibration.green_hue", 0.0},
            {"color.calibration.green_saturation", 0.0},
            {"color.calibration.blue_hue", -14.0},
            {"color.calibration.blue_saturation", 0.0},
            {"effects.halation.amount", 20.0},
            {"effects.halation.threshold", 78.0},
            {"effects.halation.radius", 36.0},
            {"effects.halation.hue", -8.0},
            {"effects.bloom.amount", 12.0},
            {"effects.bloom.threshold", 80.0},
            {"effects.bloom.radius", 40.0},
            {"effects.grain.amount", 10.0},
            {"effects.grain.size", 18.0},
            {"effects.grain.roughness", 65.0},
            {"effects.grain.tone_curve", "negative_asymmetric"},
            {"effects.grain.format_preset", "135"},
            {"light.curve.apply_to_luminosity", true},
            {"color.grading.blending", 50.0},
            {"color.grading.balance", 0.0},
            {"color.selective_color", {{"method", "relative"}, {"bands", v5Bands}}},
        };
        const Json missingHslPayload = {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {
                {"identifier", "yasui-v5.ARW"},
                {"is_raw", true},
                {"processing_version", 3},
                {"recipe", {{"id", "takashi_yasui_zen"}, {"strength", 0.5}, {"settings_version", 5}}},
            }},
            {"values", v5AllExceptHsl},
        };
        const Json missingHslRes = prepareTransferJson(missingHslPayload, neutralTarget);
        assert(missingHslRes.at("state").at("looks.reference").at("kind") == "neutral");
        assert(std::abs(missingHslRes.at("state").at("color.calibration.blue_hue").get<double>() - (-7.0)) < 1e-6);

        Json v5Complete = v5AllExceptHsl;
        for (const char* axis : {"hue", "saturation", "lightness"}) {
            for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
                v5Complete[std::string("color.hsl.") + axis + "." + ch] = 0.0;
            }
        }
        Json fullV5Payload = missingHslPayload;
        fullV5Payload["values"] = v5Complete;
        const Json fullV5Res = prepareTransferJson(fullV5Payload, neutralTarget);
        assert(fullV5Res.at("state").at("looks.reference").at("kind") == "recipe");
        assert(fullV5Res.at("state").at("looks.reference").at("id") == "takashi_yasui_zen");
        assert(std::abs(fullV5Res.at("state").at("color.calibration.blue_hue").get<double>() - (-14.0)) < 1e-6);
        std::cout << "  [OK] Master recipe v5 white-box scaling, selective color inversion, HSL completeness & neutral downgrade\n";
    }
}

void testEditRecipeValidationCanonicalizationAndTransfer() {
    sony2fuji::EditRecipe r;
    r.inputPath = "/photos/DSC00001.ARW";
    r.outputPath = "/photos/DSC00001.jpg";
    std::string canonical = sony2fuji::serializeEditRecipe(r);

    sony2fuji_blob errBlob{};
    if (sony2fuji_edit_recipe_validate_json(canonical.c_str(), &errBlob) != SONY2FUJI_STATUS_OK) {
        std::cerr << "edit_recipe_validate failed: " << blobToString(errBlob) << "\ncanonical=" << canonical << "\n";
        assert(false);
    }
    assert(errBlob.size_bytes == 0);

    assert(sony2fuji_edit_recipe_validate_json("{\"schema_version\":999}", &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(errBlob.size_bytes > 0);
    sony2fuji_release_blob(&errBlob);

    sony2fuji_blob canonBlob{};
    assert(sony2fuji_edit_recipe_canonicalize_json(canonical.c_str(), &canonBlob, &errBlob) == SONY2FUJI_STATUS_OK);
    assert(blobToString(canonBlob) == canonical);

    sony2fuji_blob payloadBlob{};
    assert(sony2fuji_edit_recipe_to_transfer_payload_json(canonical.c_str(), &payloadBlob, &errBlob) == SONY2FUJI_STATUS_OK);
    Json payload = Json::parse(blobToString(payloadBlob));
    assert(payload.at("payload_version") == 1);
    assert(payload.at("values").contains("light.exposure"));

    sony2fuji::EditRecipe hdrRecipe;
    hdrRecipe.inputPath = "/photos/DSC00001.ARW";
    hdrRecipe.outputPath = "/photos/DSC00001.hif";
    hdrRecipe.hdr = sony2fuji::HDRRecipeSettings{};
    hdrRecipe.hdr->processingVersion = 10;
    hdrRecipe.hdr->peakLimitEV = 2.0f;
    hdrRecipe.hdr->sdrExposureEV = 0.25f;
    Json hdrPayload = sony2fuji::recipeToTransferPayload(hdrRecipe);
    assert(hdrPayload.at("payload_version") == 2);
    assert(approxEqualJson(hdrPayload.at("values").at("hdr.peak_limit_ev"), Json(2.0)));

    sony2fuji_release_blob(&canonBlob);
    sony2fuji_release_blob(&payloadBlob);
    sony2fuji_release_blob(&errBlob);
    std::cout << "  [OK] CanonicalEditRecipe validate/canonicalize/to_transfer_payload\n";
}

void testBatchJournal() {
    using namespace sony2fuji::batch;

    const std::string vec = "123456789";
    assert(crc32Ieee(vec) == 0xCBF43926u);
    assert(sony2fuji_batch_journal_crc32(reinterpret_cast<const uint8_t*>(vec.data()), vec.size()) == 0xCBF43926u);

    assert(kRbj3Magic == 0x52424a33u);
    assert(isUnsupportedFutureJournal("{\"version\":99,\"id\":\"x\"}", kMaxPropertiesJournalVersion));
    assert(!isUnsupportedFutureJournal("{\"version\":3,\"id\":\"x\"}", kMaxPropertiesJournalVersion));
    assert(sony2fuji_batch_journal_is_future_bytes(
               reinterpret_cast<const uint8_t*>("journal.version=9\n"), 18, kMaxPropertiesJournalVersion) == 1);
    {
        auto frozenJob = [](int version) {
            return Json{{"version", 3}, {"id", "x"}, {"rows", {{
                {"id", "r1"},
                {"frozen", {{"version", 1}, {"settings", {
                    {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", version}}},
                    {"rawDetail", false},
                }}}},
            }}}}.dump();
        };
        assert(!isUnsupportedFutureJournal(frozenJob(4), kMaxPropertiesJournalVersion));
        assert(!isUnsupportedFutureJournal(frozenJob(5), kMaxPropertiesJournalVersion));
        assert(isUnsupportedFutureJournal(frozenJob(6), kMaxPropertiesJournalVersion));
        std::string fields;
        for (int i = 0; i < 53; ++i) fields += "0|";
        const std::string v4Props = "journal.version=1\nsource.settings=" + fields + "rawlab,4\n";
        const std::string v5Props = "journal.version=1\nsource.settings=" + fields + "rawlab,5\n";
        const std::string v6Props = "journal.version=1\nsource.settings=" + fields + "rawlab,6\n";
        assert(!isUnsupportedFutureJournal(v4Props, kMaxPropertiesJournalVersion));
        assert(!isUnsupportedFutureJournal(v5Props, kMaxPropertiesJournalVersion));
        assert(isUnsupportedFutureJournal(v6Props, kMaxPropertiesJournalVersion));
    }

    {
        Json job = {
            {"version", 3},
            {"settingsMode", "per_target_frozen"},
            {"id", "job-1"},
            {"generation", "gen-1"},
            {"outputFormat", "rendered_dng"},
            {"longEdge", 4096},
            {"outputSharpening", "high"},
            {"rows", {{
                {"id", "r1"},
                {"inputPath", "/photos/DSC0001.ARW"},
                {"displayName", "DSC0001.ARW"},
                {"status", "pending"},
                {"outputName", "DSC0001.dng"},
                {"frozen", {
                    {"version", 1},
                    {"settingsVersion", 1},
                    {"ordinal", 0},
                    {"inputSha256", std::string(64, 'a')},
                    {"outputFormat", "rendered_dng"},
                    {"longEdge", 4096},
                    {"outputSharpening", "high"}
                }}
            }}}
        };
        sony2fuji_blob normBlob{};
        sony2fuji_blob errBlob{};
        if (sony2fuji_batch_journal_validate_job_json(job.dump().c_str(), &normBlob, &errBlob) != SONY2FUJI_STATUS_OK) {
            std::cerr << "batch validate failed: " << blobToString(errBlob) << "\n";
            assert(false);
        }
        Json norm = Json::parse(blobToString(normBlob));
        assert(norm.at("output_sharpening") == "off");
        assert(norm.at("rows")[0].at("frozen").at("output_sharpening") == "off");

        Json badJob = job;
        badJob["longEdge"] = 70000;
        assert(sony2fuji_batch_journal_validate_job_json(badJob.dump().c_str(), &normBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        badJob = job;
        badJob["rows"][0]["frozen"]["inputSha256"] = "not-hex64";
        assert(sony2fuji_batch_journal_validate_job_json(badJob.dump().c_str(), &normBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

        sony2fuji_release_blob(&normBlob);
        sony2fuji_release_blob(&errBlob);
    }

    TempDirGuard tmp("batch-journal-test");
    sony2fuji_batch_journal* j = nullptr;
    assert(sony2fuji_batch_journal_open(sony2fuji::platform::pathToUtf8(tmp.path).c_str(), &j) == SONY2FUJI_STATUS_OK);

    Json job = {
        {"version", 3},
        {"settingsMode", "uniform_frozen"},
        {"id", "job-crash"},
        {"generation", "gen-a"},
        {"outputFormat", "jpeg"},
        {"rows", {
            {{"id", "r0"}, {"inputPath", "/a/1.ARW"}, {"displayName", "1.ARW"}, {"status", "pending"}, {"outputName", "1.jpg"}},
            {{"id", "r1"}, {"inputPath", "/a/2.ARW"}, {"displayName", "2.ARW"}, {"status", "pending"}, {"outputName", "2.jpg"}},
            {{"id", "r2"}, {"inputPath", "/a/3.ARW"}, {"displayName", "3.ARW"}, {"status", "pending"}, {"outputName", "3.jpg"}}
        }}
    };
    sony2fuji_blob genBlob{};
    assert(sony2fuji_batch_journal_save_json(j, job.dump().c_str(), &genBlob) == SONY2FUJI_STATUS_OK);
    std::string gen = blobToString(genBlob);
    job["generation"] = gen;
    job["rows"][0]["status"] = "succeeded";
    job["rows"][0]["outputReady"] = true;
    assert(sony2fuji_batch_journal_record_row_json(j, job.dump().c_str(), 0) == SONY2FUJI_STATUS_OK);
    job["rows"][1]["status"] = "processing";
    assert(sony2fuji_batch_journal_record_row_json(j, job.dump().c_str(), 1) == SONY2FUJI_STATUS_OK);
    job["rows"][2]["status"] = "publishing";
    assert(sony2fuji_batch_journal_record_row_json(j, job.dump().c_str(), 2) == SONY2FUJI_STATUS_OK);

    fs::path rowsFile = tmp.path / "job-crash.rows";
    assert(fs::exists(rowsFile));
    {
        std::ofstream ofs(rowsFile, std::ios::binary | std::ios::app);
        const uint8_t trash[] = {0x00, 0x00, 0x00, 0x10, 0xDE, 0xAD, 0xBE, 0xEF};
        ofs.write(reinterpret_cast<const char*>(trash), sizeof(trash));
    }

    sony2fuji_blob loadedBlob{};
    int32_t found = 0;
    assert(sony2fuji_batch_journal_load_json(j, "job-crash", &loadedBlob, &found) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    Json loaded = Json::parse(blobToString(loadedBlob));
    assert(loaded.at("rows")[0].at("status") == "succeeded");
    assert(loaded.at("rows")[1].at("status") == "pending");
    assert(loaded.at("rows")[2].at("status") == "needs_confirmation");

    sony2fuji_blob qPathsBlob{};
    assert(sony2fuji_batch_journal_quarantine(j, "job-crash", &qPathsBlob) == SONY2FUJI_STATUS_OK);
    Json qPaths = Json::parse(blobToString(qPathsBlob));
    assert(qPaths.is_array() && !qPaths.empty());
    assert(qPaths[0].get<std::string>().find(".corrupt-") != std::string::npos);

    Json doneJob = job;
    doneJob["id"] = "job-done";
    doneJob["rows"][0]["status"] = "succeeded";
    doneJob["rows"][1]["status"] = "succeeded";
    doneJob["rows"][2]["status"] = "succeeded";
    assert(sony2fuji_batch_journal_save_json(j, doneJob.dump().c_str(), &genBlob) == SONY2FUJI_STATUS_OK);
    sony2fuji_blob pendingBlob{};
    assert(sony2fuji_batch_journal_pending_json(j, &pendingBlob) == SONY2FUJI_STATUS_OK);
    Json pendingIds = Json::parse(blobToString(pendingBlob));
    assert(pendingIds.empty());
    assert(!fs::exists(tmp.path / "job-done.json"));

    {
        std::ofstream ofs(tmp.path / "job-future.json", std::ios::binary);
        ofs << "{\"version\":99,\"id\":\"job-future\"}";
    }
    assert(sony2fuji_batch_journal_load_json(j, "job-future", &loadedBlob, &found) == SONY2FUJI_STATUS_UNSUPPORTED);
    assert(fs::exists(tmp.path / "job-future.json"));

    sony2fuji_release_blob(&genBlob);
    sony2fuji_release_blob(&loadedBlob);
    sony2fuji_release_blob(&qPathsBlob);
    sony2fuji_release_blob(&pendingBlob);
    sony2fuji_batch_journal_close(j);
    std::cout << "  [OK] BatchJournal CRC32/RBJ3/recovery/quarantine/future-check\n";
}

void testDiagnostics() {
    using namespace sony2fuji::diagnostics;
    const std::string kUsersPrefix = std::string("/") + "Users/";
    const std::string kWinUsersPrefix = std::string("C:\\") + "Users\\";

    sony2fuji_blob idBlob{};
    assert(sony2fuji_diag_generate_report_id(1700000000LL, &idBlob) == SONY2FUJI_STATUS_OK);
    std::string id = blobToString(idBlob);
    assert(id.rfind("RL-20231114-", 0) == 0);
    assert(sony2fuji_diag_is_valid_report_id(id.c_str()) == 1);
    assert(sony2fuji_diag_is_valid_report_id("RL-20231114-ZZZZZZZZ") == 0);
    sony2fuji_release_blob(&idBlob);

    {
        const std::string aliceRoot = kUsersPrefix + "alice";
        std::string extra =
            "[[\"" + aliceRoot + "/Pictures/Raw\", \"<photos>\"], [\"" + aliceRoot + "\", \"<home>\"]]";
        std::string raw =
            "Failed loading file://" + aliceRoot + "/secret.arw and content://media/external/file/99 "
            "at " + aliceRoot + "/Pictures/Raw/shoot1/DSC0001.ARW and " + kWinUsersPrefix + "Alice\\Docs\\x.cube "
            "and \\\\nas\\share\\photo.raf plus /Volumes/Card/IMG_1234.NEF and bare clip_01.cr3";
        sony2fuji_blob redBlob{};
        assert(sony2fuji_diag_redact_text(raw.c_str(), 1024, extra.c_str(), &redBlob) == SONY2FUJI_STATUS_OK);
        std::string red = blobToString(redBlob);
        assert(red.find("alice") == std::string::npos);
        assert(red.find("Alice") == std::string::npos);
        assert(red.find("<uri>") != std::string::npos);
        assert(red.find("<photos>") != std::string::npos);
        assert(red.find("<path>") != std::string::npos);
        assert(red.find("<file>.cr3") != std::string::npos);

        assert(sony2fuji_diag_redact_text("0123456789abcdef", 10, nullptr, &redBlob) == SONY2FUJI_STATUS_OK);
        assert(blobToString(redBlob) == "0123456789 [truncated]");
        sony2fuji_release_blob(&redBlob);
    }

    {
        auto cleaned = DiagnosticRedactor::cleanContext({
            {"extension", "ARW"},
            {"declaredType", "dyn.age324abc"},
            {"path", kUsersPrefix + "secret/file.arw"}
        });
        assert(cleaned.at("extension") == "arw");
        assert(cleaned.count("declaredType") == 0);
        assert(cleaned.at("path") == "<path>");

        sony2fuji_blob urlBlob{};
        sony2fuji_blob errBlob{};
        assert(sony2fuji_diag_validate_sls_endpoint("http://example.com/logstores/app/track", 0, &urlBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        assert(sony2fuji_diag_validate_sls_endpoint("https://proj.cn-hangzhou.log.aliyuncs.com/logstores/rawlab/track", 0, &urlBlob, &errBlob) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_diag_validate_sls_endpoint("http://127.0.0.1:8080/track", 1, &urlBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        assert(sony2fuji_diag_validate_sls_endpoint("http://127.0.0.1:8080/logstores/rawlab/track", 1, &urlBlob, &errBlob) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_blob(&urlBlob);
        sony2fuji_release_blob(&errBlob);
    }

    {
        sony2fuji_diag_store* store = nullptr;
        Json env = {{"platform", "macos"}, {"appVersion", "0.5.1"}, {"build", "510"}};
        assert(sony2fuji_diag_store_create(env.dump().c_str(), 15, 0, 16, &store) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_diag_store_set_session_meta(store, "sess-1", "2026-12-04T00:00:00Z", 1) == SONY2FUJI_STATUS_OK);
        for (int i = 0; i < 20; ++i) {
            std::string msg = "step " + kUsersPrefix + "bob/shot_" + std::to_string(i) + ".arw";
            assert(sony2fuji_diag_store_add_breadcrumb(store, "info", "export", "render", msg.c_str(), R"({"extension":"cube"})", "2026-12-04T00:00:01Z") == SONY2FUJI_STATUS_OK);
        }
        Json err = {
            {"operation", "export"},
            {"stage", "encode"},
            {"domain", "rawlab"},
            {"code", 42},
            {"nativeStatus", 3},
            {"context", {{"declaredType", "dyn.bad"}, {"extension", "arw"}}},
            {"timestamp", "2026-12-04T00:00:02Z"}
        };
        assert(sony2fuji_diag_store_record_error(store, err.dump().c_str()) == SONY2FUJI_STATUS_OK);

        sony2fuji_blob bundleBlob{};
        sony2fuji_blob slsBlob{};
        sony2fuji_blob errBlob{};
        const std::string bundleNote = "note " + kUsersPrefix + "bob/raw.arw";
        assert(sony2fuji_diag_store_build_bundle_json(store, bundleNote.c_str(), "RL-20261204-ABCDEF01", "2026-12-04T00:00:03Z", &bundleBlob, &errBlob) == SONY2FUJI_STATUS_OK);
        Json bundle = Json::parse(blobToString(bundleBlob));
        assert(bundle.at("reportId") == "RL-20261204-ABCDEF01");
        assert(bundle.at("manifest").at("droppedBreadcrumbs").get<int>() == 5);
        assert(bundle.at("breadcrumbsJsonl").get<std::string>().find("bob") == std::string::npos);

        assert(sony2fuji_diag_store_build_sls_payload_json(store, "note", "RL-20261204-ABCDEF01", "2026-12-04T00:00:03Z", &slsBlob, &errBlob) == SONY2FUJI_STATUS_OK);
        Json sls = Json::parse(blobToString(slsBlob));
        assert(sls.at("__logs__").is_array() && !sls.at("__logs__").empty());

        sony2fuji_release_blob(&bundleBlob);
        sony2fuji_release_blob(&slsBlob);
        sony2fuji_release_blob(&errBlob);
        sony2fuji_diag_store_destroy(store);
    }

    {
        DiagnosticEnvironment env{"macos", "0.5.1", "510", "15.0", "Mac"};
        DiagnosticSessionStore smallCountStore(env, 5, kMaxBreadcrumbBytes, 4);
        for (int i = 0; i < 15; ++i) {
            smallCountStore.addBreadcrumb("info", "test", "step", "msg_" + std::to_string(i), {}, "2026-12-04T00:00:00Z");
        }
        assert(smallCountStore.breadcrumbCount() == 5);
        assert(smallCountStore.droppedBreadcrumbs() == 10);
        assert(smallCountStore.breadcrumbs().front().seq == 11);
        assert(smallCountStore.breadcrumbs().back().seq == 15);

        DiagnosticSessionStore tightBytesStore(env, 500, 450, 4);
        for (int i = 0; i < 15; ++i) {
            tightBytesStore.addBreadcrumb("info", "test", "step", "entry_" + std::to_string(i), {}, "2026-12-04T00:00:00Z");
        }
        auto tightBundle = tightBytesStore.buildBundle(std::nullopt, "RL-20261204-12345678", "2026-12-04T00:00:01Z");
        assert(tightBundle.breadcrumbsJsonl.size() <= 450);
        assert(tightBytesStore.breadcrumbCount() > 0 && tightBytesStore.breadcrumbCount() < 10);
        assert(tightBytesStore.droppedBreadcrumbs() == static_cast<int>(15 - tightBytesStore.breadcrumbCount()));

        DiagnosticSessionStore tinyBytesStore(env, 5, 16, 4);
        tinyBytesStore.addBreadcrumb("info", "test", "step", "too_large_entry", {}, "2026-12-04T00:00:00Z");
        assert(tinyBytesStore.breadcrumbCount() == 0);
        assert(tinyBytesStore.droppedBreadcrumbs() == 1);
    }

    {
        // Point 3 (#785): \\?\UNC\..., //server/share/..., trailing folder with spaces, and >82-byte CJK folder names
        // must be redacted in both recent-errors.json and breadcrumbs.jsonl while keeping error codes, function names,
        // sizes, and update feed URLs readable.
        const std::string longCjkFolder = "虚构测试目录名称超过八十二字节用于验证隐私路径脱敏不泄漏三十六个汉字甲乙";
        assert(longCjkFolder.size() > 82);
        const std::string uncExtended = "\\\\?\\UNC\\fakesrv01\\fakeshare01\\priv_dir\\img01.dng";
        const std::string uncForward = "//fakesrv02/fakeshare02/Quiet Studio/img02.arw";
        const std::string spacedPosixFolder = kUsersPrefix + "fakeowner/Secret Portfolio 2026";
        const std::string spacedWinFolder = kWinUsersPrefix + "FakeOwner\\Family Holiday Folder";
        const std::string longFolderPath = kUsersPrefix + "fakeowner/" + longCjkFolder + "/leaf_sub";
        const std::string feedAppcast = "https://github.com/dancancer/RawLab/releases/latest/download/appcast.xml";
        const std::string feedApi = "https://api.github.com/repos/dancancer/RawLab/releases/latest";

        DiagnosticEnvironment env{"macos", "0.19.0", "1900", "15.2", "Mac"};
        DiagnosticSessionStore diagStore(env);
        diagStore.setExtraPaths({{kUsersPrefix + "fakeowner/PhotosRoot", "<photos>"}});

        const std::string mixedMsg =
            "DevelopController::openFile failed in sony2fuji_detect_file_kind errno=13 (EACCES) "
            "size=4096x2730 bytes=18432000 "
            "unc1=" + uncExtended + " unc2=" + uncForward + " "
            "dir1=" + spacedPosixFolder + " feed=" + feedAppcast + " "
            "dir2='" + spacedWinFolder + "' long=" + longFolderPath;
        const std::map<std::string, std::string> mixedCtx = {
            {"uncExtended", "\\\\?\\UNC\\fakesrv01\\fakeshare01\\Vault Folder"},
            {"uncForward", "//fakesrv02/fakeshare02/Quiet Studio"},
            {"spacedDir", spacedPosixFolder},
            {"spacedExtra", kUsersPrefix + "fakeowner/PhotosRoot/Spring Shoot 2026"},
            {"longDir", kUsersPrefix + "fakeowner/" + longCjkFolder},
            {"function", "DevelopController::openFile"},
            {"errorCode", "EACCES(13)"},
            {"frameSize", "4096x2730 (18432000 bytes)"},
            {"feedUrl", feedAppcast},
            {"releaseApi", feedApi},
        };

        diagStore.addBreadcrumb("error", "import", "openFile", mixedMsg, mixedCtx, "2026-12-27T00:00:01Z");
        diagStore.recordError(
            "photoImport",
            "openFile",
            "POSIXErrorDomain",
            13,
            {
                {"message", mixedMsg},
                {"uncExtended", "\\\\?\\UNC\\fakesrv01\\fakeshare01\\Vault Folder"},
                {"uncForward", "//fakesrv02/fakeshare02/Quiet Studio"},
                {"spacedDir", spacedPosixFolder},
                {"longDir", kUsersPrefix + "fakeowner/" + longCjkFolder},
                {"function", "sony2fuji_detect_file_kind"},
                {"frameSize", "4096x2730 (18432000 bytes)"},
                {"feedUrl", feedAppcast},
                {"releaseApi", feedApi},
            },
            3,
            1042,
            std::nullopt,
            {{"RawLabCore", 77}},
            "2026-12-27T00:00:02Z");

        const DiagnosticReportBundle bundle = diagStore.buildBundle(std::nullopt, "RL-20261227-ABCDEF01", "2026-12-27T00:00:03Z");
        for (const std::string* surface : {&bundle.breadcrumbsJsonl, &bundle.recentErrorsJson}) {
            for (const char* forbidden : {
                     "fakesrv01", "fakeshare01", "priv_dir", "img01", "Vault Folder",
                     "fakesrv02", "fakeshare02", "Quiet Studio", "img02",
                     "fakeowner", "FakeOwner", "Secret Portfolio", "Portfolio 2026",
                     "Family Holiday", "Holiday Folder", "Spring Shoot",
                     "虚构测试目录", "三十六个汉字", "leaf_sub"
                 }) {
                assert(surface->find(forbidden) == std::string::npos);
            }
            for (const std::string& readable : {
                     std::string("sony2fuji_detect_file_kind"),
                     std::string("4096x2730"),
                     std::string("18432000"),
                     feedAppcast,
                     feedApi,
                 }) {
                assert(surface->find(readable) != std::string::npos);
            }
        }
        assert(bundle.breadcrumbsJsonl.find("DevelopController::openFile") != std::string::npos);
        assert(bundle.breadcrumbsJsonl.find("errno=13") != std::string::npos);
        assert(bundle.breadcrumbsJsonl.find("EACCES") != std::string::npos);
        assert(bundle.recentErrorsJson.find("\"POSIXErrorDomain\"") != std::string::npos);
        assert(bundle.recentErrorsJson.find("1042") != std::string::npos);
        assert(bundle.recentErrorsJson.find("77") != std::string::npos);
    }
    std::cout << "  [OK] DiagnosticCenter ID/redactor/store/bundle/SLS\n";
}

void testAIModelPackageStore() {
    using namespace sony2fuji::ai_models;

    {
        fs::path catPath = repoRoot() / "Shared/ai-models/catalog.json";
        assert(fs::exists(catPath));
        std::string catText = readTextFile(catPath);
        sony2fuji_blob normBlob{};
        sony2fuji_blob errBlob{};
        auto st = sony2fuji_ai_model_validate_catalog_json(catText.c_str(), nullptr, 0, &normBlob, &errBlob);
        assert(st == SONY2FUJI_STATUS_OK);
        Json parsed = Json::parse(blobToString(normBlob));
        assert(parsed.at("schemaVersion") == 1);
        assert(parsed.at("platforms").is_object() && !parsed.at("platforms").empty());
        sony2fuji_release_blob(&normBlob);
        sony2fuji_release_blob(&errBlob);
    }

    assert(!isSafeRelativePath("foo:bar.bin"));
    assert(!isSafeRelativePath("../escape.bin"));
    assert(!isSafeRelativePath("/abs/path.bin"));
    assert(isSafeRelativePath("weights/model.bin"));

    TempDirGuard tmp("ai-model-test");
    fs::path pkgDir = tmp.path / "pkg";
    fs::create_directories(pkgDir / "sub");
    std::string f1 = "hello-weights-1";
    std::string f2 = "hello-weights-22";
    std::string fm = "{\"version\":1}";
    auto w1 = pkgDir / "a.bin";
    auto w2 = pkgDir / "sub/b.bin";
    auto wm = pkgDir / "manifest.json";
    {
        std::ofstream o1(w1, std::ios::binary);
        o1.write(f1.data(), static_cast<std::streamsize>(f1.size()));
        std::ofstream o2(w2, std::ios::binary);
        o2.write(f2.data(), static_cast<std::streamsize>(f2.size()));
        std::ofstream om(wm, std::ios::binary);
        om.write(fm.data(), static_cast<std::streamsize>(fm.size()));
    }
    std::string h1 = sony2fuji::hash::sha256Bytes(f1.data(), f1.size());
    std::string h2 = sony2fuji::hash::sha256Bytes(f2.data(), f2.size());
    std::string hm = sony2fuji::hash::sha256Bytes(fm.data(), fm.size());

    fs::path archivePath = tmp.path / "bundle.zip";
    std::string archiveBytes = "FAKEZIP";
    {
        std::ofstream oa(archivePath, std::ios::binary);
        oa.write(archiveBytes.data(), static_cast<std::streamsize>(archiveBytes.size()));
    }
    std::string archHash = sony2fuji::hash::sha256Bytes(archiveBytes.data(), archiveBytes.size());

    Json desc = {
        {"schemaVersion", 1},
        {"platform", "macos"},
        {"url", "https://cdn.example.com/model.zip"},
        {"archiveName", "model.zip"},
        {"archiveSha256", archHash},
        {"archiveBytes", archiveBytes.size()},
        {"manifestSha256", hm},
        {"unpackedBytes", f1.size() + f2.size() + fm.size()},
        {"entries", {
            {{"path", "manifest.json"}, {"kind", "file"}, {"bytes", fm.size()}, {"sha256", hm}},
            {{"path", "a.bin"}, {"kind", "file"}, {"bytes", f1.size()}, {"sha256", h1}},
            {{"path", "sub"}, {"kind", "directory"}, {"bytes", 0}},
            {{"path", "sub/b.bin"}, {"kind", "file"}, {"bytes", f2.size()}, {"sha256", h2}}
        }}
    };

    sony2fuji_blob errBlob{};
    assert(sony2fuji_ai_model_verify_archive(
               sony2fuji::platform::pathToUtf8(archivePath).c_str(),
               desc.dump().c_str(), &errBlob) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_ai_model_verify_package(
               sony2fuji::platform::pathToUtf8(pkgDir).c_str(),
               desc.dump().c_str(), 1, &errBlob) == SONY2FUJI_STATUS_OK);

    {
        std::ofstream o1(w1, std::ios::binary | std::ios::trunc);
        o1 << "TAMPERED-BYTES!";
    }
    assert(sony2fuji_ai_model_verify_package(
               sony2fuji::platform::pathToUtf8(pkgDir).c_str(),
               desc.dump().c_str(), 1, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(errBlob.size_bytes > 0);
    sony2fuji_release_blob(&errBlob);

    int32_t sufficient = 0;
    uint64_t reqBytes = 0;
    uint64_t availBytes = 0;
    assert(sony2fuji_ai_model_check_disk_space(
               sony2fuji::platform::pathToUtf8(tmp.path).c_str(),
               desc.dump().c_str(), 1024, &sufficient, &reqBytes, &availBytes, &errBlob) == SONY2FUJI_STATUS_OK);
    assert(sufficient == 1);
    assert(availBytes > 0);

    fs::create_directories(tmp.path / ".tmp-stage-dir");
    {
        std::ofstream os(tmp.path / ".tmp-orphan.zip", std::ios::binary);
        os << "stale";
    }
    sony2fuji_blob removedBlob{};
    assert(sony2fuji_ai_model_cleanup_stale_temp(
               sony2fuji::platform::pathToUtf8(tmp.path).c_str(), &removedBlob) == SONY2FUJI_STATUS_OK);
    Json removed = Json::parse(blobToString(removedBlob));
    assert(removed.size() == 2);
    assert(!fs::exists(tmp.path / ".tmp-stage-dir"));
    assert(!fs::exists(tmp.path / ".tmp-orphan.zip"));

    sony2fuji_release_blob(&removedBlob);
    std::cout << "  [OK] AIModelPackageStore catalog/verify/disk-space/temp-cleanup\n";
}

}

int main() {
    std::cout << "[F16 Core Consolidation Tests]\n";
    testAdjustmentTransferAndFixtures();
    testEditRecipeValidationCanonicalizationAndTransfer();
    testBatchJournal();
    testDiagnostics();
    testAIModelPackageStore();
    std::cout << "All F16 Core Consolidation tests passed.\n";
    return 0;
}
