#pragma once

namespace sony2fuji {

inline constexpr const char* kMetalStatsShaderSource = R"metal(
#include <metal_stdlib>
using namespace metal;
constant uint kHistogramBins = 768;
constant uint kCounterCount = 770;
struct StatsParams {
    uint width;
    uint height;
    uint stride_bytes;
    uint channels;
    uint pixel_count;
    uint include_clipping;
    uint format_bgra;
};

kernel void image_stats(device const uchar* pixels [[buffer(0)]],
                        device atomic_uint* totals [[buffer(1)]],
                        device uchar* clipping [[buffer(2)]],
                        constant StatsParams& params [[buffer(3)]],
                        uint gid [[thread_position_in_grid]],
                        uint tid [[thread_position_in_threadgroup]],
                        uint threads [[threads_per_threadgroup]]) {
    threadgroup atomic_uint local_totals[kCounterCount];
    for (uint index = tid; index < kCounterCount; index += threads) {
        atomic_store_explicit(&local_totals[index], 0u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (gid < params.pixel_count) {
        uint y = gid / params.width;
        uint x = gid - y * params.width;
        device const uchar* pixel = pixels + y * params.stride_bytes + x * params.channels;
        uchar r = params.format_bgra != 0u ? pixel[2] : pixel[0];
        uchar g = pixel[1];
        uchar b = params.format_bgra != 0u ? pixel[0] : pixel[2];
        atomic_fetch_add_explicit(&local_totals[r], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&local_totals[256u + g], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&local_totals[512u + b], 1u, memory_order_relaxed);
        if (params.include_clipping != 0u) {
            device uchar* mask = clipping + gid * 4u;
            mask[0] = 0; mask[1] = 0; mask[2] = 0; mask[3] = 0;
            if (r == 255 || g == 255 || b == 255) {
                atomic_fetch_add_explicit(&local_totals[769], 1u, memory_order_relaxed);
                mask[0] = 255; mask[3] = 160;
            } else if (r == 0 && g == 0 && b == 0) {
                atomic_fetch_add_explicit(&local_totals[768], 1u, memory_order_relaxed);
                mask[1] = 130; mask[2] = 255; mask[3] = 160;
            }
        } else {
            if (r == 255 || g == 255 || b == 255) {
                atomic_fetch_add_explicit(&local_totals[769], 1u, memory_order_relaxed);
            } else if (r == 0 && g == 0 && b == 0) {
                atomic_fetch_add_explicit(&local_totals[768], 1u, memory_order_relaxed);
            }
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint index = tid; index < kCounterCount; index += threads) {
        uint value = atomic_load_explicit(&local_totals[index], memory_order_relaxed);
        if (value != 0u) {
            atomic_fetch_add_explicit(&totals[index], value, memory_order_relaxed);
        }
    }
}

kernel void image_stats_texture(texture2d<float, access::read> tex [[texture(0)]],
                                device atomic_uint* totals [[buffer(0)]],
                                device uchar* clipping [[buffer(1)]],
                                constant StatsParams& params [[buffer(2)]],
                                uint2 gid [[thread_position_in_grid]],
                                uint2 lid [[thread_position_in_threadgroup]],
                                uint2 tpg [[threads_per_threadgroup]]) {
    threadgroup atomic_uint local_totals[kCounterCount];
    const uint tid = lid.y * tpg.x + lid.x;
    const uint threads = tpg.x * tpg.y;
    for (uint index = tid; index < kCounterCount; index += threads) {
        atomic_store_explicit(&local_totals[index], 0u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (gid.x < params.width && gid.y < params.height) {
        const float4 px = tex.read(gid);
        const uchar r = static_cast<uchar>(clamp(static_cast<int>(px.r * 255.0f + 0.5f), 0, 255));
        const uchar g = static_cast<uchar>(clamp(static_cast<int>(px.g * 255.0f + 0.5f), 0, 255));
        const uchar b = static_cast<uchar>(clamp(static_cast<int>(px.b * 255.0f + 0.5f), 0, 255));
        atomic_fetch_add_explicit(&local_totals[r], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&local_totals[256u + g], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&local_totals[512u + b], 1u, memory_order_relaxed);
        if (params.include_clipping != 0u) {
            const uint flatIndex = gid.y * params.width + gid.x;
            device uchar* mask = clipping + flatIndex * 4u;
            mask[0] = 0; mask[1] = 0; mask[2] = 0; mask[3] = 0;
            if (r == 255 || g == 255 || b == 255) {
                atomic_fetch_add_explicit(&local_totals[769], 1u, memory_order_relaxed);
                mask[0] = 255; mask[3] = 160;
            } else if (r == 0 && g == 0 && b == 0) {
                atomic_fetch_add_explicit(&local_totals[768], 1u, memory_order_relaxed);
                mask[1] = 130; mask[2] = 255; mask[3] = 160;
            }
        } else {
            if (r == 255 || g == 255 || b == 255) {
                atomic_fetch_add_explicit(&local_totals[769], 1u, memory_order_relaxed);
            } else if (r == 0 && g == 0 && b == 0) {
                atomic_fetch_add_explicit(&local_totals[768], 1u, memory_order_relaxed);
            }
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint index = tid; index < kCounterCount; index += threads) {
        uint value = atomic_load_explicit(&local_totals[index], memory_order_relaxed);
        if (value != 0u) {
            atomic_fetch_add_explicit(&totals[index], value, memory_order_relaxed);
        }
    }
}
)metal";

} // namespace sony2fuji
