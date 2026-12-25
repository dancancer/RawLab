#include "pipeline/sdr/masks/mask_gpu_queue.h"

#include <chrono>

namespace sony2fuji::subject {

std::unique_lock<std::timed_mutex> waitForMaskGpu(const std::function<bool()>& cancelled) {
    static std::timed_mutex queue;
    std::unique_lock<std::timed_mutex> turn(queue, std::defer_lock);
    while (!cancelled() && !turn.try_lock_for(std::chrono::milliseconds(50))) {}
    return turn;
}

}
