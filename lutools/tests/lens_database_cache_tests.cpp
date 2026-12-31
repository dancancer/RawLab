#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "sony2fuji/lens_correction.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

struct StartGate {
    std::mutex mutex;
    std::condition_variable cv;
    int arrived = 0;
    int target = 0;

    explicit StartGate(int count) : target(count) {}

    void arriveAndWait() {
        std::unique_lock<std::mutex> lock(mutex);
        ++arrived;
        if (arrived >= target) {
            cv.notify_all();
        } else {
            cv.wait(lock, [this] { return arrived >= target; });
        }
    }
};

std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(static_cast<bool>(in), "unable to read fixture xml: " + path.u8string());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(const std::filesystem::path& path, const std::string& contents) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    require(static_cast<bool>(out), "unable to write temp xml: " + path.u8string());
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    require(static_cast<bool>(out), "failed flushing temp xml: " + path.u8string());
}

void testSequentialTenSessionsExplicitDatabase(const std::filesystem::path& xmlPath) {
    const uint64_t before = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto pathStr = xmlPath.u8string();
    std::string firstIdentity;

    for (int i = 0; i < 10; ++i) {
        sony2fuji_session* session = nullptr;
        require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr, "session create");
        require(sony2fuji_session_set_lens_database(session, pathStr.c_str()) == SONY2FUJI_STATUS_OK,
            "session_set_lens_database failed");

        sony2fuji_lens_metadata meta{SONY2FUJI_LENS_METADATA_VERSION, sizeof(meta),
            "RawLab", "Test Camera", "RawLab", "Test 24mm f/2.8", 24.0f, 2.8f, 1.0f, 0, 1};
        sony2fuji_lens_report report{};
        uint32_t count = 0;
        require(sony2fuji_session_inspect_lens_metadata(session, &meta, &report, nullptr, 0, &count) == SONY2FUJI_STATUS_OK,
            "inspect_lens_metadata failed");
        require(count == 4, "unexpected lens catalog size");
        require(sony2fuji_session_destroy(session) == SONY2FUJI_STATUS_OK, "session destroy");

        const auto db = sony2fuji::LensCorrectionDatabase::load(pathStr);
        require(db != nullptr, "direct load returned null");
        if (i == 0) firstIdentity = db->cacheIdentity();
        require(db->cacheIdentity() == firstIdentity, "cacheIdentity changed across unchanged loads");
    }

    const uint64_t parses = sony2fuji::LensCorrectionDatabase::parseCount() - before;
    require(parses == 1,
        "10 sequential sessions with same lens database should parse once, got " + std::to_string(parses));
}

void testSequentialTenSessionsDefaultSystemDatabase() {
    const uint64_t before = sony2fuji::LensCorrectionDatabase::parseCount();
    for (int i = 0; i < 10; ++i) {
        sony2fuji_session* session = nullptr;
        require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr, "sys session create");
        sony2fuji_lens_metadata meta{SONY2FUJI_LENS_METADATA_VERSION, sizeof(meta),
            "RawLab", "Test Camera", "RawLab", "Test 24mm f/2.8", 24.0f, 2.8f, 1.0f, 0, 1};
        sony2fuji_lens_report report{};
        uint32_t count = 0;
        require(sony2fuji_session_inspect_lens_metadata(session, &meta, &report, nullptr, 0, &count) == SONY2FUJI_STATUS_OK,
            "default inspect_lens_metadata failed");
        require(sony2fuji_session_destroy(session) == SONY2FUJI_STATUS_OK, "sys session destroy");
    }
    const uint64_t parses = sony2fuji::LensCorrectionDatabase::parseCount() - before;
    require(parses == 1,
        "10 sequential sessions using default system lens database should load at most once, got " +
            std::to_string(parses));
}

void testConcurrentColdStartAndQueries(const std::filesystem::path& xmlPath, const std::filesystem::path& dirPath) {
    constexpr int kThreads = 8;
    StartGate gate(kThreads);
    std::vector<std::shared_ptr<sony2fuji::LensCorrectionDatabase>> loaded(kThreads);
    const uint64_t beforeFile = sony2fuji::LensCorrectionDatabase::parseCount();

    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&, i] {
            gate.arriveAndWait();
            loaded[i] = sony2fuji::LensCorrectionDatabase::load(xmlPath.u8string());
        });
    }
    for (auto& w : workers) w.join();

    const uint64_t parsesFile = sony2fuji::LensCorrectionDatabase::parseCount() - beforeFile;
    require(parsesFile == 1,
        "8 concurrent cold-start loads of same XML file must parse once, got " + std::to_string(parsesFile));

    for (int i = 0; i < kThreads; ++i) {
        require(loaded[i] != nullptr, "concurrent load returned nullptr");
        require(loaded[i]->cacheIdentity() == loaded[0]->cacheIdentity(),
            "concurrently loaded DB identities differ");
        require(loaded[i].get() == loaded[0].get(),
            "concurrently loaded DB instances were not shared from process cache");
    }

    sony2fuji::LensMetadata metadata;
    metadata.cameraMake = "RawLab";
    metadata.cameraModel = "Test Camera";
    metadata.lensMake = "RawLab";
    metadata.lensModel = "Test 24mm f/2.8";
    metadata.focalLength = 24.0f;
    metadata.aperture = 2.8f;
    sony2fuji::LensCorrectionOptions options;
    options.distortion = true;
    options.tca = true;

    StartGate queryGate(kThreads);
    std::vector<bool> queryOk(kThreads, false);
    workers.clear();
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&, i] {
            queryGate.arriveAndWait();
            for (int iter = 0; iter < 10; ++iter) {
                const auto profiles = loaded[i]->profiles(metadata);
                const auto report = loaded[i]->inspect(metadata, options);
                sony2fuji::LensCorrectionTransform transform(loaded[i], metadata, options, 65, 49, 3);
                if (profiles.size() != 4 || report.state != sony2fuji::LensCorrectionState::Matched || !transform.active()) {
                    return;
                }
            }
            queryOk[i] = true;
        });
    }
    for (auto& w : workers) w.join();
    for (int i = 0; i < kThreads; ++i) {
        require(queryOk[i], "concurrent read query on shared LensCorrectionDatabase failed");
    }

    StartGate dirGate(kThreads);
    const uint64_t beforeDir = sony2fuji::LensCorrectionDatabase::parseCount();
    std::vector<sony2fuji_status> dirStatuses(kThreads, SONY2FUJI_STATUS_PROCESSING_ERROR);
    workers.clear();
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&, i] {
            sony2fuji_session* session = nullptr;
            if (sony2fuji_session_create(&session) != SONY2FUJI_STATUS_OK) return;
            dirGate.arriveAndWait();
            const auto s1 = sony2fuji_session_set_lens_database(session, dirPath.u8string().c_str());
            sony2fuji_lens_metadata meta{SONY2FUJI_LENS_METADATA_VERSION, sizeof(meta),
                "RawLab", "Test Camera", "RawLab", "Test 24mm f/2.8", 24.0f, 2.8f, 1.0f, 0, 1};
            sony2fuji_lens_report report{};
            uint32_t count = 0;
            const auto s2 = sony2fuji_session_inspect_lens_metadata(session, &meta, &report, nullptr, 0, &count);
            sony2fuji_session_destroy(session);
            if (s1 == SONY2FUJI_STATUS_OK && s2 == SONY2FUJI_STATUS_OK && count == 4) {
                dirStatuses[i] = SONY2FUJI_STATUS_OK;
            }
        });
    }
    for (auto& w : workers) w.join();
    const uint64_t parsesDir = sony2fuji::LensCorrectionDatabase::parseCount() - beforeDir;
    for (int i = 0; i < kThreads; ++i) {
        require(dirStatuses[i] == SONY2FUJI_STATUS_OK, "concurrent C ABI directory lens DB load failed");
    }
    require(parsesDir == 1,
        "8 concurrent C ABI sessions loading same directory DB must parse once, got " + std::to_string(parsesDir));
}

void testInvalidationAndNonPoisoning(const std::filesystem::path& tempRoot) {
    const auto xmlFile = tempRoot / "dynamic-lenses.xml";
    const auto fixtureXml = readFile(std::filesystem::u8path(TEST_FIXTURE_DIR) / "lenses.xml");

    require(sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string()) == nullptr,
        "missing file unexpectedly succeeded");

    writeFile(xmlFile, fixtureXml);
    const uint64_t b1 = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto first = sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string());
    require(first != nullptr, "newly created xml file failed to load");
    require(sony2fuji::LensCorrectionDatabase::parseCount() - b1 == 1,
        "first load of created file should parse once");

    const uint64_t b2 = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto cached = sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string());
    require(cached != nullptr && cached->cacheIdentity() == first->cacheIdentity(), "cached load mismatch");
    require(sony2fuji::LensCorrectionDatabase::parseCount() - b2 == 0,
        "second load of unmodified file must hit cache (0 parses)");

    const auto originalMtime = std::filesystem::last_write_time(xmlFile);
    const auto originalSize = std::filesystem::file_size(xmlFile);
    const std::string sizeEdited = fixtureXml + "\n<!-- size-only -->\n";
    writeFile(xmlFile, sizeEdited);
    std::filesystem::last_write_time(xmlFile, originalMtime);
    require(std::filesystem::file_size(xmlFile) != originalSize,
        "size-only edit must change file size");
    require(std::filesystem::last_write_time(xmlFile) == originalMtime,
        "size-only edit must preserve original mtime");

    const uint64_t b3 = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto sizeReloaded = sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string());
    require(sizeReloaded != nullptr && sizeReloaded.get() != first.get(),
        "size-only change with equal mtime did not invalidate cached DB instance");
    require(sony2fuji::LensCorrectionDatabase::parseCount() - b3 == 1,
        "size-only change with equal mtime should trigger exactly 1 reload");

    const uint64_t b4 = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto sizeCached = sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string());
    require(sizeCached != nullptr && sizeCached.get() == sizeReloaded.get(),
        "size-only reload result not cached");
    require(sony2fuji::LensCorrectionDatabase::parseCount() - b4 == 0,
        "subsequent load after size-only change must hit updated cache (0 parses)");

    std::string mtimeEdited = sizeEdited;
    const auto pos = mtimeEdited.find("-0.12");
    require(pos != std::string::npos, "fixture coefficient marker missing");
    mtimeEdited.replace(pos, 5, "-0.15");
    require(mtimeEdited.size() == sizeEdited.size(),
        "mtime-only edit must preserve file byte size");
    writeFile(xmlFile, mtimeEdited);
    std::filesystem::last_write_time(xmlFile, originalMtime + std::chrono::seconds(2));
    require(std::filesystem::file_size(xmlFile) == sizeEdited.size(),
        "mtime-only edit unexpectedly changed file size on disk");
    require(std::filesystem::last_write_time(xmlFile) != originalMtime,
        "mtime-only edit must advance mtime");

    const uint64_t b5 = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto mtimeReloaded = sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string());
    require(mtimeReloaded != nullptr && mtimeReloaded.get() != sizeReloaded.get() &&
        mtimeReloaded->cacheIdentity() != sizeReloaded->cacheIdentity(),
        "mtime-only change with equal size did not produce updated calibration identity");
    require(sony2fuji::LensCorrectionDatabase::parseCount() - b5 == 1,
        "mtime-only change with equal size should trigger exactly 1 reload");

    const uint64_t b6 = sony2fuji::LensCorrectionDatabase::parseCount();
    const auto cachedAgain = sony2fuji::LensCorrectionDatabase::load(xmlFile.u8string());
    require(cachedAgain != nullptr && cachedAgain.get() == mtimeReloaded.get() &&
        cachedAgain->cacheIdentity() == mtimeReloaded->cacheIdentity(),
        "mtime-only reload result not cached");
    require(sony2fuji::LensCorrectionDatabase::parseCount() - b6 == 0,
        "third load after modification must hit updated cache (0 parses)");
}

void testLazySetLensDatabasePreservesWarmRawWbShortcut(const std::filesystem::path& xmlPath) {
    const auto rawPath = (std::filesystem::u8path(TEST_FIXTURE_DIR) / "bayer-demosaic.dng").u8string();
    const auto xmlStr = xmlPath.u8string();
    sony2fuji_session* session = nullptr;
    require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr, "lazy lens session create");
    auto destroySession = [&]() {
        if (session) {
            sony2fuji_session_destroy(session);
            session = nullptr;
        }
    };
    try {
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        require(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK, "lazy lens gpu off");

        auto makeOptions = [&](uint32_t edge, int interactive) {
            sony2fuji_render_options_v1 opts{};
            opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            opts.struct_size = sizeof(opts);
            opts.input_type = SONY2FUJI_INPUT_RAW;
            opts.input_path = rawPath.c_str();
            opts.intent = SONY2FUJI_INTENT_PREVIEW;
            opts.size_mode = SONY2FUJI_SIZE_NATIVE;
            opts.preview_long_edge = edge;
            opts.interactive_preview = interactive;
            opts.viewport_preview = 1;
            opts.output_target = SONY2FUJI_TARGET_BUFFER;
            opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
            return opts;
        };

        const std::string customWbJson =
            std::string(R"({"schema_version":25,"processing":{"family":"rawlab","version":5,"quality":"standard"},"input":{"path":")") +
            rawPath +
            R"(","type":"raw"},"edits":{"exposure":{"mode":"preview","ev":-0.25,"brightness":1.0},"white_balance":{"mode":"temperature","temperature_kelvin":6100.0,"tint":4.0},"tone":{"contrast":1.0,"saturation":1.0,"highlights":0.0,"shadows":0.0,"s_curve":0.0}}})";
        auto frame1Opts = makeOptions(1000, 0);
        sony2fuji_buffer buf1{};
        require(sony2fuji_session_render(session, &frame1Opts, customWbJson.c_str(), &buf1, nullptr) == SONY2FUJI_STATUS_OK,
            "lazy lens frame 1 custom-WB RAW render failed");
        sony2fuji_release_buffer(&buf1);
        const uint64_t decodesAfterFrame1 = sony2fuji_session_get_raw_decode_count(session);
        require(decodesAfterFrame1 == 1, "frame 1 should decode RAW once");

        float baselineEv = 0.0f, metadataEv = 0.0f;
        require(sony2fuji_session_get_raw_exposure(session, &baselineEv, &metadataEv) == SONY2FUJI_STATUS_OK,
            "frame 1 get_raw_exposure failed");

        // Simulates macOS lazy lensInfo(for:) mounting the default Lensfun DB after frame 1 with lens correction OFF.
        require(sony2fuji_session_set_lens_database(session, xmlStr.c_str()) == SONY2FUJI_STATUS_OK,
            "lazy set_lens_database after frame 1 failed");

        const std::string recipeThumbJson =
            std::string(R"({"schema_version":25,"processing":{"family":"rawlab","version":5,"quality":"standard"},"input":{"path":")") +
            rawPath +
            R"(","type":"raw"},"edits":{"exposure":{"mode":"preview","ev":-0.25,"brightness":1.0},"white_balance":{"mode":"temperature","temperature_kelvin":6100.0,"tint":4.0},"tone":{"contrast":1.0,"saturation":1.0,"highlights":0.0,"shadows":0.0,"s_curve":0.0},"master_recipe":{"active":true,"strength":1.0,"custom_wb":true,"temperature_kelvin":6100.0,"tint":4.0,"uncalibrated_fallback":"error","stacks_base":true,"exposure_delta_ev":0.16,"highlights_delta":0.42,"shadows_delta":0.2,"tint_delta":3.0}}})";
        auto thumbOpts = makeOptions(192, 1);
        sony2fuji_buffer thumbBuf{};
        require(sony2fuji_session_render(session, &thumbOpts, recipeThumbJson.c_str(), &thumbBuf, nullptr) == SONY2FUJI_STATUS_OK,
            "interactive recipe thumbnail render after lazy set_lens_database failed");
        sony2fuji_release_buffer(&thumbBuf);

        float thumbBaseEv = 0.0f, thumbMetaEv = 0.0f;
        require(sony2fuji_session_get_raw_exposure(session, &thumbBaseEv, &thumbMetaEv) == SONY2FUJI_STATUS_OK,
            "get_raw_exposure must remain valid after lazy set_lens_database + interactive WB shortcut render");
        float effTemp = 0.0f, effTint = 0.0f;
        require(sony2fuji_session_get_effective_raw_white_balance(session, &effTemp, &effTint) == SONY2FUJI_STATUS_OK,
            "get_effective_raw_white_balance must remain valid after lazy set_lens_database + interactive WB shortcut");
        require(sony2fuji_session_get_raw_decode_count(session) == decodesAfterFrame1,
            "lazy set_lens_database with lens correction OFF must not force extra RAW decodes");

        // When lens correction IS enabled, replacing the lens DB must still invalidate and keep get_raw_exposure valid.
        const std::string lensOnJson =
            std::string(R"({"schema_version":25,"processing":{"family":"rawlab","version":5,"quality":"standard"},"input":{"path":")") +
            rawPath +
            R"(","type":"raw"},"edits":{"exposure":{"mode":"preview","ev":-0.25,"brightness":1.0},"white_balance":{"mode":"temperature","temperature_kelvin":6100.0,"tint":4.0},"tone":{"contrast":1.0,"saturation":1.0,"highlights":0.0,"shadows":0.0,"s_curve":0.0},"lens_correction":{"distortion":true,"tca":false,"vignetting":false,"auto_crop":false}}})";
        auto lensOpts = makeOptions(1000, 0);
        sony2fuji_buffer lensBuf1{};
        require(sony2fuji_session_render(session, &lensOpts, lensOnJson.c_str(), &lensBuf1, nullptr) == SONY2FUJI_STATUS_OK,
            "lens-enabled render failed");
        sony2fuji_release_buffer(&lensBuf1);
        const uint64_t decodesBeforeLensReload = sony2fuji_session_get_raw_decode_count(session);
        require(sony2fuji_session_set_lens_database(session, xmlStr.c_str()) == SONY2FUJI_STATUS_OK,
            "set_lens_database while lens correction active failed");
        auto lensThumbOpts = makeOptions(1000, 0);
        sony2fuji_buffer lensBuf2{};
        require(sony2fuji_session_render(session, &lensThumbOpts, lensOnJson.c_str(), &lensBuf2, nullptr) == SONY2FUJI_STATUS_OK,
            "render after lens-active DB reload failed");
        sony2fuji_release_buffer(&lensBuf2);
        require(sony2fuji_session_get_raw_exposure(session, &thumbBaseEv, &thumbMetaEv) == SONY2FUJI_STATUS_OK,
            "get_raw_exposure must remain valid after lens-active DB reload");
        const uint64_t decodesAfterLensReload = sony2fuji_session_get_raw_decode_count(session);
        require(decodesAfterLensReload == decodesBeforeLensReload + 1,
            "set_lens_database while lens correction is active must re-decode RAW with updated lens DB (before=" +
                std::to_string(decodesBeforeLensReload) + ", after=" + std::to_string(decodesAfterLensReload) + ")");

        destroySession();
    } catch (...) {
        destroySession();
        throw;
    }
}

}

int main() {
    const auto nonce = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto tempRoot = std::filesystem::temp_directory_path() / ("rawlab-lens-cache-" + nonce);
    try {
        std::filesystem::create_directories(tempRoot);
        const auto singleDir = tempRoot / "single";
        const auto concurrentDir = tempRoot / "concurrent";
        const auto dirDb = tempRoot / "dir-db";
        std::filesystem::create_directories(singleDir);
        std::filesystem::create_directories(concurrentDir);
        std::filesystem::create_directories(dirDb);

        const auto fixtureXml = readFile(std::filesystem::u8path(TEST_FIXTURE_DIR) / "lenses.xml");
        const auto seqXml = singleDir / "lenses.xml";
        const auto concXml = concurrentDir / "lenses.xml";
        const auto dirXml = dirDb / "lenses.xml";
        writeFile(seqXml, fixtureXml);
        writeFile(concXml, fixtureXml);
        writeFile(dirXml, fixtureXml);

        testSequentialTenSessionsExplicitDatabase(seqXml);
        testSequentialTenSessionsDefaultSystemDatabase();
        testConcurrentColdStartAndQueries(concXml, dirDb);
        testInvalidationAndNonPoisoning(tempRoot);
        testLazySetLensDatabasePreservesWarmRawWbShortcut(seqXml);

        std::filesystem::remove_all(tempRoot);
        std::cout << "Lens database process-level cache tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
        std::cerr << "FAIL lens_database_cache: " << error.what() << '\n';
        return 1;
    }
}
