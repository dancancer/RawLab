#include "backends/ai/coreml_graph.h"
#include <stdexcept>
namespace sony2fuji::ai {
struct CoreMLGraph::Impl {};
CoreMLGraph::CoreMLGraph(const std::string&, GraphKind, int) { throw std::runtime_error("Native Core ML is unavailable on this platform"); }
CoreMLGraph::~CoreMLGraph() = default;
bool CoreMLGraph::available() { return false; }
bool CoreMLGraph::gpuPlanAvailable() { return false; }
void CoreMLGraph::verifyGPUPlacement(const std::string&, GraphKind) { throw std::runtime_error("Native Core ML is unavailable on this platform"); }
void CoreMLGraph::verifyRawGPUPlacement(const std::string&) { throw std::runtime_error("Native Core ML is unavailable on this platform"); }
std::string CoreMLGraph::runtimeVersion() { return "coreml-unavailable"; }
std::vector<float> CoreMLGraph::run(const std::vector<std::vector<float>>&) { throw std::runtime_error("Native Core ML is unavailable"); }
float* CoreMLGraph::inputSlotData(int, size_t) { throw std::runtime_error("Native Core ML is unavailable"); }
const float* CoreMLGraph::runSlot(int, const std::vector<const float*>&) { throw std::runtime_error("Native Core ML is unavailable"); }
const GraphSignature& CoreMLGraph::signature() const noexcept { static const GraphSignature empty{}; return empty; }
size_t CoreMLGraph::outputElementCount() const noexcept { return 0; }
bool CoreMLGraph::lastOutputZeroCopy() const noexcept { return false; }
}
