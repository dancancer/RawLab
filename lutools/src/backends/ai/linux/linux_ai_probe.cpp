#include "backends/ai/linux/linux_ai_probe.h"

#include <onnxruntime_cxx_api.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace sony2fuji::ai {
namespace {

constexpr int kInChannels = 6;
constexpr int kOutChannels = 4;
constexpr int kSize = 8;
constexpr int kKernel = 3;

// ONNX IR v8 / opset 13: y[1,4,8,8] = Conv(x[1,6,8,8], w[4,6,3,3]), pads 1.
// Six input channels are deliberate: with its default NHWC layout the WebGPU EP of ONNX Runtime 1.27.0 silently
// returns wrong results for 3x3 convolutions with 6, 9 or 18 input channels, and the Ansel coarse networks take 6.
constexpr uint8_t kProbeModelOnnx[] = {
    0x08, 0x08, 0x3a, 0x95, 0x01, 0x0a, 0x39, 0x0a, 0x01, 0x78, 0x0a, 0x01, 0x77, 0x12, 0x01, 0x79,
    0x22, 0x04, 0x43, 0x6f, 0x6e, 0x76, 0x2a, 0x15, 0x0a, 0x0c, 0x6b, 0x65, 0x72, 0x6e, 0x65, 0x6c,
    0x5f, 0x73, 0x68, 0x61, 0x70, 0x65, 0x40, 0x03, 0x40, 0x03, 0xa0, 0x01, 0x07, 0x2a, 0x11, 0x0a,
    0x04, 0x70, 0x61, 0x64, 0x73, 0x40, 0x01, 0x40, 0x01, 0x40, 0x01, 0x40, 0x01, 0xa0, 0x01, 0x07,
    0x12, 0x01, 0x70, 0x5a, 0x1b, 0x0a, 0x01, 0x78, 0x12, 0x16, 0x0a, 0x14, 0x08, 0x01, 0x12, 0x10,
    0x0a, 0x02, 0x08, 0x01, 0x0a, 0x02, 0x08, 0x06, 0x0a, 0x02, 0x08, 0x08, 0x0a, 0x02, 0x08, 0x08,
    0x5a, 0x1b, 0x0a, 0x01, 0x77, 0x12, 0x16, 0x0a, 0x14, 0x08, 0x01, 0x12, 0x10, 0x0a, 0x02, 0x08,
    0x04, 0x0a, 0x02, 0x08, 0x06, 0x0a, 0x02, 0x08, 0x03, 0x0a, 0x02, 0x08, 0x03, 0x62, 0x1b, 0x0a,
    0x01, 0x79, 0x12, 0x16, 0x0a, 0x14, 0x08, 0x01, 0x12, 0x10, 0x0a, 0x02, 0x08, 0x01, 0x0a, 0x02,
    0x08, 0x04, 0x0a, 0x02, 0x08, 0x08, 0x0a, 0x02, 0x08, 0x08, 0x42, 0x04, 0x0a, 0x00, 0x10, 0x0d
};

std::vector<float> probeValues(int count, int step, int modulus, float offset) {
    std::vector<float> values(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) values[static_cast<size_t>(i)] = float((i * step) % modulus) / 128.0f - offset;
    return values;
}

// Periods coprime with the channel size keep every channel different, so a wrong channel index shows up.
std::vector<float> probeInput() { return probeValues(kInChannels * kSize * kSize, 37, 101, 0.0f); }
std::vector<float> probeKernel() {
    return probeValues(kOutChannels * kInChannels * kKernel * kKernel, 29, 53, 0.2f);
}

float expectedAt(const std::vector<float>& x, const std::vector<float>& w, int channel, int row, int column) {
    float sum = 0.0f;
    for (int c = 0; c < kInChannels; ++c) {
        for (int ky = 0; ky < kKernel; ++ky) {
            for (int kx = 0; kx < kKernel; ++kx) {
                const int sy = row + ky - 1, sx = column + kx - 1;
                if (sy < 0 || sx < 0 || sy >= kSize || sx >= kSize) continue;
                sum += x[static_cast<size_t>((c * kSize + sy) * kSize + sx)] *
                       w[static_cast<size_t>(((channel * kInChannels + c) * kKernel + ky) * kKernel + kx)];
            }
        }
    }
    return sum;
}

}  // namespace

std::vector<float> computeLinuxAiProbe(Ort::Env& env, const Ort::SessionOptions& options) {
    Ort::Session session(env, kProbeModelOnnx, sizeof(kProbeModelOnnx), options);
    auto x = probeInput();
    auto w = probeKernel();
    const std::array<int64_t, 4> xShape{1, kInChannels, kSize, kSize};
    const std::array<int64_t, 4> wShape{kOutChannels, kInChannels, kKernel, kKernel};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::array<Ort::Value, 2> inputs{
        Ort::Value::CreateTensor<float>(memory, x.data(), x.size(), xShape.data(), xShape.size()),
        Ort::Value::CreateTensor<float>(memory, w.data(), w.size(), wShape.data(), wShape.size())};
    const char* inputNames[] = {"x", "w"};
    const char* outputNames[] = {"y"};
    const auto outputs =
        session.Run(Ort::RunOptions{nullptr}, inputNames, inputs.data(), inputs.size(), outputNames, 1);
    const float* data = outputs.at(0).GetTensorData<float>();
    return {data, data + outputs.at(0).GetTensorTypeAndShapeInfo().GetElementCount()};
}

bool isLinuxAiProbeResultCorrect(const std::vector<float>& actual) {
    if (actual.size() != static_cast<size_t>(kOutChannels * kSize * kSize)) return false;
    const auto x = probeInput();
    const auto w = probeKernel();
    for (int c = 0; c < kOutChannels; ++c) {
        for (int row = 0; row < kSize; ++row) {
            for (int column = 0; column < kSize; ++column) {
                const float value = actual[static_cast<size_t>((c * kSize + row) * kSize + column)];
                // Written so that NaN fails too.
                if (!(std::abs(value - expectedAt(x, w, c, row, column)) <= 1e-4f)) return false;
            }
        }
    }
    return true;
}

void runLinuxAiProbe(Ort::Env& env, const Ort::SessionOptions& options) {
    if (!isLinuxAiProbeResultCorrect(computeLinuxAiProbe(env, options))) {
        throw std::runtime_error(
            "This GPU execution provider computes wrong results; update the ONNX Runtime GPU plugin");
    }
}

}  // namespace sony2fuji::ai
