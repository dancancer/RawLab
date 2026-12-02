#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// RawLab Analog Extension C ABI (v1)
//
// Narrow, versioned extension seam allowing an optional external or statically
// linked RawLab Analog module (physical optical diffusion + photochemical film
// emulation + entitlement verification) to register CPU and native GPU hooks.
//
// Standalone open-source RawLab builds compile and pass all tests without any
// external Analog provider registered.
// ============================================================================

#define RAWLAB_ANALOG_ABI_VERSION 1u

typedef enum rawlab_analog_cap_bits {
    RAWLAB_ANALOG_CAP_NONE  = 0u,
    RAWLAB_ANALOG_CAP_CPU   = 1u << 0,
    RAWLAB_ANALOG_CAP_METAL = 1u << 1,
    RAWLAB_ANALOG_CAP_GLES  = 1u << 2,
    RAWLAB_ANALOG_CAP_D3D11 = 1u << 3
} rawlab_analog_cap_bits;

typedef enum rawlab_analog_purpose {
    RAWLAB_ANALOG_PURPOSE_PREVIEW = 0u,
    RAWLAB_ANALOG_PURPOSE_EXPORT  = 1u
} rawlab_analog_purpose;

typedef enum rawlab_analog_status {
    RAWLAB_ANALOG_OK               = 0,
    RAWLAB_ANALOG_INVALID_ARGUMENT = 1,
    RAWLAB_ANALOG_UNAVAILABLE      = 2,
    RAWLAB_ANALOG_PROCESSING_ERROR = 3,
    RAWLAB_ANALOG_OUT_OF_MEMORY    = 4,
    RAWLAB_ANALOG_CANCELLED        = 5,
    RAWLAB_ANALOG_LICENSE_REQUIRED = 6
} rawlab_analog_status;

// Interleaved float32 RGB image buffer (3 floats per pixel, tightly packed).
// In Hook 1 (Diffusion) and Hook 2 input: scene-linear Rec.709/sRGB [0, +inf).
// In Hook 2 output (Film Emulsion): display-referred sRGB/Rec.709 [0, 1].
typedef struct rawlab_analog_linear_view_v1 {
    uint32_t struct_size;       // must equal sizeof(rawlab_analog_linear_view_v1)
    uint32_t reserved0;
    float* rgb;
    int32_t width;
    int32_t height;
    int32_t full_width;
    int32_t full_height;
    double roi_x0;
    double roi_y0;
    double roi_span_x;
    double roi_span_y;
    int32_t roi_active;
    int32_t reserved;
} rawlab_analog_linear_view_v1;

typedef struct rawlab_analog_diffusion_exec_v1 {
    uint32_t struct_size;
    uint32_t purpose;           // rawlab_analog_purpose
    const char* params_json;    // JSON object for edits.optical_diffusion
    float exif_focal_35mm;      // 35mm-equivalent EXIF focal length; <= 0 if unknown
    int32_t is_display_input;   // 1 if raster/display-referred input
} rawlab_analog_diffusion_exec_v1;

typedef struct rawlab_analog_film_exec_v1 {
    uint32_t struct_size;
    uint32_t purpose;           // rawlab_analog_purpose
    const char* params_json;    // JSON object for edits.film_emulsion
    float strength_override;    // < 0 to use JSON strength; [0, 1] otherwise
    int32_t is_display_input;   // 1 if raster/display-referred input
    uint32_t seed;              // deterministic grain seed (0 -> provider default)
} rawlab_analog_film_exec_v1;

// Native Metal buffer descriptor (void* avoids Objective-C/Metal headers in C ABI).
// Each MTLBuffer holds tightly packed interleaved float32 RGB (3 * width * height floats).
typedef struct rawlab_analog_metal_view_v1 {
    uint32_t struct_size;
    void* mtl_device;           // id<MTLDevice> (unowned)
    void* mtl_command_queue;    // id<MTLCommandQueue> (unowned)
    void* linear_in_buffer;     // id<MTLBuffer> float32 RGB (in-place for diffusion)
    void* output_buffer;        // id<MTLBuffer> float32 RGB (unused for in-place diffusion)
    int32_t width;
    int32_t height;
    int32_t full_width;
    int32_t full_height;
    int32_t reserved;
} rawlab_analog_metal_view_v1;

// Native GLES 3.1 / Direct3D 11 opaque view descriptors.
// GLES 3.1: linear_in_tex and output_tex are GL_TEXTURE_2D textures allocated
// with GL_RGBA32F immutable storage (width x height) in the host's currently
// bound EGL/GLES 3.1 context. run_diffusion_gles updates linear_in_tex in-place;
// run_film_gles reads linear_in_tex and writes display-referred sRGB to output_tex.
typedef struct rawlab_analog_gles_view_v1 {
    uint32_t struct_size;
    uint32_t linear_in_tex;
    uint32_t output_tex;
    int32_t width;
    int32_t height;
    int32_t full_width;
    int32_t full_height;
    int32_t reserved;
} rawlab_analog_gles_view_v1;

// Direct3D 11: d3d_device (ID3D11Device*) and d3d_context (ID3D11DeviceContext*)
// are unowned. linear_in_srv (ID3D11ShaderResourceView*), linear_in_uav
// (ID3D11UnorderedAccessView*), and output_uav (ID3D11UnorderedAccessView*)
// bind tightly packed StructuredBuffer<float3> buffers of width * height RGB pixels
// (stride 12 bytes). run_diffusion_d3d11 reads linear_in_srv and writes back
// in-place through linear_in_uav; run_film_d3d11 reads linear_in_srv and writes
// display-referred sRGB to output_uav.
typedef struct rawlab_analog_d3d11_view_v1 {
    uint32_t struct_size;
    void* d3d_device;
    void* d3d_context;
    void* linear_in_srv;
    void* linear_in_uav;
    void* output_uav;
    int32_t width;
    int32_t height;
    int32_t full_width;
    int32_t full_height;
} rawlab_analog_d3d11_view_v1;

typedef struct rawlab_analog_v1 {
    uint32_t abi_version;       // must equal RAWLAB_ANALOG_ABI_VERSION
    uint32_t struct_size;       // must equal sizeof(rawlab_analog_v1)
    uint32_t capabilities;      // bitmask of rawlab_analog_cap_bits
    uint32_t reserved;
    void* context;

    // Optional catalog & memory management.
    int32_t (*query_catalog_json)(void* context, char** out_json);
    void (*free_string)(char* ptr);
    void (*trim_memory)(void* context);

    // Optional offline license management.
    int32_t (*get_license_status_json)(void* context, char** out_json);
    int32_t (*activate_license_token)(void* context, const char* token, char** out_status_json);
    int32_t (*clear_license_token)(void* context);

    // CPU reference callbacks (required when CAP_CPU is set).
    int32_t (*run_diffusion_cpu)(
        void* context,
        const rawlab_analog_linear_view_v1* image,
        const rawlab_analog_diffusion_exec_v1* exec
    );
    int32_t (*run_film_cpu)(
        void* context,
        const rawlab_analog_linear_view_v1* linear_in,
        const rawlab_analog_linear_view_v1* display_out,
        const rawlab_analog_film_exec_v1* exec
    );

    // Native GPU callbacks (Metal, OpenGL ES 3.1, Direct3D 11).
    // Synchronization & state contracts:
    // - Metal: run_diffusion_metal / run_film_metal MUST complete GPU execution
    //   (e.g. waitUntilCompleted) before returning RAWLAB_ANALOG_OK so the host
    //   may immediately read linear_in_buffer / output_buffer on the CPU.
    // - GLES 3.1: run_diffusion_gles / run_film_gles run on the host's currently
    //   bound GLES 3.1 context and MUST emit glMemoryBarrier for image/texture/SSBO
    //   visibility before returning RAWLAB_ANALOG_OK.
    // - D3D11: run_diffusion_d3d11 / run_film_d3d11 MUST unbind all compute SRVs,
    //   UAVs, CBVs, and samplers from d3d_context before returning RAWLAB_ANALOG_OK.
    int32_t (*run_diffusion_metal)(
        void* context,
        const rawlab_analog_metal_view_v1* view,
        const rawlab_analog_diffusion_exec_v1* exec
    );
    int32_t (*run_film_metal)(
        void* context,
        const rawlab_analog_metal_view_v1* view,
        const rawlab_analog_film_exec_v1* exec
    );
    int32_t (*run_diffusion_gles)(
        void* context,
        const rawlab_analog_gles_view_v1* view,
        const rawlab_analog_diffusion_exec_v1* exec
    );
    int32_t (*run_film_gles)(
        void* context,
        const rawlab_analog_gles_view_v1* view,
        const rawlab_analog_film_exec_v1* exec
    );
    int32_t (*run_diffusion_d3d11)(
        void* context,
        const rawlab_analog_d3d11_view_v1* view,
        const rawlab_analog_diffusion_exec_v1* exec
    );
    int32_t (*run_film_d3d11)(
        void* context,
        const rawlab_analog_d3d11_view_v1* view,
        const rawlab_analog_film_exec_v1* exec
    );
} rawlab_analog_v1;

// Register or clear the process-wide RawLab Analog provider.
int32_t sony2fuji_register_analog_extension(const rawlab_analog_v1* provider);
void sony2fuji_unregister_analog_extension(void);

// Host-facing discovery, catalog, licensing, and cache trim helpers.
int32_t sony2fuji_analog_available(uint32_t* out_capabilities);
int32_t sony2fuji_analog_copy_catalog_json(char** out_json);
int32_t sony2fuji_analog_copy_license_status_json(char** out_json);
int32_t sony2fuji_analog_activate_license(const char* token, char** out_status_json);
int32_t sony2fuji_analog_clear_license(void);
void sony2fuji_analog_trim_memory(void);
void sony2fuji_analog_free_string(char* ptr);

#ifdef __cplusplus
} // extern "C"
#endif
