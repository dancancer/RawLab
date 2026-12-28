#include "backends/ai/model_package.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <stdexcept>

using namespace sony2fuji::ai;
using Json = nlohmann::json;
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }

void requireSamePath(const std::string& actualUtf8, const std::filesystem::path& expected,
                     bool expectDirectory, const char* message) {
    const auto actual = std::filesystem::u8path(actualUtf8);
    require(actual.lexically_normal() == expected.lexically_normal(), message);
    std::error_code ec;
    require(std::filesystem::equivalent(actual, expected, ec) && !ec, message);
    require(std::filesystem::exists(actual), message);
    require(expectDirectory ? std::filesystem::is_directory(actual) : std::filesystem::is_regular_file(actual), message);
    require(actual.u8string() == actualUtf8 && std::filesystem::u8path(actual.u8string()) == actual,
            "UTF-8 path round-trip failed");
    require(actual.parent_path().filename().u8string() == expected.parent_path().filename().u8string(),
            "UTF-8 parent directory round-trip failed");
    require(actual.filename().u8string() == expected.filename().u8string(),
            "UTF-8 filename round-trip failed");
}

int main(int argc, char** argv) {
    std::filesystem::path root;
    bool created = false;
    try {
        if (argc < 2 || argc > 3) throw std::runtime_error("requires an empty temporary directory and optional path case");
        root = std::filesystem::u8path(argv[1]);
        // 在程序内构造 Unicode 路径，避免 Windows 的窄字符 argv 先丢失测试字符。
        if (argc == 3) {
            const std::string pathCase = argv[2];
            if (pathCase == "chinese") root += std::filesystem::u8path(u8"-\u4e2d\u6587 \u6a21\u578b");
            else if (pathCase == "supplementary") root += std::filesystem::u8path(u8"-\U0001f4f7 \u6a21\u578b");
            else throw std::runtime_error("unknown path case");
        }
        std::filesystem::remove_all(root);
        if (!std::filesystem::create_directories(root)) throw std::runtime_error("cannot create temporary directory");
        created = true;
        const auto sample = root / "sample";
        { std::ofstream out(sample); }
        require(sha256File(sample.u8string()) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "empty SHA-256");
        { std::ofstream out(sample); out << "abc"; }
        require(sha256File(sample.u8string()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "abc SHA-256");
        { std::ofstream out(sample); for (int i = 0; i < 1000000; ++i) out << 'a'; }
        require(sha256File(sample.u8string()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "streaming SHA-256");
        const std::pair<int, const char*> boundaries[] = {
            {65, "fc518669b6eb4b4dd91827ecacef86689c725bd5bab888fd3b26dbb196eec954"},
            {65535, "11cad04d25d7e2ae2bde1131397c1ee623dcf0731e3e123f278fa192a9d72976"},
            {65536, "6fc179cfd193754e6109ad043f56d146c7e7d7c3623ffceae318266286f58388"},
            {65537, "3123afca912e156e19bcd2055eb92e944cf6e6fdb0eef16d65464342ad1f5a1a"},
            {131079, "9ad4f09f38f496df39bfb69a39cd4543c9b72ce556c5c1ef23d9c6aa15b7d2a9"}
        };
        for (const auto& [size, digest] : boundaries) {
            std::vector<uint8_t> bytes(size);
            for (int i = 0; i < size; ++i) bytes[i] = uint8_t((i * 37 + 11) % 256);
            { std::ofstream out(sample, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
            require(sha256File(sample.u8string()) == digest, "SHA-256 block boundary");
            require(sha256Bytes(bytes.data(), bytes.size()) == digest, "SHA-256 memory block boundary");
        }
        {
            // 应用可能把全局 locale 设成给数字分组的那种，摘要不能跟着变。
            struct Grouped : std::numpunct<char> {
                char do_thousands_sep() const override { return ','; }
                std::string do_grouping() const override { return "\3"; }
            };
            const std::locale previous = std::locale::global(std::locale(std::locale::classic(), new Grouped));
            const std::string digest = sha256Bytes("abc", 3);
            std::locale::global(previous);
            require(digest == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 under a grouping locale");
        }
        Json manifest = {{"format_version", 1}, {"protocol", "rawlab-dualdn-v1"},
            {"model_id", "dualdn-big-restormer-v1"}, {"source_revision", dualdnSourceRevision},
            {"weights_sha256", dualdnWeightsSHA256}, {"tile_size", 640}, {"production_geometry", true},
            {"raw_core", 384}, {"raw_halo", 128}, {"rgb_core", 512}, {"rgb_halo", 64},
            {"packed_order", {"R", "G_top", "G_bottom", "B"}},
            {"input_floor", 1e-8}, {"variance_floor", 1e-7}, {"sigma_semantics", "variance"},
            {"isp", {{"demosaic", "AHD"}, {"gamma", "Rec709"}, {"reference", "D65"}, {"alpha", 0}, {"bgu", false}}}};
        for (const auto* name : {"raw", "isp", "rgb"}) {
            auto file = root / (std::string(name) + ".onnx");
            { std::ofstream out(file); out << "test package integrity"; }
            manifest["graphs"][name] = {{"file", file.filename().u8string()}, {"sha256", sha256File(file.u8string())},
                                          {"bytes", std::filesystem::file_size(file)}};
        }
        auto write = [&] { std::ofstream(root / "manifest.json") << manifest.dump(); };
        write();
        const auto package = loadModelPackage(root.u8string());
        require(package.tileSize == 640 && package.digest.size() == 64, "valid model package rejected");
        requireSamePath(package.paths[0], root / "raw.onnx", false, "ONNX raw path must match semantically and remain UTF-8");
        requireSamePath(package.paths[1], root / "isp.onnx", false, "ONNX isp path must match semantically and remain UTF-8");
        requireSamePath(package.paths[2], root / "rgb.onnx", false, "ONNX rgb path must match semantically and remain UTF-8");
        auto rejects = [&] {
            bool failed = false; try { loadModelPackage(root.u8string()); } catch (const std::exception&) { failed = true; }
            require(failed, "corrupt model package accepted");
        };
        manifest["blind_rgb"] = {{"model_id", "unrecognized-rgb-model"}};
        write(); rejects();
        const auto blindFile = root/"blind_rgb.onnx", licenseFile = root/"Restormer-LICENSE.txt";
        { std::ofstream out(blindFile); out << "RGB model package integrity fixture"; }
        std::filesystem::copy_file(RESTORMER_TEST_LICENSE,licenseFile);
        manifest["blind_rgb"] = {{"model_id","restormer-real-srgb-v1"}, {"protocol","rawlab-scene-rgb-v1"},
            {"source_revision",restormerSourceRevision}, {"weights_sha256",restormerWeightsSHA256},
            {"tile_size",640}, {"core",512}, {"halo",64}, {"input","encoded_rgb"}, {"output","denoised_rgb"},
            {"file","blind_rgb.onnx"}, {"bytes",std::filesystem::file_size(blindFile)}, {"sha256",sha256File(blindFile.u8string())},
            {"license_file","Restormer-LICENSE.txt"}, {"license_sha256",restormerLicenseSHA256}};
        write();
        requireSamePath(loadModelPackage(root.u8string()).blindRGBPath, blindFile, false, "valid scene RGB package rejected");
        manifest["blind_rgb"]["sha256"] = std::string(64,'a'); write(); rejects();
        manifest["blind_rgb"]["sha256"] = sha256File(blindFile.u8string());
        manifest["blind_rgb"]["weights_sha256"] = std::string(64,'b'); write(); rejects();
        manifest["blind_rgb"]["weights_sha256"] = restormerWeightsSHA256;
        { std::ofstream out(licenseFile,std::ios::app); out << "changed"; }
        write(); rejects();
        std::filesystem::copy_file(RESTORMER_TEST_LICENSE,licenseFile,std::filesystem::copy_options::overwrite_existing);
        std::filesystem::create_directories(root/"blind_rgb.mlmodelc");
        const auto nativeRGB = root/"blind_rgb.mlmodelc/model.mil";
        { std::ofstream out(nativeRGB); out << "native RGB fixture"; }
        manifest["blind_rgb"]["coreml"] = {{"directory","blind_rgb.mlmodelc"}, {"precision","float32"},
            {"files",Json::array({{{"path","model.mil"}, {"bytes",std::filesystem::file_size(nativeRGB)}, {"sha256",sha256File(nativeRGB.u8string())}}})}};
        write();
        requireSamePath(loadModelPackage(root.u8string()).blindRGBCoreMLPath, root / "blind_rgb.mlmodelc", true,
                        "scene RGB native path must remain UTF-8");
        manifest["blind_rgb"]["coreml"]["files"][0]["path"] = "../sample"; write(); rejects();
        manifest["blind_rgb"]["coreml"]["files"][0]["path"] = "model.mil";
        const auto blindManifest = manifest["blind_rgb"];
        manifest.erase("blind_rgb");
        manifest["graphs"]["raw"]["file"] = "../sample"; write(); rejects();
        manifest["graphs"]["raw"]["file"] = "raw.onnx";
        manifest["tile_size"] = 64; write(); rejects();
        manifest["tile_size"] = 640; manifest["sigma_semantics"] = "standard deviation"; write(); rejects();
        manifest["sigma_semantics"] = "variance"; write();
        require(package.coreMLPaths[0].empty() && package.coreMLPaths[1].empty(), "legacy package acquired native models");
        manifest["coreml"] = {{"format", "mlmodelc"}, {"precision", "float32"}};
        for (const auto* name : {"raw", "rgb"}) {
            const auto directory = std::string(name) + ".mlmodelc";
            std::filesystem::create_directories(root / directory / "weights");
            const auto file = root / directory / "weights/weight.bin";
            { std::ofstream out(file); out << "native model fixture"; }
            manifest["coreml"][name] = {{"directory", directory}, {"files", Json::array({
                {{"path", "weights/weight.bin"}, {"sha256", sha256File(file.u8string())}, {"bytes", std::filesystem::file_size(file)}}
            })}};
        }
        write();
        const auto native = loadModelPackage(root.u8string());
        requireSamePath(native.coreMLPaths[0], root / "raw.mlmodelc", true, "native raw model path must remain UTF-8");
        requireSamePath(native.coreMLPaths[1], root / "rgb.mlmodelc", true, "native rgb model path must remain UTF-8");
        manifest["blind_rgb"] = blindManifest; write();
        require(!loadModelPackage(root.u8string()).blindRGBCoreMLPath.empty(),"combined native model bundle rejected");
        const auto nativeManifest = manifest["coreml"];
        manifest.erase("coreml"); manifest["blind_rgb"].erase("coreml"); write();
        const auto windows = loadModelPackage(root.u8string());
        require(windows.coreMLPaths[0].empty() && windows.blindRGBCoreMLPath.empty() && !windows.blindRGBPath.empty(),
                "removing Apple manifest fields broke portable RGB package");
        manifest["coreml"] = nativeManifest;
        manifest["coreml"]["precision"] = "float16"; write(); rejects();
        manifest["coreml"]["precision"] = "float32";
        manifest["coreml"]["raw"]["files"][0]["path"] = "../sample"; write(); rejects();
        manifest["coreml"]["raw"]["files"][0]["path"] = "weights/weight.bin"; write();
        { std::ofstream out(root / "raw.mlmodelc/extra.bin"); out << "untracked"; }
        rejects(); std::filesystem::remove(root / "raw.mlmodelc/extra.bin");
        { std::ofstream out(root / "raw.mlmodelc/weights/weight.bin", std::ios::app); out << "corrupt"; }
        rejects();
        manifest.erase("coreml"); write();
        { std::ofstream out(root / "raw.onnx", std::ios::app); out << "corrupt"; }
        rejects();
        {
            { std::ofstream out(root / "raw.onnx"); out << "test package integrity"; }
            write();
            const auto first = loadModelPackage(root.u8string());
            const auto validations = modelPackageValidationCount();
            const auto second = loadModelPackage(root.u8string());
            require(modelPackageValidationCount() == validations, "second model package load re-hashed the full model set");
            require(second.digest == first.digest && second.paths == first.paths &&
                    second.blindRGBPath == first.blindRGBPath && second.blindRGBCoreMLPath == first.blindRGBCoreMLPath,
                    "cached package must equal the validated package");
            { std::ofstream out(root / "raw.onnx", std::ios::app); out << 'x'; }
            bool failed = false;
            try { loadModelPackage(root.u8string()); } catch (const std::exception&) { failed = true; }
            require(failed, "tampered model package served from stale cache");
            require(modelPackageValidationCount() == validations + 1, "changed package directory did not trigger revalidation");
            { std::ofstream out(root / "raw.onnx"); out << "test package integrity"; }
            require(loadModelPackage(root.u8string()).digest == first.digest, "restored package rejected after revalidation");
            require(modelPackageValidationCount() == validations + 2, "restored package did not run exactly one fresh validation");
            {
              const auto file = root / "raw.onnx";
              const auto saved = std::filesystem::last_write_time(file);
              { std::ofstream out(file); out << "TEST PACKAGE INTEGRITY"; }
              std::filesystem::last_write_time(file, saved);
              bool failed = false;
              try { loadModelPackage(root.u8string()); } catch (const std::exception&) { failed = true; }
              require(failed, "same-size same-mtime overwrite served from stale cache");
              require(modelPackageValidationCount() == validations + 3, "same-size overwrite did not trigger revalidation");
              { std::ofstream out(file); out << "test package integrity"; }
              std::filesystem::last_write_time(file, saved);
              require(loadModelPackage(root.u8string()).digest == first.digest, "restored package rejected after same-mtime overwrite");
            }
        }
        {
            const auto v2Root = root / "v2-pkg";
            std::filesystem::create_directories(v2Root);
            auto writeDummy = [&](const std::string& name, const std::string& content) {
                std::ofstream out(v2Root / name, std::ios::binary);
                out << content;
                return sha256Bytes(content.data(), content.size());
            };
            const auto cbSha = writeDummy("ansel_coarse_bayer.onnx", "v2-cb");
            const auto cxSha = writeDummy("ansel_coarse_xtrans.onnx", "v2-cx");
            const auto fineSha = writeDummy("ansel_fine.onnx", "v2-fine");
            const auto rawSha = writeDummy("raw.onnx", "v2-raw");
            const auto blindSha = writeDummy("blind_rgb.onnx", "v2-blind");
            const char* envModelDir = std::getenv("RAWLAB_DUALDN_MODEL_DIR");
            const std::filesystem::path realV2 = envModelDir ? std::filesystem::u8path(envModelDir) : std::filesystem::path();
            if (!realV2.empty() &&
                std::filesystem::exists(realV2 / "Ansel-LICENSE.txt") &&
                std::filesystem::exists(realV2 / "DualDn-LICENSE.txt") &&
                std::filesystem::exists(realV2 / "NAFNet-LICENSE.txt")) {
                std::filesystem::copy_file(realV2 / "Ansel-LICENSE.txt", v2Root / "Ansel-LICENSE.txt");
                std::filesystem::copy_file(realV2 / "DualDn-LICENSE.txt", v2Root / "DualDn-LICENSE.txt");
                std::filesystem::copy_file(realV2 / "NAFNet-LICENSE.txt", v2Root / "NAFNet-LICENSE.txt");
                nlohmann::json v2 = {
                    {"format_version", 2},
                    {"protocol", "rawlab-ai-denoise-v2"},
                    {"model_id", "rawlab-scheme1-v2"},
                    {"ansel", {
                        {"model_id", "ansel-msunet-large-v1"},
                        {"source_revision", anselSourceRevision},
                        {"weights_sha256", anselWeightsSHA256},
                        {"license_file", "Ansel-LICENSE.txt"},
                        {"license_sha256", anselLicenseSHA256},
                        {"tile_size", 480}, {"core", 384}, {"halo", 48}, {"bayer_bin", 4}, {"xtrans_bin", 6},
                        {"coarse_bayer_size", 120}, {"coarse_xtrans_size", 80}, {"sigma_scale", 1.0},
                        {"fuse_scales", {16, 32, 64}},
                        {"onnx", {
                            {"coarse_bayer", {{"file", "ansel_coarse_bayer.onnx"}, {"bytes", 5}, {"sha256", cbSha}}},
                            {"coarse_xtrans", {{"file", "ansel_coarse_xtrans.onnx"}, {"bytes", 5}, {"sha256", cxSha}}},
                            {"fine", {{"file", "ansel_fine.onnx"}, {"bytes", 7}, {"sha256", fineSha}}}
                        }}
                    }},
                    {"dualdn_raw", {
                        {"model_id", "dualdn-big-raw-only-v2"},
                        {"source_revision", dualdnSourceRevision},
                        {"weights_sha256", dualdnWeightsSHA256},
                        {"license_file", "DualDn-LICENSE.txt"},
                        {"license_sha256", dualdnLicenseSHA256},
                        {"tile_size", 320}, {"core", 256}, {"halo", 32},
                        {"packed_order", {"R", "G_top", "G_bottom", "B"}},
                        {"input_floor", 1e-8}, {"variance_floor", 1e-7}, {"sigma_semantics", "variance"},
                        {"onnx", {{"file", "raw.onnx"}, {"bytes", 6}, {"sha256", rawSha}}}
                    }},
                    {"blind_rgb", {
                        {"model_id", "nafnet-sidd-w32-v2"},
                        {"protocol", "rawlab-scene-rgb-v2"},
                        {"weights_sha256", nafnetWeightsSHA256},
                        {"license_file", "NAFNet-LICENSE.txt"},
                        {"license_sha256", nafnetLicenseSHA256},
                        {"tile_size", 512}, {"core", 448}, {"halo", 32},
                        {"input", "encoded_rgb"}, {"output", "denoised_rgb"},
                        {"onnx", {{"file", "blind_rgb.onnx"}, {"bytes", 8}, {"sha256", blindSha}}}
                    }}
                };
                std::ofstream(v2Root / "manifest.json") << v2.dump(2);
                const auto loadedV2 = loadModelPackage(v2Root.u8string());
                require(loadedV2.isV2() && loadedV2.hasAnsel() && loadedV2.hasDualDnRaw(), "valid v2 package not recognized");
                require(loadedV2.anselTileSize == 480 && loadedV2.rawTileSize == 320 && loadedV2.blindRGBTileSize == 512, "v2 tile sizes mismatch");
                { std::ofstream out(v2Root / "ansel_fine.onnx", std::ios::app); out << "tamper"; }
                bool v2Failed = false;
                try { loadModelPackage(v2Root.u8string()); } catch (const std::exception&) { v2Failed = true; }
                require(v2Failed, "tampered v2 ansel_fine.onnx accepted");
            }
        }
        std::filesystem::remove_all(root);
        if (argc == 3 && std::string(argv[2]) == "chinese") {
            const char* modelDir = std::getenv("RAWLAB_DUALDN_MODEL_DIR");
            if (!modelDir || !*modelDir || !std::filesystem::exists(std::filesystem::u8path(modelDir))) {
                std::cout << "SKIP dualdn_package_chinese_onnx_session: supply RAWLAB_DUALDN_MODEL_DIR with a real DualDn model package to test loading and opening an ONNX session under a Chinese directory\n";
            }
        }
        std::cout << "PASS SHA-256 and DualDn package integrity/protocol\n";
        return 0;
    } catch (const std::exception& error) {
        if (created) { std::error_code ignored; std::filesystem::remove_all(root, ignored); }
        std::cerr << error.what() << '\n'; return 1;
    }
}
