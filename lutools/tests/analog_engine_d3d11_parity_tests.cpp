#include "analog_engine.h"
#include "analog_engine_entry.h"
#include "export_gate.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "backends/gpu/d3d11/d3d11_photo.h"
#include "analog_synthetic_assets.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

sony2fuji::ImageData makeHighDrScene(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
        for (int x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            float r = 0.02f + 0.75f * u;
            float g = 0.03f + 0.55f * (1.0f - v);
            float b = 0.02f + 0.45f * u * v;
            const float dx1 = (u - 0.30f);
            const float dy1 = (v - 0.25f);
            if (dx1 * dx1 + dy1 * dy1 < 0.0025f) {
                r = 12.0f; g = 8.5f; b = 3.2f;
            }
            const float dx2 = (u - 0.75f);
            const float dy2 = (v - 0.65f);
            if (dx2 * dx2 + dy2 * dy2 < 0.0018f) {
                r = 4.0f; g = 9.0f; b = 11.0f;
            }
            img.at(x, y) = {r, g, b};
        }
    }
    return img;
}

double computeMae(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    if (a.width != b.width || a.height != b.height || a.pixels.empty()) return 1.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        sum += std::abs(a.pixels[i].r - b.pixels[i].r);
        sum += std::abs(a.pixels[i].g - b.pixels[i].g);
        sum += std::abs(a.pixels[i].b - b.pixels[i].b);
    }
    return sum / (static_cast<double>(a.pixels.size()) * 3.0);
}

sony2fuji::ImageData runCpu(const sony2fuji::ImageData& src, sony2fuji::RenderParams params) {
    sony2fuji::ImageData out = src;
    sony2fuji::CpuStagePass pass{};
    pass.analysisWidth = src.width;
    pass.analysisHeight = src.height;
    const auto st = sony2fuji::runCpuStageChain(out, params, pass);
    check(st == sony2fuji::RenderStatus::Ok, "CPU stage chain succeeded");
    return out;
}

} // namespace

int main() {
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    uint32_t caps = 0;
    check(sony2fuji_analog_available(&caps) == 1, "provider available");
    check((caps & RAWLAB_ANALOG_CAP_D3D11) != 0u, "D3D11 capability advertised");

    rawlab_analog_v1 provider{};
    check(rawlab_analog_get_provider_v1(&provider) == RAWLAB_ANALOG_OK, "get_provider_v1 ok");

    sony2fuji::D3D11PhotoRenderer renderer;
    const auto scene = makeHighDrScene(256, 192);
    bool hasHardwareD3d11 = false;
    {
        sony2fuji::ImageData tiny(16, 16);
        for (auto& px : tiny.pixels) px = {0.18f, 0.18f, 0.18f};
        sony2fuji::RenderParams probeP{};
        probeP.intent = sony2fuji::RenderIntent::Preview;
        sony2fuji::ImageData probeOut;
        const auto probeOutcome = renderer.renderWithOutcome(
            tiny, sony2fuji::ColorSpace::sRGB, probeP, 16, 16, 0, probeOut);
        hasHardwareD3d11 = probeOutcome.succeeded();
    }

    if (hasHardwareD3d11) {
    // 1. Diffusion-only CPU vs D3D11 parity + flat-gray energy conservation.
    {
        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Preview;
        params.analog.diffusionPresent = true;
        params.analog.diffusionEnabled = true;
        params.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Light","intensity":1.2,"focal_mm":50,"edge_mode":"mirrored","highlight_boost_ev":1.0,"highlight_recovery":{"enabled":true,"radius":6,"saturation":1.5,"clip_start":1.0}})";

        const auto outCpu = runCpu(scene, params);
        sony2fuji::ImageData outGpu;
        const auto outcome = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, outGpu);
        check(outcome.succeeded(), "Diffusion D3D11 render succeeded: " + outcome.message);

        const double mae = computeMae(outCpu, outGpu);
        std::cout << "Diffusion CPU vs D3D11 MAE = " << mae << "\n";
        check(mae < 0.004, "Diffusion CPU vs D3D11 MAE < 0.004");

        sony2fuji::ImageData flat(128, 128);
        for (auto& px : flat.pixels) px = {0.18f, 0.18f, 0.18f};
        sony2fuji::RenderParams baseP{}, diffP{};
        baseP.intent = sony2fuji::RenderIntent::Preview;
        diffP.intent = sony2fuji::RenderIntent::Preview;
        diffP.analog.diffusionPresent = true;
        diffP.analog.diffusionEnabled = true;
        diffP.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Medium","intensity":1.0,"focal_mm":50,"edge_mode":"mirrored"})";

        sony2fuji::ImageData baseOut, diffOut;
        check(renderer.renderWithOutcome(flat, sony2fuji::ColorSpace::sRGB, baseP, 128, 128, 0, baseOut).succeeded(), "flat base d3d11 ok");
        check(renderer.renderWithOutcome(flat, sony2fuji::ColorSpace::sRGB, diffP, 128, 128, 0, diffOut).succeeded(), "flat diff d3d11 ok");
        const double drift = computeMae(baseOut, diffOut);
        std::cout << "Flat-gray D3D11 diffusion energy drift = " << drift << "\n";
        check(drift < 0.002, "Flat-gray D3D11 diffusion energy drift < 0.002");
    }

    // 2. Full Analog (Diffusion + Film + Halation + 3-way PCG3D Grain + Lab + Acutance + Print) CPU vs D3D11 parity!
    {
        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Preview;
        params.analog.diffusionPresent = true;
        params.analog.diffusionEnabled = true;
        params.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide","intensity":1.0,"focal_mm":35})";
        params.analog.filmPresent = true;
        params.analog.filmEnabled = true;
        params.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"Synthetic Alt Print","format":"35mm","strength":0.85,"exposure_ev":0.25,"halation":{"enabled":true,"amount":0.7,"threshold_ev":1.2,"radius_scale":1.0,"amber_ratio":0.28},"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":777},"lab":{"vibrance":0.3,"density":0.2,"separation":-0.15},"acutance":{"enabled":true,"amount":0.35,"radius":1.5,"ringing":0.25}})";

        const auto outCpu = runCpu(scene, params);
        sony2fuji::ImageData outGpu;
        const auto outcome = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, outGpu);
        check(outcome.succeeded(), "Full Analog D3D11 render succeeded: " + outcome.message);

        const double mae = computeMae(outCpu, outGpu);
        std::cout << "Full Analog (Diff+Hal+Grain+Lab+Acutance+Print) CPU vs D3D11 MAE = " << mae << "\n";
        check(mae < 0.004, "Full Analog CPU vs D3D11 MAE < 0.004");

        // trim_memory followed by re-render must stay identical.
        sony2fuji_analog_trim_memory();
        sony2fuji::ImageData outGpuAfterTrim;
        const auto outcome2 = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, outGpuAfterTrim);
        check(outcome2.succeeded(), "D3D11 render after trim_memory ok");
        check(computeMae(outGpu, outGpuAfterTrim) < 1e-5, "D3D11 output after trim_memory is deterministic");
    }

    // 3. Export gate on D3D11 GPU must return GpuFailureKind::LicenseRequired.
    {
        if (provider.set_max_unlocked_major) {
            provider.set_max_unlocked_major(provider.context, 1);
        }
        sony2fuji::RenderParams gatedP{};
        gatedP.intent = sony2fuji::RenderIntent::Final;
        gatedP.analog.filmPresent = true;
        gatedP.analog.filmEnabled = true;
        gatedP.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 800","print_profile":"auto","format":"35mm","strength":1.0})";

        sony2fuji::ImageData dst;
        const auto outcome = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, gatedP,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, dst);
        check(!outcome.succeeded() && outcome.failure == sony2fuji::GpuFailureKind::LicenseRequired,
              "D3D11 gated Export returns GpuFailureKind::LicenseRequired");
        if (provider.set_max_unlocked_major) {
            provider.set_max_unlocked_major(provider.context, rawlab::analog::kAllMajorsUnlocked);
        }
    }
    } else {
        std::cout << "INFO: No hardware D3D11 GPU adapter; verifying HLSL cs_5_0 compute parity via D3D_DRIVER_TYPE_WARP\n";
    }

    // 4. Direct D3D11 guards & compute parity (Hardware if present, else D3D_DRIVER_TYPE_WARP).
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        const D3D_FEATURE_LEVEL flReq = D3D_FEATURE_LEVEL_11_0;
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &flReq, 1,
            D3D11_SDK_VERSION, &dev, nullptr, &ctx);
        if (FAILED(hr) || !dev || !ctx) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &flReq, 1,
                D3D11_SDK_VERSION, &dev, nullptr, &ctx);
        }
        check(SUCCEEDED(hr) && dev && ctx, "direct D3D11 device created (Hardware or WARP)");
        if (SUCCEEDED(hr) && dev && ctx) {
            const int w = 16, h = 16;
            const size_t n = static_cast<size_t>(w * h);
            std::vector<float> lin(n * 3u);
            std::vector<float> poisoned(n * 3u, -99.0f);
            for (size_t i = 0; i < n; ++i) {
                lin[i * 3 + 0] = 0.12f + 0.002f * static_cast<float>(i % 16);
                lin[i * 3 + 1] = 0.25f;
                lin[i * 3 + 2] = 0.60f;
            }
            auto makeStructBuf = [&](const float* initData, ComPtr<ID3D11Buffer>& buf,
                                     ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>& uav) {
                D3D11_BUFFER_DESC bd{};
                bd.ByteWidth = static_cast<UINT>(n * 3u * sizeof(float));
                bd.Usage = D3D11_USAGE_DEFAULT;
                bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                bd.StructureByteStride = 12;
                D3D11_SUBRESOURCE_DATA sd{initData, 0, 0};
                check(SUCCEEDED(dev->CreateBuffer(&bd, &sd, &buf)), "create structured buffer");
                D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
                srvd.Format = DXGI_FORMAT_UNKNOWN;
                srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                srvd.Buffer.NumElements = static_cast<UINT>(n);
                check(SUCCEEDED(dev->CreateShaderResourceView(buf.Get(), &srvd, &srv)), "create SRV");
                D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
                uavd.Format = DXGI_FORMAT_UNKNOWN;
                uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                uavd.Buffer.NumElements = static_cast<UINT>(n);
                check(SUCCEEDED(dev->CreateUnorderedAccessView(buf.Get(), &uavd, &uav)), "create UAV");
            };
            ComPtr<ID3D11Buffer> inBuf, outBuf, stageBuf;
            ComPtr<ID3D11ShaderResourceView> inSrv, outSrv;
            ComPtr<ID3D11UnorderedAccessView> inUav, outUav;
            makeStructBuf(lin.data(), inBuf, inSrv, inUav);
            makeStructBuf(poisoned.data(), outBuf, outSrv, outUav);

            D3D11_BUFFER_DESC stDesc{};
            stDesc.ByteWidth = static_cast<UINT>(n * 3u * sizeof(float));
            stDesc.Usage = D3D11_USAGE_STAGING;
            stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(SUCCEEDED(dev->CreateBuffer(&stDesc, nullptr, &stageBuf)), "create staging buffer");

            rawlab_analog_d3d11_view_v1 view{};
            view.struct_size = sizeof(view);
            view.d3d_device = dev.Get();
            view.d3d_context = ctx.Get();
            view.linear_in_srv = inSrv.Get();
            view.linear_in_uav = inUav.Get();
            view.output_uav = outUav.Get();
            view.width = 20000;
            view.height = 4;

            rawlab_analog_diffusion_exec_v1 diffEx{};
            diffEx.struct_size = sizeof(diffEx);
            diffEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            diffEx.params_json = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Light","intensity":1.0})";
            check(rawlab::analog::runDiffusionD3d11Impl(&view, &diffEx) == RAWLAB_ANALOG_UNAVAILABLE,
                  "D3D11 diffusion returns UNAVAILABLE when width > 16384");

            rawlab_analog_film_exec_v1 filmEx{};
            filmEx.struct_size = sizeof(filmEx);
            filmEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            filmEx.params_json = R"({"enabled":true,"stock":"Synthetic Neg 160","strength":1.0})";
            check(rawlab::analog::runFilmD3d11Impl(&view, &filmEx) == RAWLAB_ANALOG_UNAVAILABLE,
                  "D3D11 film returns UNAVAILABLE when width > 16384");

            // Disabled film writes exact neutral display over poisoned output buffer
            view.width = w;
            view.height = h;
            for (uint32_t isDisp : {0u, 1u}) {
                ctx->UpdateSubresource(outBuf.Get(), 0, nullptr, poisoned.data(), 0, 0);
                rawlab_analog_film_exec_v1 disEx{};
                disEx.struct_size = sizeof(disEx);
                disEx.purpose = RAWLAB_ANALOG_PURPOSE_EXPORT;
                disEx.is_display_input = isDisp;
                disEx.params_json = R"({"enabled":false})";
                check(rawlab::analog::runFilmD3d11Impl(&view, &disEx) == RAWLAB_ANALOG_OK,
                      "D3D11 film enabled=false succeeds");
                ctx->CopyResource(stageBuf.Get(), outBuf.Get());
                D3D11_MAPPED_SUBRESOURCE mapped{};
                check(SUCCEEDED(ctx->Map(stageBuf.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "map staging buffer");
                std::vector<float> gpuOut(n * 3u);
                if (mapped.pData) {
                    std::memcpy(gpuOut.data(), mapped.pData, n * 3u * sizeof(float));
                    ctx->Unmap(stageBuf.Get(), 0);
                }

                std::vector<float> cpuOut(n * 3u, -99.0f);
                rawlab_analog_linear_view_v1 cpuIn{}, cpuOutV{};
                cpuIn.struct_size = sizeof(cpuIn);
                cpuIn.rgb = lin.data();
                cpuIn.width = w;
                cpuIn.height = h;
                cpuOutV = cpuIn;
                cpuOutV.rgb = cpuOut.data();
                check(rawlab::analog::runFilmCpuImpl(&cpuIn, &cpuOutV, &disEx) == RAWLAB_ANALOG_OK,
                      "CPU film enabled=false reference succeeds");
                double maxDiff = 0.0;
                for (size_t i = 0; i < n * 3u; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(static_cast<double>(gpuOut[i] - cpuOut[i])));
                }
                check(maxDiff < 1e-4, "D3D11 film enabled=false matches CPU neutral display (maxDiff=" + std::to_string(maxDiff) + ")");
            }

            // Per-device release before destroying device
            check(provider.release_gpu_device != nullptr, "provider has release_gpu_device");
            check(rawlab::analog::d3d11AnalogCachedDevice() == dev.Get(), "D3D11 cache is bound to the direct device");
            if (provider.release_gpu_device) {
                int foreignDevice = 0;
                provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_D3D11, &foreignDevice);
                provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_GLES, dev.Get());
                check(rawlab::analog::d3d11AnalogCachedDevice() == dev.Get(),
                      "releasing another device or another backend keeps the D3D11 cache");
                provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_D3D11, dev.Get());
            }
            check(rawlab::analog::d3d11AnalogCachedDevice() == nullptr, "releasing the device drops the D3D11 cache");
            check(rawlab::analog::runFilmD3d11Impl(&view, &filmEx) == RAWLAB_ANALOG_OK,
                  "D3D11 film succeeds after release_gpu_device");
            check(rawlab::analog::d3d11AnalogCachedDevice() == dev.Get(), "D3D11 cache is rebuilt after release");

            // A4 Full Analog + Grain Curve Parity + A3 Physical Negative Scan Parity via direct D3D11 compute
            auto runDirectParityImg = [&](const char* label, const sony2fuji::ImageData& img, const char* filmJson,
                                          bool verifyAchromatic, std::vector<float>* outGpuRgb = nullptr) {
                const int pw = img.width, ph = img.height;
                const size_t pn = static_cast<size_t>(pw * ph);
                std::vector<float> pIn(pn * 3u);
                for (size_t i = 0; i < pn; ++i) {
                    pIn[i * 3 + 0] = img.pixels[i].r;
                    pIn[i * 3 + 1] = img.pixels[i].g;
                    pIn[i * 3 + 2] = img.pixels[i].b;
                }
                ComPtr<ID3D11Buffer> pInBuf, pOutBuf, pStageBuf;
                ComPtr<ID3D11ShaderResourceView> pInSrv, pOutSrv;
                ComPtr<ID3D11UnorderedAccessView> pInUav, pOutUav;
                auto makeSB = [&](const float* data, ComPtr<ID3D11Buffer>& buf,
                                  ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>& uav) {
                    D3D11_BUFFER_DESC bd{};
                    bd.ByteWidth = static_cast<UINT>(pn * 3u * sizeof(float));
                    bd.Usage = D3D11_USAGE_DEFAULT;
                    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    bd.StructureByteStride = 12;
                    D3D11_SUBRESOURCE_DATA sd{data, 0, 0};
                    check(SUCCEEDED(dev->CreateBuffer(&bd, data ? &sd : nullptr, &buf)), "create parity SB");
                    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
                    srvd.Format = DXGI_FORMAT_UNKNOWN;
                    srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                    srvd.Buffer.NumElements = static_cast<UINT>(pn);
                    check(SUCCEEDED(dev->CreateShaderResourceView(buf.Get(), &srvd, &srv)), "create parity SRV");
                    D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
                    uavd.Format = DXGI_FORMAT_UNKNOWN;
                    uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                    uavd.Buffer.NumElements = static_cast<UINT>(pn);
                    check(SUCCEEDED(dev->CreateUnorderedAccessView(buf.Get(), &uavd, &uav)), "create parity UAV");
                };
                makeSB(pIn.data(), pInBuf, pInSrv, pInUav);
                makeSB(nullptr, pOutBuf, pOutSrv, pOutUav);
                D3D11_BUFFER_DESC sdDesc{};
                sdDesc.ByteWidth = static_cast<UINT>(pn * 3u * sizeof(float));
                sdDesc.Usage = D3D11_USAGE_STAGING;
                sdDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                check(SUCCEEDED(dev->CreateBuffer(&sdDesc, nullptr, &pStageBuf)), "create parity staging");

                rawlab_analog_d3d11_view_v1 pv{};
                pv.struct_size = sizeof(pv);
                pv.d3d_device = dev.Get();
                pv.d3d_context = ctx.Get();
                pv.linear_in_srv = pInSrv.Get();
                pv.linear_in_uav = pInUav.Get();
                pv.output_uav = pOutUav.Get();
                pv.width = pw;
                pv.height = ph;

                rawlab_analog_film_exec_v1 fx{};
                fx.struct_size = sizeof(fx);
                fx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
                fx.params_json = filmJson;
                fx.strength_override = -1.0f;
                check(rawlab::analog::runFilmD3d11Impl(&pv, &fx) == RAWLAB_ANALOG_OK, std::string(label) + " D3D11 ok");

                ctx->CopyResource(pStageBuf.Get(), pOutBuf.Get());
                D3D11_MAPPED_SUBRESOURCE pm{};
                check(SUCCEEDED(ctx->Map(pStageBuf.Get(), 0, D3D11_MAP_READ, 0, &pm)), "direct parity map");
                std::vector<float> pGpu(pn * 3u);
                if (pm.pData) {
                    std::memcpy(pGpu.data(), pm.pData, pn * 3u * sizeof(float));
                    ctx->Unmap(pStageBuf.Get(), 0);
                }

                std::vector<float> pCpu(pn * 3u);
                rawlab_analog_linear_view_v1 cvIn{};
                cvIn.struct_size = sizeof(cvIn);
                cvIn.rgb = pIn.data();
                cvIn.width = pw;
                cvIn.height = ph;
                rawlab_analog_linear_view_v1 cvOut = cvIn;
                cvOut.rgb = pCpu.data();
                check(rawlab::analog::runFilmCpuImpl(&cvIn, &cvOut, &fx) == RAWLAB_ANALOG_OK, std::string(label) + " CPU ok");

                double sum = 0.0;
                double maxChDiff = 0.0;
                for (size_t i = 0; i < pn; ++i) {
                    const float r = pGpu[i * 3 + 0], g = pGpu[i * 3 + 1], b = pGpu[i * 3 + 2];
                    sum += std::abs(static_cast<double>(r - pCpu[i * 3 + 0]));
                    sum += std::abs(static_cast<double>(g - pCpu[i * 3 + 1]));
                    sum += std::abs(static_cast<double>(b - pCpu[i * 3 + 2]));
                    maxChDiff = std::max(maxChDiff, static_cast<double>(std::max({std::abs(r - g), std::abs(g - b), std::abs(r - b)})));
                }
                const double pMae = sum / static_cast<double>(pn * 3u);
                std::cout << label << " CPU vs D3D11 MAE = " << pMae << "\n";
                check(pMae < 0.004, std::string(label) + " CPU vs D3D11 MAE < 0.004");
                if (verifyAchromatic) {
                    check(maxChDiff < 1e-4, std::string(label) + " D3D11 B&W remains strictly achromatic");
                }
                if (outGpuRgb) {
                    *outGpuRgb = std::move(pGpu);
                }
            };
            auto runDirectParity = [&](const char* label, const char* filmJson, bool verifyAchromatic) {
                runDirectParityImg(label, scene, filmJson, verifyAchromatic);
            };

            runDirectParity("Direct D3D11 A4 Color Neg 35mm",
                R"({"enabled":true,"stock":"Synthetic Neg 400","format":"35mm","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
                false);
            runDirectParity("Direct D3D11 A4 Color Neg 4x5",
                R"({"enabled":true,"stock":"Synthetic Neg 400","format":"4x5","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
                false);
            runDirectParity("Direct D3D11 A4 B&W Achromatic",
                R"({"enabled":true,"stock":"Synthetic BW 400","format":"35mm","strength":1.0,"grain":{"enabled":true,"amount":1.2,"exposure_coupling":1.0,"seed":2026}})",
                true);
            runDirectParity("Direct D3D11 A4 Reversal",
                R"({"enabled":true,"stock":"Synthetic Slide 100","format":"35mm","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
                false);

            // A3 Negative Scan direct D3D11 vs CPU parity: RealDye 400 neutral ramp, meadow/night Auto-WB, controls, fallback & B&W
            {
                auto meanRgbBox = [](const std::vector<float>& buf, int w, int x0, int x1, int y0, int y1) {
                    double sr = 0.0, sg = 0.0, sb = 0.0;
                    int cnt = 0;
                    for (int y = y0; y < y1; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            const size_t i = (static_cast<size_t>(y) * w + x) * 3u;
                            sr += buf[i + 0]; sg += buf[i + 1]; sb += buf[i + 2];
                            ++cnt;
                        }
                    }
                    const double inv = 1.0 / static_cast<double>(std::max(1, cnt));
                    return std::array<double, 3>{sr * inv, sg * inv, sb * inv};
                };

                const float rampVals[8] = {0.0f, 0.004f, 0.02f, 0.04f, 0.09f, 0.18f, 0.55f, 0.90f};
                sony2fuji::ImageData ramp(256, 128);
                for (int y = 0; y < 128; ++y) {
                    for (int x = 0; x < 256; ++x) {
                        const float v = rampVals[std::min(7, x / 32)];
                        ramp.at(x, y) = {v, v, v};
                    }
                }
                std::vector<float> rampGpu;
                runDirectParityImg("Direct D3D11 A3 RealDye 400 Neutral Ramp", ramp,
                    R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{}})",
                    false, &rampGpu);
                const auto blkM = meanRgbBox(rampGpu, 256, 4, 28, 16, 112);
                const auto midM = meanRgbBox(rampGpu, 256, 5 * 32 + 4, 6 * 32 - 4, 16, 112);
                check(std::max({blkM[0], blkM[1], blkM[2]}) < 0.015, "D3D11 A3 RealDye 400 pure black has zero maroon lift");
                check(std::max({midM[0], midM[1], midM[2]}) - std::min({midM[0], midM[1], midM[2]}) < 0.040,
                      "D3D11 A3 RealDye 400 18% mid-gray stays neutral");

                sony2fuji::ImageData meadow(128, 128);
                for (int y = 0; y < 128; ++y) {
                    for (int x = 0; x < 128; ++x) {
                        if (y < 26) meadow.at(x, y) = {0.48f, 0.50f, 0.53f};
                        else meadow.at(x, y) = {0.145f, 0.195f, 0.055f};
                    }
                }
                std::vector<float> meadowGpu;
                runDirectParityImg("Direct D3D11 A3 Meadow Auto-WB", meadow,
                    R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                    false, &meadowGpu);
                const auto gMean = meanRgbBox(meadowGpu, 128, 8, 120, 32, 120);
                check(gMean[1] > gMean[0] && gMean[1] > gMean[2] + 0.08,
                      "D3D11 A3 Meadow Auto-WB preserves green grass without magenta flip");

                sony2fuji::ImageData night(128, 128);
                for (int y = 0; y < 128; ++y) {
                    for (int x = 0; x < 128; ++x) {
                        if (y >= 112 && x < 96) night.at(x, y) = {0.95f, 0.15f, 0.45f};
                        else night.at(x, y) = {0.0025f, 0.0025f, 0.0030f};
                    }
                }
                std::vector<float> nightGpu;
                runDirectParityImg("Direct D3D11 A3 Night Neon Auto-WB", night,
                    R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                    false, &nightGpu);
                const auto skyM = meanRgbBox(nightGpu, 128, 8, 120, 8, 96);
                check(std::max({skyM[0], skyM[1], skyM[2]}) < 0.025, "D3D11 A3 Night Neon sky stays jet-dark");

                runDirectParity("Direct D3D11 A3 Controls + Decoupled Auto-WB",
                    R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"red_nm":670,"bandwidth_nm":80,"auto_wb":"smaller_cast","exposure_ev":0.5,"contrast":1.2,"cyan":0.5}})",
                    false);
                runDirectParity("Direct D3D11 A3 A4-Only Fallback (Neg 160 useC2C)",
                    R"({"enabled":true,"stock":"Synthetic Neg 160","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                    false);
                runDirectParity("Direct D3D11 A3 B&W Negative Scan",
                    R"({"enabled":true,"stock":"Synthetic BW 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast","cyan":0.3,"contrast":1.15}})",
                    true);
                runDirectParity("Direct D3D11 A3 Reversal Negative Scan",
                    R"({"enabled":true,"stock":"Synthetic Slide 100","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                    false);
            }

            // A2 Spatial Effects + <=3 full-res RGBA32F pool + <=2048px unified canvas + odd-dim + RAW WB + BASE_SIZE ABI
            {
                const auto oddScene = makeHighDrScene(257, 193);
                runDirectParityImg("Direct D3D11 A2 Full Spatial Odd-Dim 257x193", oddScene,
                    R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","format":"35mm","strength":1.0,"halation":{"enabled":true,"amount":0.8,"threshold_ev":1.0},"grain":{"enabled":true,"amount":1.0,"seed":1337},"acutance":{"enabled":true,"amount":0.4,"radius":1.5,"ringing":0.35}})",
                    false);
                const int fullTex = rawlab::analog::lastFilmFullResTexCountStorage().load(std::memory_order_relaxed);
                check(fullTex >= 2 && fullTex <= 3, "D3D11 A2 full-res RGBA32F pool strictly <= 3");

                const auto wideStrip = makeHighDrScene(2100, 128);
                runDirectParityImg("Direct D3D11 A2 Unified Canvas 2100x128", wideStrip,
                    R"({"enabled":true,"stock":"Synthetic Neg 800","print_profile":"auto","format":"35mm","strength":1.0,"halation":{"enabled":true,"amount":1.0,"threshold_ev":0.8}})",
                    false);
                const int canvasMax = rawlab::analog::lastHalationCanvasMaxDimStorage().load(std::memory_order_relaxed);
                check(canvasMax == 1050 && canvasMax <= rawlab::analog::kUnifiedSpatialCanvasPx,
                      "D3D11 A2 2100x128 halation canvas max dim == 1050 <= 2048");

                // RAW WB gating & opt-in as_shot parity on D3D11
                {
                    auto runD3d11Wb = [&](const char* filmJson, uint32_t hasWb, float tempK, float tint,
                                          std::vector<float>& outGpu, std::vector<float>& outCpu) {
                        rawlab_analog_film_exec_v1 wx{};
                        wx.struct_size = sizeof(wx);
                        wx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
                        wx.params_json = filmJson;
                        wx.strength_override = -1.0f;
                        wx.has_raw_shooting_wb = hasWb;
                        wx.raw_shooting_temp = tempK;
                        wx.raw_shooting_tint = tint;
                        check(rawlab::analog::runFilmD3d11Impl(&view, &wx) == RAWLAB_ANALOG_OK, "D3D11 RAW WB ok");
                        ctx->CopyResource(stageBuf.Get(), outBuf.Get());
                        D3D11_MAPPED_SUBRESOURCE wm{};
                        check(SUCCEEDED(ctx->Map(stageBuf.Get(), 0, D3D11_MAP_READ, 0, &wm)), "map D3D11 RAW WB");
                        outGpu.resize(n * 3u);
                        if (wm.pData) {
                            std::memcpy(outGpu.data(), wm.pData, n * 3u * sizeof(float));
                            ctx->Unmap(stageBuf.Get(), 0);
                        }
                        outCpu.resize(n * 3u);
                        rawlab_analog_linear_view_v1 cIn{}, cOut{};
                        cIn.struct_size = sizeof(cIn); cIn.rgb = lin.data(); cIn.width = w; cIn.height = h;
                        cOut = cIn; cOut.rgb = outCpu.data();
                        check(rawlab::analog::runFilmCpuImpl(&cIn, &cOut, &wx) == RAWLAB_ANALOG_OK, "CPU RAW WB ok");
                    };
                    auto vecMae = [](const std::vector<float>& a, const std::vector<float>& b) {
                        double s = 0.0;
                        for (size_t i = 0; i < a.size(); ++i) s += std::abs(static_cast<double>(a[i] - b[i]));
                        return s / static_cast<double>(std::max<size_t>(1, a.size()));
                    };

                    const char* defJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","strength":1.0})";
                    const char* asShotJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","strength":1.0,"scene_illuminant":"as_shot"})";
                    std::vector<float> gNoWb, cNoWb, gDefWb, cDefWb, gDay, cDay, gTung, cTung, gTungTint, cTungTint;
                    runD3d11Wb(defJson, 0u, 5500.0f, 0.0f, gNoWb, cNoWb);
                    runD3d11Wb(defJson, 1u, 2850.0f, 25.0f, gDefWb, cDefWb);
                    check(vecMae(gNoWb, gDefWb) < 1e-6, "D3D11 default white_balanced has exact zero shift at 2850K/+25 tint");
                    check(vecMae(cNoWb, cDefWb) < 1e-6, "CPU default white_balanced has exact zero shift at 2850K/+25 tint");

                    runD3d11Wb(asShotJson, 1u, 5500.0f, 0.0f, gDay, cDay);
                    runD3d11Wb(asShotJson, 1u, 2800.0f, 0.0f, gTung, cTung);
                    runD3d11Wb(asShotJson, 1u, 2800.0f, 25.0f, gTungTint, cTungTint);
                    check(vecMae(gTung, cTung) < 0.004, "D3D11 as_shot 2800K matches CPU MAE < 0.004");
                    check(vecMae(gTung, gTungTint) < 1e-6, "D3D11 as_shot tint=+25 introduces zero synthetic shift");
                    const float rgDay = gDay[0] / std::max(gDay[1], 1e-4f);
                    const float rgTung = gTung[0] / std::max(gTung[1], 1e-4f);
                    check(rgTung > rgDay + 0.002f, "D3D11 as_shot 2800K shifts warmer than 5500K");
                }

                // Legacy BASE_SIZE ABI check on D3D11
                rawlab_analog_film_exec_v1 legEx{};
                legEx.struct_size = RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE;
                legEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
                legEx.params_json = R"({"enabled":true,"stock":"Synthetic Neg 400","strength":1.0,"scene_illuminant":"as_shot"})";
                legEx.strength_override = -1.0f;
                legEx.has_raw_shooting_wb = 1u;
                legEx.raw_shooting_temp = 2800.0f;
                check(rawlab::analog::runFilmD3d11Impl(&view, &legEx) == RAWLAB_ANALOG_OK,
                      "D3D11 accepts legacy RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE");
            }

            provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_D3D11, dev.Get());
        }
    }

    if (gFailures == 0) {
        std::cout << "analog_engine_d3d11_parity_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
