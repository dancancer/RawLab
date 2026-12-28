#pragma once

#include "sony2fuji_c.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SONY2FUJI_HDR_VERSION 1u
#define SONY2FUJI_HDR_PROCESSING_VERSION 1u
#define SONY2FUJI_HDR_PROCESSING_TONE_VERSION 2u
#define SONY2FUJI_HDR_PROCESSING_COLOR_VERSION 3u
#define SONY2FUJI_HDR_PROCESSING_RENDITION_VERSION 4u
#define SONY2FUJI_HDR_PROCESSING_EFFECTS_VERSION 5u
#define SONY2FUJI_HDR_PROCESSING_DETAIL_VERSION 6u
#define SONY2FUJI_HDR_PROCESSING_LOOK_VERSION 7u
#define SONY2FUJI_HDR_PROCESSING_CHANNEL_CURVES_VERSION 8u
#define SONY2FUJI_HDR_PROCESSING_V2_GRADING_CURVE_VERSION 9u
// 仅放开曲线端点 x；沿用 sony2fuji_hdr_request_v9 布局，不新增字段。
#define SONY2FUJI_HDR_PROCESSING_FREE_CURVE_X_VERSION 10u

// 独立枚举；不重解释旧 request v2 的 pixel_format/input_type。
enum {
    SONY2FUJI_HDR_RGB32F_LINEAR = 1,
    SONY2FUJI_HDR_RGB8_SRGB = 2,
    SONY2FUJI_HDR_LINEAR_SRGB = 1,
    SONY2FUJI_HDR_DISPLAY_SRGB = 2,
    SONY2FUJI_HDR_HEADROOM_UNKNOWN = 0,
    SONY2FUJI_HDR_HEADROOM_DECLARED = 1,
    SONY2FUJI_HDR_HEADROOM_MEASURED = 2
};
enum {
    SONY2FUJI_HDR_CONTAINER_UNKNOWN = 0, SONY2FUJI_HDR_CONTAINER_JPEG = 1, SONY2FUJI_HDR_CONTAINER_HEIF = 2,
    SONY2FUJI_HDR_CONTAINER_CAMERA_RAW = 3, SONY2FUJI_HDR_CONTAINER_PRORAW = 4,
    SONY2FUJI_HDR_PROTOCOL_UNKNOWN = 0, SONY2FUJI_HDR_PROTOCOL_APPLE = 1,
    SONY2FUJI_HDR_PROTOCOL_ISO = 2, SONY2FUJI_HDR_PROTOCOL_XMP = 3, SONY2FUJI_HDR_PROTOCOL_ISO_XMP = 4,
    SONY2FUJI_HDR_COLOR_UNKNOWN = 0, SONY2FUJI_HDR_COLOR_SRGB = 1,
    SONY2FUJI_HDR_COLOR_DISPLAY_P3 = 2, SONY2FUJI_HDR_COLOR_BT2020 = 3
};
enum {
    SONY2FUJI_HDR_REASON_NONE = 0, SONY2FUJI_HDR_REASON_UNSUPPORTED_SYSTEM = 1,
    SONY2FUJI_HDR_REASON_UNSUPPORTED_PROTOCOL = 2, SONY2FUJI_HDR_REASON_UNSUPPORTED_COLOR = 3,
    SONY2FUJI_HDR_REASON_UNSUPPORTED_VERSION = 4, SONY2FUJI_HDR_REASON_MALFORMED_AUX = 5,
    SONY2FUJI_HDR_REASON_NONFINITE = 6, SONY2FUJI_HDR_REASON_INVALID_BUFFER = 7,
    SONY2FUJI_HDR_REASON_PREVIEW_SOURCE = 8, SONY2FUJI_HDR_REASON_SOURCE_CHANGED = 9,
    SONY2FUJI_HDR_REASON_OUT_OF_MEMORY = 10, SONY2FUJI_HDR_REASON_OUTPUT_IO = 11,
    SONY2FUJI_HDR_REASON_INVALID_ARGUMENT = 12, SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU = 13,
    SONY2FUJI_HDR_REASON_INPUT_IO = 14, SONY2FUJI_HDR_REASON_SAME_FILE = 15,
    SONY2FUJI_HDR_REASON_NOT_HDR = 16, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW = 17,
    SONY2FUJI_HDR_REASON_LOOK_RESOURCE = 18, SONY2FUJI_HDR_REASON_CAMERA_DEVELOPMENT = 19,
    SONY2FUJI_HDR_REASON_CAMERA_AI = 20, SONY2FUJI_HDR_REASON_CAMERA_PROFILE = 21
};
enum {
    SONY2FUJI_HDR_FIELD_NONE = 0, SONY2FUJI_HDR_FIELD_SOURCE = 1,
    SONY2FUJI_HDR_FIELD_HDR_BUFFER = 2, SONY2FUJI_HDR_FIELD_SDR_BUFFER = 3,
    SONY2FUJI_HDR_FIELD_REQUEST = 4, SONY2FUJI_HDR_FIELD_RESULT = 5,
    SONY2FUJI_HDR_FIELD_SESSION = 6, SONY2FUJI_HDR_FIELD_PATH = 7,
    SONY2FUJI_HDR_FIELD_EXPORT = 8, SONY2FUJI_HDR_FIELD_DIAGNOSTIC = 9, SONY2FUJI_HDR_FIELD_LOOK = 10,
    SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT = 11
};

typedef struct sony2fuji_hdr_diagnostic_v1 {
    uint32_t version, struct_size;
    uint32_t reason, field;
} sony2fuji_hdr_diagnostic_v1;

typedef struct sony2fuji_hdr_source_info_v1 {
    uint32_t version, struct_size;
    uint32_t width, height, orientation, container, protocol, color_description;
    float content_headroom;
    uint32_t headroom_kind;
    uint8_t source_sha256[32];
} sony2fuji_hdr_source_info_v1;

enum {
    SONY2FUJI_HDR_CAMERA_SOURCE_BAYER = 1,
    SONY2FUJI_HDR_CAMERA_SOURCE_CAPTURE_SHARPENING = 2,
    SONY2FUJI_HDR_CAMERA_SOURCE_DUAL_DEMOSAIC = 4
};
// Optional camera probe result tail. Set base.struct_size to sizeof this struct.
typedef struct sony2fuji_hdr_camera_source_info_v1 {
    sony2fuji_hdr_source_info_v1 base;
    uint32_t capabilities;
} sony2fuji_hdr_camera_source_info_v1;

typedef struct sony2fuji_hdr_decode_options_v1 {
    uint32_t version, struct_size;
    uint32_t intent, long_edge;
} sony2fuji_hdr_decode_options_v1;

enum {
    SONY2FUJI_HDR_CAMERA_WB_AS_SHOT = 0, SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE = 1,
    SONY2FUJI_HDR_CAMERA_EXPOSURE_METADATA = 0, SONY2FUJI_HDR_CAMERA_EXPOSURE_SENSOR = 1,
    SONY2FUJI_HDR_CAMERA_LENS_DISTORTION = 1, SONY2FUJI_HDR_CAMERA_LENS_TCA = 2,
    SONY2FUJI_HDR_CAMERA_LENS_AUTO_CROP = 4, SONY2FUJI_HDR_CAMERA_LENS_VIGNETTING = 8
};

// Applies only to the ordinary camera RAW decoder. A zero tail keeps the
// established as-shot WB and metadata-adjusted exposure. Custom WB is evaluated
// in camera channels before demosaic; lens correction uses the session database.
typedef struct sony2fuji_hdr_camera_development_v1 {
    uint32_t version, struct_size;
    uint32_t white_balance, exposure_reference;
    float temperature, tint; // both zero for as-shot; otherwise 2000..50000 K and -150..150
    uint32_t fbdd_level, lens_flags; // FBDD 0..2; lens flags are combined with bitwise OR
    const char* lens_profile_id; // optional UTF-8 id with active lens correction
} sony2fuji_hdr_camera_development_v1;

// Set base.version to 2 and base.struct_size to sizeof this structure. The
// required resource is a D65 camera-matrix DCP or RLOOKHDR with a pinned SHA-256.
typedef struct sony2fuji_hdr_camera_development_v2 {
    sony2fuji_hdr_camera_development_v1 base;
    const char* profile_path;
    char profile_sha256[65]; // lowercase hexadecimal and NUL
} sony2fuji_hdr_camera_development_v2;

typedef struct sony2fuji_hdr_camera_profile_info_v1 {
    uint32_t version, struct_size;
    char camera_model[64];
    char sha256[65];
} sony2fuji_hdr_camera_profile_info_v1;

typedef struct sony2fuji_hdr_buffer_v1 {
    uint32_t version, struct_size;
    void* data;
    uint64_t size_bytes;
    uint32_t width, height;
    uint64_t stride_bytes;
    uint32_t pixel_format, color_encoding;
    float content_headroom;
    uint32_t headroom_kind;
} sony2fuji_hdr_buffer_v1;

typedef struct sony2fuji_hdr_image_pair_v1 {
    uint32_t version, struct_size;
    sony2fuji_hdr_buffer_v1 hdr, sdr;
    uint32_t native_width, native_height, orientation_applied;
    uint32_t source_intent, render_intent, is_proxy;
    uint64_t decode_revision;
    float source_headroom;
    uint32_t source_headroom_kind;
    /* Camera RAW decode leaves this zero; its exports use metadata_source_path == NULL.
       HDR raster and ProRAW decode retain the source content digest for metadata validation. */
    uint8_t source_sha256[32];
    uint64_t owner_token;
    /* 当前几何在原片分辨率上的输出尺寸；忽略预览和导出 long_edge。 */
    uint32_t output_native_width, output_native_height;
} sony2fuji_hdr_image_pair_v1;

typedef struct sony2fuji_hdr_request_v1 {
    uint32_t version, struct_size, hdr_processing_version, intent;
    float exposure_ev, temperature, tint, contrast, highlights, shadows, saturation;
    float crop_x, crop_y, crop_width, crop_height;
    int32_t quarter_turns;
    uint32_t flip_horizontal, flip_vertical;
    float straighten_degrees, perspective_horizontal, perspective_vertical;
    uint32_t long_edge;
} sony2fuji_hdr_request_v1;

// base.version 仍为 1；base.struct_size 填整个 v2 的大小，传入 &base。
// black_point、white_point、curve_strength 均为 [-100,100]。自定义曲线使用归一化曝光档位。
typedef struct sony2fuji_hdr_request_v2 {
    sony2fuji_hdr_request_v1 base;
    float black_point, white_point, curve_strength;
    uint32_t reserved;
    sony2fuji_tone_curve_config curve;
} sony2fuji_hdr_request_v2;

// Pass &base.base. Set its processing version to 3 and its size to the complete v3 request.
// Initialize both nested configs. HSL lightness uses ±1 EV at full scale.
typedef struct sony2fuji_hdr_request_v3 {
    sony2fuji_hdr_request_v2 base;
    float vibrance;
    uint32_t reserved;
    sony2fuji_hsl_config hsl;
    sony2fuji_color_grading_config grading;
} sony2fuji_hdr_request_v3;

// Pass &base.base.base and set its processing version to 4 and size to sizeof(v4).
// A zero peak limit is unlimited. Nonzero values are stops above SDR reference white.
typedef struct sony2fuji_hdr_request_v4 {
    sony2fuji_hdr_request_v3 base;
    float peak_limit_ev;
    float sdr_exposure_ev, sdr_contrast, sdr_saturation;
} sony2fuji_hdr_request_v4;

// Pass &base.base.base.base with processing version 5 and size sizeof(v5).
// Effects use coordinates on the final oriented and resized canvas.
typedef struct sony2fuji_hdr_request_v5 {
    sony2fuji_hdr_request_v4 base;
    sony2fuji_photo_effects_config effects;
} sony2fuji_hdr_request_v5;

// Pass &base.base.base.base.base with processing version 6 and size sizeof(v6).
typedef struct sony2fuji_hdr_request_v6 {
    sony2fuji_hdr_request_v5 base;
    float sharpening; // 0..2
    float clarity, dehaze; // -1..1
    float denoise; // 0..1, rendered RGB
} sony2fuji_hdr_request_v6;

// Pass &base.base.base.base.base.base with processing version 7 and size sizeof(v7).
// Null path with a zero tail is neutral. A supplied UTF-8 path must match the
// full lowercase hex SHA-256 returned by sony2fuji_hdr_probe_look.
typedef struct sony2fuji_hdr_request_v7 {
    sony2fuji_hdr_request_v6 base;
    const char* look_path;
    float look_strength; // 0..2
    uint32_t reserved;
    char look_sha256[65];
} sony2fuji_hdr_request_v7;

// Processing version 8; master remains in the v2 base. No session curve state is inherited.
// Channels map normalized -8..+8 exposure stops after the master luminance curve.
typedef struct sony2fuji_hdr_request_v8 {
    sony2fuji_hdr_request_v7 base;
    sony2fuji_tone_curve_config channels[3]; // red, green, blue
} sony2fuji_hdr_request_v8;

// Processing version 9: Tone Curve v2 (free y0/y1, luminosity mode, parametric),
// Color Grading v2 (per-zone luminance, global wheel, blending, balance) and output sharpening.
// grading_v2 supersedes base...grading when hdr_processing_version >= 9.
typedef struct sony2fuji_hdr_request_v9 {
    sony2fuji_hdr_request_v8 base;
    int32_t curve_apply_to_luminosity; // 0 = RGB (default), 1 = Luminosity
    uint32_t output_sharpening;        // sony2fuji_output_sharpening (0 = off)
    sony2fuji_tone_curve_parametric_config parametric_curve;
    sony2fuji_color_grading_v2_config grading_v2;
} sony2fuji_hdr_request_v9;

typedef struct sony2fuji_hdr_look_info_v1 {
    uint32_t version, struct_size, grid_size, reserved;
    float domain_min[3], domain_max[3];
    char sha256[65];
} sony2fuji_hdr_look_info_v1;

typedef struct sony2fuji_hdr_export_config_v1 {
    uint32_t version, struct_size;
    uint32_t jpeg_quality, base_color, metadata_policy;
    const char* metadata_source_path;
    uint8_t source_sha256[32];
} sony2fuji_hdr_export_config_v1;

typedef struct sony2fuji_hdr_sdr_export_config_v1 {
    uint32_t version, struct_size;
    uint32_t output_format, quality;
    const char* metadata_source_path;
    uint8_t source_sha256[32];
} sony2fuji_hdr_sdr_export_config_v1;

typedef struct sony2fuji_hdr_sdr_export_config_v2 {
    sony2fuji_hdr_sdr_export_config_v1 base;
    uint32_t metadata_policy;
} sony2fuji_hdr_sdr_export_config_v2;

// 独立的完整来源接口，不借用 HDRImagePair 的 FINAL/owner 语义。
// read_rows 按 HDR(1)、SDR(0) 顺序，各从第 0 行连续读取已定向 RGB32F；
// output 为核心提供的 width*count*3 个 float。回调只在当前线程同步执行，不可抛异常。
// finish_decode 在两份呈现读取完成后调用，供调用方释放解码资源并复核来源。
// 任何失败后调用方仍须销毁自己的 context；不得把预览或不完整画布接到此入口。
typedef sony2fuji_status (*sony2fuji_hdr_read_rows_callback)(void* context, uint32_t hdr,
    uint32_t first_row, uint32_t row_count, float* output);
typedef sony2fuji_status (*sony2fuji_hdr_finish_decode_callback)(void* context);
typedef struct sony2fuji_hdr_stream_source_v1 {
    uint32_t version, struct_size;
    uint32_t native_width, native_height, orientation_applied, source_intent;
    uint64_t decode_revision;
    const char* decoder_identifier;
    uint8_t source_sha256[32];
    void* context;
    sony2fuji_hdr_read_rows_callback read_rows;
    sony2fuji_hdr_finish_decode_callback finish_decode;
    sony2fuji_cancel_callback is_cancelled;
} sony2fuji_hdr_stream_source_v1;

typedef struct sony2fuji_hdr_stream_result_v1 {
    uint32_t version, struct_size;
    uint32_t width, height, native_width, native_height, output_native_width, output_native_height;
    uint64_t decode_revision;
    float source_headroom, edited_headroom; // SDR-only 输出的 edited_headroom 为 0。
} sony2fuji_hdr_stream_result_v1;

enum {
    SONY2FUJI_HDR_METADATA_ISO_XMP = 1,
    SONY2FUJI_HDR_METADATA_ISO = 2,
    SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION = 4,
    SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS = 8
};

// 所有结构先清零、填写 version=1/struct_size。请求温度默认 6500，crop 为 0/0/1/1。
// 输出必须为空；核心只写已知前缀，扩展尾部保持不变。调用方串行使用 session。
// 输入仅借用；输出不得修改 owner_token/内部指针或单独 free。release 可重复调用。
// probe 返回 UNSUPPORTED/NOT_HDR 才表示普通 JPEG/HEIF；损坏或不支持的 HDR 不能回落为 SDR 导入，唯一例外是没有 HDR 编辑的客户端显式调用 sony2fuji_load_display_sdr_base。
sony2fuji_status sony2fuji_hdr_probe(const char* path, sony2fuji_hdr_source_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_probe_look(const char* path, sony2fuji_hdr_look_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
// HDR 进度回调：completed ∈ [0, total]（total > 0），仅在同步进入核心 API 的调用方线程触发。
typedef void (*sony2fuji_hdr_progress_callback)(
    void* context,
    uint32_t completed,
    uint32_t total);
sony2fuji_status sony2fuji_session_set_hdr_progress_callback(sony2fuji_session* session,
    sony2fuji_hdr_progress_callback callback, void* context);

sony2fuji_status sony2fuji_hdr_decode(const char* path, const sony2fuji_hdr_decode_options_v1* options,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
// 允许绑定可选会话以支持解码进度与取消；session 为 NULL 时等价于 sony2fuji_hdr_decode。
sony2fuji_status sony2fuji_hdr_decode_with_session(sony2fuji_session* session, const char* path,
    const sony2fuji_hdr_decode_options_v1* options, sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
// Explicit camera RAW development. Probe inspects the header only and does not hash
// or unpack the file. Decode returns the oriented canvas with source_sha256 zero.
// Camera RAW exports require metadata_source_path == NULL; source stamp checks bracket decode.
// Pass the base of sony2fuji_hdr_camera_source_info_v1 to also get sensor capabilities.
// The unversioned probe uses the same Legacy canvas as a default session.
sony2fuji_status sony2fuji_hdr_probe_camera_raw(const char* path, sony2fuji_hdr_source_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
// Probe a saved edit's canvas. Processing versions 1 and 2 retain legacy Sony
// framing; set the same version on the session before decoding.
sony2fuji_status sony2fuji_hdr_probe_camera_raw_with_processing(const char* path, sony2fuji_processing_version processing,
    sony2fuji_hdr_source_info_v1* info, sony2fuji_hdr_diagnostic_v1* diagnostic);
// Compile only the D65 camera matrices and model identity. The caller owns the
// blob and releases it with sony2fuji_release_blob.
sony2fuji_status sony2fuji_compile_hdr_camera_dcp(const void* data, size_t size_bytes,
    sony2fuji_blob* out_blob, sony2fuji_dcp_error* out_reason);
sony2fuji_status sony2fuji_hdr_probe_camera_profile(const char* path, sony2fuji_hdr_camera_profile_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
// PREVIEW requires a positive long edge. A session supplies the processing version,
// cancellation and GPU policy. A null session uses Legacy framing for both decode
// functions below. Release the result with sony2fuji_hdr_release_pair.
sony2fuji_status sony2fuji_hdr_decode_camera_raw(sony2fuji_session* session, const char* path,
    const sony2fuji_hdr_decode_options_v1* options, sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_decode_camera_raw_with_development(sony2fuji_session* session, const char* path,
    const sony2fuji_hdr_decode_options_v1* options, const sony2fuji_hdr_camera_development_v1* development,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
// Explicit opt-in for calibrated Bayer sources. Configure a hardware AI session
// with sony2fuji_session_set_ai_denoise before calling either function. Preparation
// writes a separate RAW-only cache; decoding consumes it without running inference.
// The GPU availability query does not validate the model package or source.
int32_t sony2fuji_hdr_camera_ai_available(void);
// The 64-digit key identifies the source, model, hardware runtime and Bayer
// protocol. The caller supplies at least 65 bytes; a key does not imply readiness.
sony2fuji_status sony2fuji_hdr_camera_ai_key(sony2fuji_session* session, const char* path,
    char* key, uint32_t capacity, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_prepare_camera_raw_ai(sony2fuji_session* session, const char* path,
    sony2fuji_ai_progress_callback progress, void* context, sony2fuji_hdr_diagnostic_v1* diagnostic);
// HDR AI accepts camera development v1 with FBDD off. A missing cache returns AI_NOT_READY.
sony2fuji_status sony2fuji_hdr_decode_camera_raw_with_ai(sony2fuji_session* session, const char* path,
    const sony2fuji_hdr_decode_options_v1* options, const sony2fuji_hdr_camera_development_v1* development,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
// 显式 ProRAW 路径，DNG SDK 显影配置 v2；PREVIEW 的 long_edge 为 1...2048。
// temporary_root 是现有可写缓存目录；成功、失败和取消均回收本次解码文件。
sony2fuji_status sony2fuji_hdr_probe_proraw(const char* path, sony2fuji_hdr_source_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
// Probes an Apple LinearRaw ProRAW DNG via Core Image (Apple-only; UNSUPPORTED elsewhere).
sony2fuji_status sony2fuji_hdr_probe_apple_proraw(
    const char* path,
    sony2fuji_hdr_source_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);
sony2fuji_status sony2fuji_hdr_decode_proraw(sony2fuji_session* session, const char* path,
    const sony2fuji_hdr_decode_options_v1* options, const char* temporary_root,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
// 完整来源由原生后端分块读取；config 的路径和 SHA 必须对应冻结的原片。
// source_sha256 全零表示调用方未预冻结：导出在内部单次读取时自采摘要并贯穿发布校验。
sony2fuji_status sony2fuji_hdr_export_proraw(sony2fuji_session* session, const char* source_path,
    const sony2fuji_hdr_request_v1* request, const sony2fuji_hdr_export_config_v1* config,
    uint32_t keep_hdr, const char* temporary_root, const char* path,
    sony2fuji_hdr_stream_result_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
// 只计算已定向原片的几何输出尺寸，不解码或分配像素；失败时保留两个输出值。
sony2fuji_status sony2fuji_hdr_geometry_size(uint32_t native_width, uint32_t native_height,
    const sony2fuji_hdr_request_v1* request, uint32_t* width, uint32_t* height,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_render(sony2fuji_session* session, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request, sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
// Encodes a linear-sRGB RGB32F `sony2fuji_hdr_buffer_v1` (e.g. `edited.sdr`) into
// display-sRGB RGBA16 in `out_rgba16`. Pass a zero-initialized or previously released
// buffer; release with `sony2fuji_release_buffer`.
sony2fuji_status sony2fuji_hdr_encode_rgba16(
    const sony2fuji_hdr_buffer_v1* source,
    sony2fuji_buffer* out_rgba16
);
// Parallel HDR->SDR display-8 encoders matching `sony2fuji::hdr::srgbToUInt8`.
// Unlike `sony2fuji_hdr_encode_rgba16`, non-finite floats (NaN / +-Inf) are rejected
// with `SONY2FUJI_STATUS_INVALID_ARGUMENT`.
sony2fuji_status sony2fuji_hdr_encode_rgba8(
    const sony2fuji_hdr_buffer_v1* source,
    sony2fuji_buffer* out_rgba8
);
sony2fuji_status sony2fuji_hdr_encode_bgra8(
    const sony2fuji_hdr_buffer_v1* source,
    sony2fuji_buffer* out_bgra8
);
sony2fuji_status sony2fuji_hdr_encode_rgba8_into(
    const sony2fuji_hdr_buffer_v1* source,
    void* dst,
    uint64_t dst_size_bytes,
    uint64_t dst_stride_bytes
);

// HDR luminance histogram of a linear-sRGB RGB32F buffer (at most 200,000,000 pixels).
// Rec.709 luminance is evaluated in double precision and binned over [-8, +8] EV at
// 16 bins per EV into the caller's SONY2FUJI_HDR_LUMINANCE_BINS counters; luminance <= 0
// counts in bin 0. above_white counts luminance > 1 and peak_luminance is max(1, luminance)
// rounded to float. Non-finite samples return SONY2FUJI_STATUS_INVALID_ARGUMENT; outputs are
// written only on success.
#define SONY2FUJI_HDR_LUMINANCE_BINS 256u
sony2fuji_status sony2fuji_hdr_analyze_luminance(
    const sony2fuji_hdr_buffer_v1* image,
    uint32_t* ev_bins,
    uint32_t* above_white,
    float* peak_luminance
);

// Flags for sony2fuji_hdr_display_into, combined with bitwise OR into its uint32_t argument.
// Without SDR or FALSE_COLOR the HDR plane is shown and luminance above 1 is compressed by a
// shoulder that maps content_headroom onto display_headroom (non-finite -> 1, clamped to
// [1, 65504]); display_headroom <= 1 shows SDR.
// Valid combinations:
// - RGBA16F output (BGRA8_SRGB clear): any of SDR, FALSE_COLOR, P3, CLAMP_SDR.
//   FALSE_COLOR is a monitoring view of the HDR plane: its fixed band colours are emitted as is,
//   whatever SDR, P3 or CLAMP_SDR say, so a client can pass its presentation flags unchanged.
// - BGRA8_SRGB output: requires SDR or FALSE_COLOR (8-bit sRGB cannot hold the extended HDR
//   presentation) and excludes P3 (P3 values under sRGB encoding are meaningless).
// Unknown bits and other combinations return SONY2FUJI_STATUS_INVALID_ARGUMENT.
typedef enum sony2fuji_hdr_display_flag {
    SONY2FUJI_HDR_DISPLAY_SDR = 1,          // show the SDR plane
    SONY2FUJI_HDR_DISPLAY_FALSE_COLOR = 2,  // luminance bands of the HDR plane; sdr may be NULL
    SONY2FUJI_HDR_DISPLAY_P3 = 4,           // linear Display P3 output instead of linear sRGB
    SONY2FUJI_HDR_DISPLAY_CLAMP_SDR = 8,    // clamp the shown SDR plane to [0, 1]
    SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB = 16   // sRGB-encoded opaque BGRA8 instead of linear RGBA16F (alpha 1)
} sony2fuji_hdr_display_flag;
// Maps an HDR/SDR pair of equal size (linear-sRGB RGB32F, at most 200,000,000 pixels) into the
// caller's dst: 8 bytes per pixel for RGBA16F, 4 for BGRA8. content_headroom must be finite and
// >= 1. Invalid arguments or non-finite samples return SONY2FUJI_STATUS_INVALID_ARGUMENT; an
// RGBA16F channel beyond +-65504 returns SONY2FUJI_STATUS_PROCESSING_ERROR. dst is undefined
// after a failure.
sony2fuji_status sony2fuji_hdr_display_into(
    const sony2fuji_hdr_buffer_v1* hdr,
    const sony2fuji_hdr_buffer_v1* sdr,
    float display_headroom,
    float content_headroom,
    uint32_t flags,
    void* dst,
    uint64_t dst_size_bytes,
    uint64_t dst_stride_bytes
);
// 捕获几何调整后的 HDR，在自然饱和度之后、HSL/分级/外观之前取样。
// 使用 sony2fuji_hsl_probe_sample/destroy；RGB 为扩展线性 sRGB，
// hsl[2] 为有界坐标 Y/(1+Y)，不修改来源或渲染结果。
sony2fuji_status sony2fuji_hdr_create_hsl_probe(sony2fuji_session* session, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request, uint64_t source_revision, uint64_t request_revision,
    sony2fuji_hsl_probe** out_probe, sony2fuji_hdr_diagnostic_v1* diagnostic);
// 对长边不超过 2048 的源主图按相对白平衡测光，返回绝对曝光值。失败保留 exposure_ev。
sony2fuji_status sony2fuji_hdr_estimate_auto_exposure(const sony2fuji_hdr_image_pair_v1* source,
    float temperature, float tint, float* exposure_ev, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_export_jpeg(const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1* config, const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_export_jpeg_with_session(sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* image, const sony2fuji_hdr_export_config_v1* config,
    const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic);
// Adaptive HDR HEIF with an 8-bit SDR primary image and ISO gain map.
// The same export config uses SONY2FUJI_HDR_METADATA_ISO for this container.
// Apple availability requires a successful in-memory encode and gain-map readback on the current runtime.
uint32_t sony2fuji_hdr_heif_export_available(void);
sony2fuji_status sony2fuji_hdr_export_heif(const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1* config, const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_export_heif_with_session(sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* image, const sony2fuji_hdr_export_config_v1* config,
    const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_export_sdr(const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_sdr_export_config_v1* config, const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_export_sdr_with_session(sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* image, const sony2fuji_hdr_sdr_export_config_v1* config,
    const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic);
// 跨平台流式 JPEG 导出。keep_hdr=1 为 ISO/XMP HDR JPEG，0 为 sRGB SDR JPEG。
// config 必须指定冻结的原片路径和 SHA-256；temporary_root 必须是可写现有目录。
// 先颜色、后几何、再 resize，完整成功后才原子替换单个目标。失败清空 result 并保留旧目标。
// session 提供 CPU/GPU policy 和取消回调；codec 内取消延迟到其返回后、发布之前生效。
sony2fuji_status sony2fuji_hdr_export_stream(sony2fuji_session* session,
    const sony2fuji_hdr_stream_source_v1* source, const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_export_config_v1* config, uint32_t keep_hdr, const char* temporary_root,
    const char* path, sony2fuji_hdr_stream_result_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
enum { SONY2FUJI_HDR_TILED_HEIF = 1, SONY2FUJI_HDR_TILED_SDR_DNG = 2 };
// Apple 分块导出：source/stream 均为 NULL 时从冻结的 HDR JPEG/HEIF 原片逐行读取。
// 非 NULL source 必须是该 source_path 已完整显影的 owned FINAL camera RAW pair，
// 原始尺寸与画布一致，config.metadata_source_path 必须为 NULL；不改变 RAW 显影算法。
// 非 NULL stream 复用完整 FINAL 行源契约（如 ProRAW），不得同时提供 source。
// HEIF 使用 ISO metadata policy；DNG 仅烘焙 SDR，不复制原相机校准/EXIF。
// 完整源与渲染中间结果使用 temporary_root 下的私有文件；成功只原子发布一个成片。
sony2fuji_status sony2fuji_hdr_export_tiled(sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source, const sony2fuji_hdr_stream_source_v1* stream, const char* source_path,
    const sony2fuji_hdr_request_v1* request, const sony2fuji_hdr_export_config_v1* config,
    uint32_t output_format, const char* temporary_root, const char* path,
    sony2fuji_hdr_stream_result_v1* result, sony2fuji_hdr_diagnostic_v1* diagnostic);
typedef struct sony2fuji_hdr_roi_v1 {
    uint32_t version;
    uint32_t struct_size;
    double norm_x0;
    double norm_y0;
    double norm_x1;
    double norm_y1;
    uint32_t max_output_long_edge;
    float base_content_headroom;
    uint32_t source_x0;
    uint32_t source_y0;
    uint32_t full_source_width;
    uint32_t full_source_height;
} sony2fuji_hdr_roi_v1;

typedef struct sony2fuji_hdr_roi_result_v1 {
    uint32_t version;
    uint32_t struct_size;
    uint32_t native_x0;
    uint32_t native_y0;
    uint32_t native_x1;
    uint32_t native_y1;
    uint32_t full_native_width;
    uint32_t full_native_height;
    uint32_t is_proxy;
} sony2fuji_hdr_roi_result_v1;

typedef struct sony2fuji_hdr_roi_source_bounds_v1 {
    uint32_t version;
    uint32_t struct_size;
    uint32_t source_x0;
    uint32_t source_y0;
    uint32_t source_x1;
    uint32_t source_y1;
    uint32_t native_x0;
    uint32_t native_y0;
    uint32_t native_x1;
    uint32_t native_y1;
    uint32_t full_native_width;
    uint32_t full_native_height;
    uint32_t output_width;
    uint32_t output_height;
} sony2fuji_hdr_roi_source_bounds_v1;

sony2fuji_status sony2fuji_hdr_roi_source_bounds(uint32_t native_width, uint32_t native_height,
    const sony2fuji_hdr_request_v1* request, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds, sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_render_roi(sony2fuji_session* session, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_render_camera_raw_roi(sony2fuji_session* session, const char* file,
    const sony2fuji_hdr_camera_development_v1* development, uint32_t use_ai,
    const sony2fuji_hdr_request_v1* request, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
sony2fuji_status sony2fuji_hdr_render_file_roi(sony2fuji_session* session, const char* file,
    const sony2fuji_hdr_request_v1* request, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic);
void sony2fuji_hdr_clear_session_cache(sony2fuji_session* session);

void sony2fuji_hdr_release_pair(sony2fuji_hdr_image_pair_v1* image);

/* Returns 1 and writes the byte counts from the most recent HDR memory-admission
   failure on the calling thread, or 0 if the last HDR call on this thread did not
   report a memory shortfall. Both output pointers are optional and zeroed when 0. */
int32_t sony2fuji_hdr_get_last_memory_shortfall(
    uint64_t* out_needed_bytes,
    uint64_t* out_available_bytes
);

/* Formats a (needed_bytes, available_bytes) memory shortfall pair using canonical
   binary MiB/GiB units into caller-provided UTF-8 buffers. */
sony2fuji_status sony2fuji_hdr_format_memory_pair(
    uint64_t needed_bytes,
    uint64_t available_bytes,
    char* out_needed,
    uint32_t needed_capacity,
    char* out_available,
    uint32_t available_capacity
);

#define SONY2FUJI_HDR_RENDER_OPTIONS_V1_VERSION 1u
typedef struct sony2fuji_hdr_render_options_v1 {
    uint32_t version;
    uint32_t struct_size;
    uint32_t intent;
    uint32_t long_edge;
} sony2fuji_hdr_render_options_v1;

sony2fuji_status sony2fuji_hdr_geometry_size_json(
    uint32_t native_width,
    uint32_t native_height,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    uint32_t* width,
    uint32_t* height,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_roi_source_bounds_json(
    uint32_t full_source_width,
    uint32_t full_source_height,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_roi_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_camera_raw_roi_json(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_file_roi_json(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_decode_camera_raw_json(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_export_stream_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_stream_source_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keep_hdr,
    const char* temporary_root,
    const char* path,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_export_tiled_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_stream_source_v1* stream,
    const char* source_path,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t output_format,
    const char* temporary_root,
    const char* path,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_export_proraw_json(
    sony2fuji_session* session,
    const char* source_path,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keep_hdr,
    const char* temporary_root,
    const char* path,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_export_apple_proraw_json(
    sony2fuji_session* session,
    const char* source_path,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keep_hdr,
    const char* temporary_root,
    const char* path,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_create_hsl_probe_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    const char* edit_state_json,
    uint64_t source_revision,
    uint64_t request_revision,
    sony2fuji_hsl_probe** out_probe,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_committed(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_roi_committed(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_camera_raw_roi_committed(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_render_options_v1* options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_file_roi_committed(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_render_options_v1* options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_decode_camera_raw_committed(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_geometry_size_committed(
    const sony2fuji_session* session,
    uint32_t native_width,
    uint32_t native_height,
    const sony2fuji_hdr_render_options_v1* options,
    uint32_t* width,
    uint32_t* height,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_roi_source_bounds_committed(
    const sony2fuji_session* session,
    uint32_t full_source_width,
    uint32_t full_source_height,
    const sony2fuji_hdr_render_options_v1* options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_create_hsl_probe_committed(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options,
    uint64_t source_revision,
    uint64_t request_revision,
    sony2fuji_hsl_probe** out_probe,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_display_surface(
    const sony2fuji_hdr_buffer_v1* hdrPlane,
    const sony2fuji_hdr_buffer_v1* sdrPlane,
    float display_headroom,
    float content_headroom,
    uint32_t flags,
    const sony2fuji_gpu_surface_desc_v1* target_surface
);

/* Camera RAW HDR decode with deferred on-demand SDR plane (result->sdr is zeroed until requested). */
sony2fuji_status sony2fuji_hdr_decode_camera_raw_lazy_json(
    sony2fuji_session* session,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

/* Materialize or borrow the SDR plane for a pair (thread-safe; lifetime tied to pair->owner_token). */
sony2fuji_status sony2fuji_hdr_ensure_sdr(
    const sony2fuji_hdr_image_pair_v1* pair,
    sony2fuji_hdr_buffer_v1* out_sdr,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

/* Render and export directly one plane at a time without retaining both edited full-size planes. */
sony2fuji_status sony2fuji_hdr_render_export_jpeg_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    float* out_edited_headroom,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_export_heif_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    float* out_edited_headroom,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

sony2fuji_status sony2fuji_hdr_render_export_sdr_json(
    sony2fuji_session* session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_sdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

/* Stream an HDR raster file (HDR JPEG / HDR HEIF) directly through row decoding
   and the Ultra HDR JPEG encoder without retaining full-resolution float planes. */
sony2fuji_status sony2fuji_hdr_export_raster_stream_json(
    sony2fuji_session* session,
    const char* source_path,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keep_hdr,
    const char* temporary_root,
    const char* path,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
);

#ifdef __cplusplus
}
#endif
