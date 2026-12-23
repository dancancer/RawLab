#pragma once

#include <cstdint>

namespace sony2fuji::ai {

// Minimal valid ONNX IR v8 / opset 13 single-node Relu(x: float[1]) -> y: float[1] model.
// Constructing a real Ort::Session with disable_cpu_ep_fallback=1 proves the hardware GPU EP
// actually binds and compiles a compute node instead of failing lazily on first inference.
inline constexpr uint8_t kLinuxAiProbeModelOnnx[] = {
    0x08, 0x08,                                                 // ir_version = 8
    0x3a, 0x33,                                                 // graph (51 bytes)
    0x0a, 0x0c,                                                 //   node (12 bytes)
    0x0a, 0x01, 0x78,                                           //     input = "x"
    0x12, 0x01, 0x79,                                           //     output = "y"
    0x22, 0x04, 0x52, 0x65, 0x6c, 0x75,                         //     op_type = "Relu"
    0x12, 0x01, 0x70,                                           //   name = "p"
    0x5a, 0x0f,                                                 //   input x: float[1] (15 bytes)
    0x0a, 0x01, 0x78, 0x12, 0x0a, 0x0a, 0x08, 0x08, 0x01, 0x12, 0x04, 0x0a, 0x02, 0x08, 0x01,
    0x62, 0x0f,                                                 //   output y: float[1] (15 bytes)
    0x0a, 0x01, 0x79, 0x12, 0x0a, 0x0a, 0x08, 0x08, 0x01, 0x12, 0x04, 0x0a, 0x02, 0x08, 0x01,
    0x42, 0x02, 0x10, 0x0d                                      // opset_import: version = 13
};

}  // namespace sony2fuji::ai
