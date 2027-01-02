using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json;
using RawLab.Windows;

internal static class AbiLayoutChecks
{
    private sealed record UnrolledArray(
        string CField,
        IReadOnlyList<string> ClrFields,
        string? ElementCStruct = null,
        int ElementBytes = 0);

    private sealed record ReservedFieldSpec(
        string ClrField,
        int StartOffset,
        int EndOffset,
        string Reason);

    private sealed record StructMapping(
        Type ClrType,
        IReadOnlyDictionary<string, string> Fields,
        string? PrefixEndField = null,
        IReadOnlyList<UnrolledArray>? UnrolledArrays = null,
        IReadOnlyList<ReservedFieldSpec>? ReservedFields = null,
        string? FlattenedBaseCStruct = null);

    private static readonly HashSet<string> UnmappedInNative = new(StringComparer.Ordinal)
    {
        "sony2fuji_curve_point",
        "sony2fuji_detail_coverage_query_v1",
        "sony2fuji_fast_gpu_query_v1",
        "sony2fuji_gpu_execution_report_v1",
        "sony2fuji_hdr_request_v1",
        "sony2fuji_hdr_request_v2",
        "sony2fuji_hdr_request_v3",
        "sony2fuji_hdr_request_v4",
        "sony2fuji_hdr_request_v5",
        "sony2fuji_hdr_request_v6",
        "sony2fuji_hdr_request_v7",
        "sony2fuji_hdr_request_v8",
        "sony2fuji_hdr_request_v9",
        "sony2fuji_hdr_roi_result_v1",
        "sony2fuji_hdr_roi_source_bounds_v1",
        "sony2fuji_hdr_roi_v1",
        "sony2fuji_lens_metadata",
        "sony2fuji_lens_profile_v2",
        "sony2fuji_pyramid_config_v1",
        "sony2fuji_pyramid_tile_v1",
        "sony2fuji_sony_focus_overlay_box",
        "sony2fuji_sony_focus_render_decision",
        "sony2fuji_sony_focus_state",
        "sony2fuji_sony_focus_tap_point",
        "sony2fuji_sony_legacy_object_info",
        "sony2fuji_sony_live_frame_bounds",
        "sony2fuji_sony_live_view_frame",
        "sony2fuji_sony_mobile_asset_info",
        "sony2fuji_sony_property_info",
        "sony2fuji_sony_ptpip_event",
        "sony2fuji_sony_ptpip_header",
        "sony2fuji_sony_ptpip_response",
        "sony2fuji_sony_ptpip_start_data",
        "sony2fuji_tone_curve_set_v3_config",
        "sony2fuji_viewport_roi",
        "sony2fuji_viewport_roi_result",
    };

    private static readonly HashSet<string> UnboundAbiFunctions = new(StringComparer.Ordinal)
    {
        "sony2fuji_ai_hardware_available",
        "sony2fuji_analog_set_assets_dir",
        "sony2fuji_compile_dcp",
        "sony2fuji_compile_hdr_camera_dcp",
        "sony2fuji_compute_histogram",
        "sony2fuji_default_new_tone_curve_algorithm",
        "sony2fuji_detail_overlay_covers",
        "sony2fuji_extract_capture_metadata_json",
        "sony2fuji_geometry_output_size",
        "sony2fuji_hdr_camera_ai_available",
        "sony2fuji_hdr_clear_session_cache",
        "sony2fuji_hdr_create_hsl_probe",
        "sony2fuji_hdr_decode_camera_raw",
        "sony2fuji_hdr_decode_camera_raw_with_ai",
        "sony2fuji_hdr_decode_camera_raw_with_development",
        "sony2fuji_hdr_decode_with_session",
        "sony2fuji_hdr_encode_rgba16",
        "sony2fuji_hdr_encode_rgba8_into",
        "sony2fuji_hdr_ensure_sdr",
        "sony2fuji_hdr_export_apple_proraw_json",
        "sony2fuji_hdr_export_heif",
        "sony2fuji_hdr_export_heif_with_session",
        "sony2fuji_hdr_export_jpeg_with_session",
        "sony2fuji_hdr_export_proraw",
        "sony2fuji_hdr_export_sdr_with_session",
        "sony2fuji_hdr_export_stream",
        "sony2fuji_hdr_export_stream_json",
        "sony2fuji_hdr_export_tiled",
        "sony2fuji_hdr_export_tiled_json",
        "sony2fuji_hdr_geometry_size",
        "sony2fuji_hdr_heif_export_available",
        "sony2fuji_hdr_probe_apple_proraw",
        "sony2fuji_hdr_probe_camera_raw",
        "sony2fuji_hdr_render",
        "sony2fuji_hdr_render_camera_raw_roi",
        "sony2fuji_hdr_render_camera_raw_roi_json",
        "sony2fuji_hdr_render_export_heif_json",
        "sony2fuji_hdr_render_file_roi",
        "sony2fuji_hdr_render_file_roi_json",
        "sony2fuji_hdr_render_roi",
        "sony2fuji_hdr_render_roi_json",
        "sony2fuji_hdr_roi_source_bounds",
        "sony2fuji_hdr_roi_source_bounds_json",
        "sony2fuji_inspect_sdr_jpeg_mpf",
        "sony2fuji_load_display_sdr_base",
        "sony2fuji_preview_lut_compatibility",
        "sony2fuji_process",
        "sony2fuji_pyramid_level",
        "sony2fuji_pyramid_level0_grid",
        "sony2fuji_pyramid_tiles",
        "sony2fuji_sample_tone_curve",
        "sony2fuji_sample_tone_curve_v3",
        "sony2fuji_session_create_hsl_probe",
        "sony2fuji_session_estimate_auto_exposure",
        "sony2fuji_session_get_gpu_execution_report",
        "sony2fuji_session_get_lens_report",
        "sony2fuji_session_get_raw_decode_count",
        "sony2fuji_session_get_raw_noise_reduction_support",
        "sony2fuji_session_get_raw_white_balance",
        "sony2fuji_session_get_viewport_roi_result",
        "sony2fuji_session_inspect_lens_metadata",
        "sony2fuji_session_inspect_lens_metadata_v2",
        "sony2fuji_session_inspect_lens_v2",
        "sony2fuji_session_migrate_processing",
        "sony2fuji_session_prepare_ai",
        "sony2fuji_session_render_rgba16",
        "sony2fuji_session_render_rgba16_with_options",
        "sony2fuji_session_sample_wb_probe",
        "sony2fuji_session_set_ai_denoise_blend",
        "sony2fuji_session_set_atmosphere",
        "sony2fuji_session_set_chroma_denoise",
        "sony2fuji_session_set_color_grading",
        "sony2fuji_session_set_color_grading_v2",
        "sony2fuji_session_set_display_lens_metadata",
        "sony2fuji_session_set_geometry",
        "sony2fuji_session_set_hdr_progress_callback",
        "sony2fuji_session_set_hsl",
        "sony2fuji_session_set_interactive_preview",
        "sony2fuji_session_set_lens_correction",
        "sony2fuji_session_set_lens_correction_v2",
        "sony2fuji_session_set_perspective",
        "sony2fuji_session_set_photo_effects",
        "sony2fuji_session_set_processing_version",
        "sony2fuji_session_set_raw_exposure_mode",
        "sony2fuji_session_set_raw_noise_reduction",
        "sony2fuji_session_set_tone_controls",
        "sony2fuji_session_set_tone_curve",
        "sony2fuji_session_set_tone_curves",
        "sony2fuji_session_set_tone_curves_v2",
        "sony2fuji_session_set_viewport_preview",
        "sony2fuji_session_set_viewport_roi",
        "sony2fuji_session_set_wavelet_denoise",
        "sony2fuji_session_set_x3f_mode",
        "sony2fuji_session_supports_fast_full_res_gpu",
        "sony2fuji_sony_compute_focus_overlay_box",
        "sony2fuji_sony_device_info_firmware",
        "sony2fuji_sony_device_info_free",
        "sony2fuji_sony_device_info_manufacturer",
        "sony2fuji_sony_device_info_model",
        "sony2fuji_sony_device_info_operations",
        "sony2fuji_sony_device_info_serial",
        "sony2fuji_sony_focus_point_from_tap",
        "sony2fuji_sony_focus_state_init",
        "sony2fuji_sony_focus_state_on_cancel_start",
        "sony2fuji_sony_focus_state_on_capture_or_param_start",
        "sony2fuji_sony_focus_state_on_focus_finished",
        "sony2fuji_sony_focus_state_on_live_changed",
        "sony2fuji_sony_focus_state_on_live_frame",
        "sony2fuji_sony_focus_state_on_properties",
        "sony2fuji_sony_focus_state_on_tap",
        "sony2fuji_sony_focus_state_on_tick",
        "sony2fuji_sony_focus_state_on_timeout",
        "sony2fuji_sony_focus_state_reset",
        "sony2fuji_sony_focus_state_resolve_render",
        "sony2fuji_sony_import_bind_listing_json",
        "sony2fuji_sony_import_parse_capture_date_ms",
        "sony2fuji_sony_import_sample_offsets",
        "sony2fuji_sony_import_scan_json",
        "sony2fuji_sony_is_photo_filename",
        "sony2fuji_sony_is_valid_photo_filename",
        "sony2fuji_sony_legacy_object_free",
        "sony2fuji_sony_legacy_object_get",
        "sony2fuji_sony_mobile_page_asset_at",
        "sony2fuji_sony_mobile_page_asset_count",
        "sony2fuji_sony_mobile_page_cursor",
        "sony2fuji_sony_mobile_page_entry_count",
        "sony2fuji_sony_mobile_page_free",
        "sony2fuji_sony_normalized_focus_square_ratio",
        "sony2fuji_sony_parse_device_info",
        "sony2fuji_sony_parse_legacy_object",
        "sony2fuji_sony_parse_live_frame_bounds",
        "sony2fuji_sony_parse_live_view_frames",
        "sony2fuji_sony_parse_mobile_page",
        "sony2fuji_sony_parse_properties",
        "sony2fuji_sony_parse_remote_descriptor",
        "sony2fuji_sony_parse_slot_photo_count",
        "sony2fuji_sony_parse_wifi_credential",
        "sony2fuji_sony_property_accepts",
        "sony2fuji_sony_property_options",
        "sony2fuji_sony_property_table_can_cancel_touch_focus",
        "sony2fuji_sony_property_table_choices_at",
        "sony2fuji_sony_property_table_count",
        "sony2fuji_sony_property_table_find",
        "sony2fuji_sony_property_table_focus_indication",
        "sony2fuji_sony_property_table_free",
        "sony2fuji_sony_property_table_get_at",
        "sony2fuji_sony_property_table_resolve_focus_target",
        "sony2fuji_sony_property_table_text_at",
        "sony2fuji_sony_ptpip_build_end_data",
        "sony2fuji_sony_ptpip_build_init_cmd",
        "sony2fuji_sony_ptpip_build_init_evt",
        "sony2fuji_sony_ptpip_build_op_req",
        "sony2fuji_sony_ptpip_build_probe_resp",
        "sony2fuji_sony_ptpip_build_start_data",
        "sony2fuji_sony_ptpip_parse_event",
        "sony2fuji_sony_ptpip_parse_header",
        "sony2fuji_sony_ptpip_parse_init_cmd_ack",
        "sony2fuji_sony_ptpip_parse_response",
        "sony2fuji_sony_ptpip_parse_start_data",
        "sony2fuji_sony_remote_descriptor_controls",
        "sony2fuji_sony_remote_descriptor_free",
        "sony2fuji_sony_remote_descriptor_properties",
        "sony2fuji_sony_session_begin_download",
        "sony2fuji_sony_session_begin_finish",
        "sony2fuji_sony_session_begin_handshake",
        "sony2fuji_sony_session_begin_keep_alive",
        "sony2fuji_sony_session_begin_list_assets",
        "sony2fuji_sony_session_begin_preview",
        "sony2fuji_sony_session_create",
        "sony2fuji_sony_session_destroy",
        "sony2fuji_sony_session_feed_cmd",
        "sony2fuji_sony_session_feed_evt",
        "sony2fuji_sony_session_get_assets_json",
        "sony2fuji_sony_session_get_result_blob",
        "sony2fuji_sony_session_last_error",
        "sony2fuji_sony_session_notify_evt_opened",
        "sony2fuji_sony_session_step",
        "sony2fuji_sony_session_take_cmd_outgoing",
        "sony2fuji_sony_session_take_evt_outgoing",
        "sony2fuji_sony_ssh_constant_time_equals",
        "sony2fuji_sony_ssh_is_permitted_host_ipv4",
        "sony2fuji_sony_ssh_normalize_fingerprint",
        "sony2fuji_sony_ssh_parse_public_key_fingerprint",
        "sony2fuji_sony_tap_focus_side",
        "sony2fuji_sony_validate_photo_header",
        "sony2fuji_status_message",
    };

    private static readonly HashSet<string> LocalNativeEntryPoints = new(StringComparer.Ordinal)
    {
        "rawlab_preview",
        "rawlab_thumbnail",
        // sony2fuji_subject_mask.h 不在共用的 ABI 清单里，由 SubjectMaskPictureTests 用真实调用检查。
        "sony2fuji_subject_mask_available",
        "sony2fuji_subject_mask_catalog_key",
        "sony2fuji_subject_mask_detect_on",
        "sony2fuji_subject_mask_release",
        "sony2fuji_subject_lens_mark",
        // sony2fuji_object_mask.h 不在共用的 ABI 清单里，由 ObjectMaskModelTests 用真实调用与结构体大小检查。
        "sony2fuji_object_mask_available",
        "sony2fuji_object_mask_catalog_key",
        "sony2fuji_object_session_open",
        "sony2fuji_object_session_select",
        "sony2fuji_object_session_refine",
        "sony2fuji_object_session_idle",
        "sony2fuji_object_session_close",
        "sony2fuji_object_result_release",
        // sony2fuji_agent_mask_edit.h 不在共用的 ABI 清单里，由 AgentRasterMaskTests 用真实调用检查。
        "sony2fuji_apply_agent_mask_edit",
        // sony2fuji_photo_identity.h 与 sony2fuji_store_backup.h 不在共用的 ABI 清单里，由 PhotoIdentityPersistenceTests 用真实调用检查。
        "sony2fuji_photo_fingerprint_file",
        "sony2fuji_edits_resolve",
        "sony2fuji_edits_resolve_decision",
        "sony2fuji_edits_list_index",
        "sony2fuji_edits_backfill_step",
        "sony2fuji_store_backup_if_due",
        "sony2fuji_store_take_recovery_notice",
        // sony2fuji_auto_adjust.h 不在共用的 ABI 清单里，由下面 LocalNativeStructSizes 与 AutoAdjustTests 核对结构体大小（56 字节）与真实调用。
        "sony2fuji_session_estimate_auto_adjust_json",
    };

    private static readonly Dictionary<Type, int> LocalNativeStructSizes = new()
    {
        [typeof(Native.AutoAdjustResultV1)] = 56,
    };

    private sealed record EnumTypeMirror(
        string CEnum,
        Type ClrType,
        string CPrefix,
        IReadOnlyDictionary<string, string>? Renamed = null,
        IReadOnlyCollection<string>? ClientOnly = null);

    private sealed record ConstantMirror(string CName, long Value, string Source);

    private static ConstantMirror Mirror(string cName, long value, [CallerArgumentExpression("value")] string source = "")
        => new(cName, value, source);

    private static readonly EnumTypeMirror[] EnumTypeMirrors =
    {
        new("sony2fuji_unsupported_reason", typeof(Native.UnsupportedReason), "SONY2FUJI_UNSUPPORTED_"),
        new("sony2fuji_gpu_fallback_reason", typeof(Native.GpuFallbackReason), "SONY2FUJI_GPU_FALLBACK_"),
        new("sony2fuji_wb_probe_availability", typeof(Native.WbProbeAvailability), "SONY2FUJI_WB_PROBE_"),
        new("sony2fuji_inspection_overlay_mode", typeof(Native.InspectionOverlayMode), "SONY2FUJI_INSPECTION_OVERLAY_"),
        new("sony2fuji_dcp_error", typeof(DcpErrorReason), "SONY2FUJI_DCP_ERROR_",
            Renamed: new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["SONY2FUJI_DCP_ERROR_INVALID_TONE_CURVE"] = nameof(DcpErrorReason.InvalidTone),
            }),
        new("sony2fuji_hsl_probe_availability", typeof(HslTargetAvailability), "SONY2FUJI_HSL_PROBE_",
            ClientOnly: new[] { nameof(HslTargetAvailability.Failed) }),
        new("sony2fuji_look_format", typeof(LookFormat), "SONY2FUJI_LOOK_"),
        new("sony2fuji_x3f_mode", typeof(X3fMode), "SONY2FUJI_X3F_"),
        new("sony2fuji_curve_mode", typeof(ToneCurveMode), "SONY2FUJI_CURVE_"),
        new("sony2fuji_intent", typeof(HDRIntent), "SONY2FUJI_INTENT_"),
        new("sony2fuji_gpu_surface_kind", typeof(Native.GpuSurfaceKind), "SONY2FUJI_GPU_SURFACE_"),
        new("sony2fuji_executor_stage_kind", typeof(Native.ExecutorStageKind), "SONY2FUJI_EXECUTOR_STAGE_"),
        new("sony2fuji_raw_cfa_kind", typeof(Native.RawCfaKind), "SONY2FUJI_RAW_CFA_",
            Renamed: new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["SONY2FUJI_RAW_CFA_XTRANS"] = nameof(Native.RawCfaKind.XTrans),
            }),
        new("sony2fuji_tiff_compression", typeof(Native.TiffCompression), "SONY2FUJI_TIFF_COMPRESSION_"),
        new("sony2fuji_xmp_kind", typeof(Native.XmpKind), "SONY2FUJI_XMP_KIND_"),
        new("sony2fuji_focus_point_status", typeof(Native.FocusPointStatus), "SONY2FUJI_FOCUS_POINT_"),
        new("sony2fuji_focus_point_source", typeof(Native.FocusPointSource), "SONY2FUJI_FOCUS_SOURCE_"),
        new("sony2fuji_focus_mode_kind", typeof(Native.FocusModeKind), "SONY2FUJI_FOCUS_MODE_"),
        new("sony2fuji_camera_input_profile_error", typeof(Native.CameraInputProfileError), "SONY2FUJI_INPUT_PROFILE_"),
        new("sony2fuji_scopes_flag", typeof(Native.ScopesFlag), "SONY2FUJI_SCOPES_"),
        new("sony2fuji_scope_tone_curve_sample_mode", typeof(Native.ScopeToneCurveSampleMode), "SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_"),
        new("sony2fuji_scope_trace_kind", typeof(Native.ScopeTraceKind), "SONY2FUJI_SCOPE_TRACE_"),
        new("sony2fuji_scope_trace_pixel_format", typeof(Native.ScopeTracePixelFormat), "SONY2FUJI_SCOPE_TRACE_PIXEL_"),
        new("sony2fuji_export_color_space", typeof(ExportColorSpace), "SONY2FUJI_EXPORT_COLOR_",
            Renamed: new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["SONY2FUJI_EXPORT_COLOR_PROPHOTO_RGB"] = nameof(ExportColorSpace.ProPhotoRgb),
            }),
        new("sony2fuji_jpeg_estimate_codec", typeof(Native.JpegEstimateCodec), "SONY2FUJI_ESTIMATE_"),
        new("sony2fuji_agent_skin_source", typeof(Native.AgentSkinSource), "SONY2FUJI_AGENT_SKIN_"),
        new("sony2fuji_capture_sharpening_auto_source", typeof(CaptureSharpeningAutoSource), "SONY2FUJI_CAPTURE_SHARPENING_AUTO_"),
        new("sony2fuji_file_kind", typeof(Native.FileKind), "SONY2FUJI_FILE_KIND_"),
        new("sony2fuji_file_container", typeof(Native.FileContainer), "SONY2FUJI_FILE_CONTAINER_"),
    };

    private static readonly ConstantMirror[] ConstantMirrors =
    {
        Mirror("SONY2FUJI_STATUS_OK", Native.StatusOk),
        Mirror("SONY2FUJI_STATUS_INVALID_ARGUMENT", Native.StatusInvalidArgument),
        Mirror("SONY2FUJI_STATUS_UNSUPPORTED", Native.StatusUnsupported),
        Mirror("SONY2FUJI_STATUS_IO_ERROR", Native.StatusIoError),
        Mirror("SONY2FUJI_STATUS_OUT_OF_MEMORY", Native.StatusOutOfMemory),
        Mirror("SONY2FUJI_STATUS_CANCELLED", Native.StatusCancelled),
        Mirror("SONY2FUJI_STATUS_OK", HDRNative.StatusOk),
        Mirror("SONY2FUJI_STATUS_UNSUPPORTED", HDRNative.StatusUnsupported),
        Mirror("SONY2FUJI_STATUS_OUT_OF_MEMORY", HDRNative.StatusOutOfMemory),
        Mirror("SONY2FUJI_STATUS_CANCELLED", HDRNative.StatusCancelled),
        Mirror("SONY2FUJI_PIXEL_RGBA8", Native.PixelFormatRgba8),
        Mirror("SONY2FUJI_PIXEL_RGBA16", Native.PixelFormatRgba16),
        Mirror("SONY2FUJI_PIXEL_BGRA8", Native.PixelFormatBgra8),
        Mirror("SONY2FUJI_TARGET_FILE", Native.OutputTargetFile),
        Mirror("SONY2FUJI_TARGET_BUFFER", Native.OutputTargetBuffer),
        Mirror("SONY2FUJI_TARGET_GPU_SURFACE", Native.OutputTargetGpuSurface),
        Mirror("SONY2FUJI_STATS_HISTOGRAM", Native.StatsHistogramFlag),
        Mirror("SONY2FUJI_STATS_CLIPPING", Native.StatsClippingFlag),
        Mirror("SONY2FUJI_HDR_DISPLAY_FALSE_COLOR", HDRNative.DisplayFalseColor),
        Mirror("SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB", HDRNative.DisplayBgra8Srgb),
        Mirror("SONY2FUJI_OUTPUT_JPEG", ExportFormat.Jpeg.NativeValue()),
        Mirror("SONY2FUJI_OUTPUT_PNG", ExportFormat.Png.NativeValue()),
        Mirror("SONY2FUJI_OUTPUT_DNG", ExportFormat.RenderedDng.NativeValue()),
        Mirror("SONY2FUJI_OUTPUT_TIFF", ExportFormat.Tiff.NativeValue()),
        Mirror("SONY2FUJI_COLOR_SRGB", ExportColorSpace.Srgb.NativeColorSpace()),
        Mirror("SONY2FUJI_COLOR_ADOBE_RGB", ExportColorSpace.AdobeRgb.NativeColorSpace()),
        Mirror("SONY2FUJI_COLOR_DISPLAY_P3", ExportColorSpace.DisplayP3.NativeColorSpace()),
        Mirror("SONY2FUJI_COLOR_PROPHOTO_RGB", ExportColorSpace.ProPhotoRgb.NativeColorSpace()),
        Mirror("SONY2FUJI_LUT_APPROXIMATE_BASE", Native.LutColorApproximateBase),
    };

    private static readonly Dictionary<string, StructMapping> Mappings = new(StringComparer.Ordinal)
    {
        ["sony2fuji_blob"] = new(
            typeof(Native.DcpBlob),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["data"] = nameof(Native.DcpBlob.Data),
                ["size_bytes"] = nameof(Native.DcpBlob.SizeBytes),
            }),
        ["sony2fuji_camera_input_profile_info"] = new(
            typeof(Native.CameraInputProfileInfo),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.CameraInputProfileInfo.Version),
                ["struct_size"] = nameof(Native.CameraInputProfileInfo.StructSize),
                ["error_code"] = nameof(Native.CameraInputProfileInfo.ErrorCode),
                ["calibration_count"] = nameof(Native.CameraInputProfileInfo.CalibrationCount),
                ["illuminant_1"] = nameof(Native.CameraInputProfileInfo.Illuminant1),
                ["illuminant_2"] = nameof(Native.CameraInputProfileInfo.Illuminant2),
                ["flags"] = nameof(Native.CameraInputProfileInfo.Flags),
                ["matches_raw"] = nameof(Native.CameraInputProfileInfo.MatchesRaw),
                ["raw_error_code"] = nameof(Native.CameraInputProfileInfo.RawErrorCode),
                ["default_black_render"] = nameof(Native.CameraInputProfileInfo.DefaultBlackRender),
                ["baseline_exposure_offset"] = nameof(Native.CameraInputProfileInfo.BaselineExposureOffset),
                ["sha256_hex"] = nameof(Native.CameraInputProfileInfo.Sha256Hex),
                ["unique_camera_model"] = nameof(Native.CameraInputProfileInfo.UniqueCameraModel),
                ["profile_name"] = nameof(Native.CameraInputProfileInfo.ProfileName),
                ["reserved"] = nameof(Native.CameraInputProfileInfo.Reserved),
            }),
        ["sony2fuji_request"] = new(
            typeof(Native.Request),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.Request.Version),
                ["struct_size"] = nameof(Native.Request.StructSize),
                ["input_path"] = nameof(Native.Request.InputPath),
                ["input_type"] = nameof(Native.Request.InputType),
                ["input_pixels"] = nameof(Native.Request.InputPixels),
                ["input_width"] = nameof(Native.Request.InputWidth),
                ["input_height"] = nameof(Native.Request.InputHeight),
                ["input_pixel_format"] = nameof(Native.Request.InputPixelFormat),
                ["input_color_space"] = nameof(Native.Request.InputColorSpace),
                ["input_is_linear"] = nameof(Native.Request.InputIsLinear),
                ["lut_path"] = nameof(Native.Request.LutPath),
                ["lut_strength"] = nameof(Native.Request.LutStrength),
                ["wb_mode"] = nameof(Native.Request.WbMode),
                ["wb_mul"] = nameof(Native.Request.Wb0),
                ["exposure_ev"] = nameof(Native.Request.ExposureEv),
                ["brightness"] = nameof(Native.Request.Brightness),
                ["contrast"] = nameof(Native.Request.Contrast),
                ["saturation"] = nameof(Native.Request.Saturation),
                ["temperature"] = nameof(Native.Request.Temperature),
                ["tint"] = nameof(Native.Request.Tint),
                ["highlights"] = nameof(Native.Request.Highlights),
                ["shadows"] = nameof(Native.Request.Shadows),
                ["tone_curve"] = nameof(Native.Request.ToneCurve),
                ["noise_reduction"] = nameof(Native.Request.NoiseReduction),
                ["sharpening"] = nameof(Native.Request.Sharpening),
                ["size_mode"] = nameof(Native.Request.SizeMode),
                ["target_width"] = nameof(Native.Request.TargetWidth),
                ["target_height"] = nameof(Native.Request.TargetHeight),
                ["long_edge"] = nameof(Native.Request.LongEdge),
                ["short_edge"] = nameof(Native.Request.ShortEdge),
                ["output_target"] = nameof(Native.Request.OutputTarget),
                ["output_path"] = nameof(Native.Request.OutputPath),
                ["output_format"] = nameof(Native.Request.OutputFormat),
                ["jpeg_quality"] = nameof(Native.Request.JpegQuality),
                ["intent"] = nameof(Native.Request.Intent),
                ["preview_long_edge"] = nameof(Native.Request.PreviewLongEdge),
            },
            UnrolledArrays: new[]
            {
                new UnrolledArray(
                    "wb_mul",
                    new[] { nameof(Native.Request.Wb0), nameof(Native.Request.Wb1), nameof(Native.Request.Wb2), nameof(Native.Request.Wb3) },
                    ElementBytes: sizeof(float)),
            }),
        ["sony2fuji_buffer"] = new(
            typeof(Native.Buffer),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["data"] = nameof(Native.Buffer.Data),
                ["size_bytes"] = nameof(Native.Buffer.Size),
                ["width"] = nameof(Native.Buffer.Width),
                ["height"] = nameof(Native.Buffer.Height),
                ["stride_bytes"] = nameof(Native.Buffer.Stride),
                ["pixel_format"] = nameof(Native.Buffer.PixelFormat),
            }),
        ["sony2fuji_gpu_config"] = new(
            typeof(Native.GpuConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.GpuConfig.Version),
                ["struct_size"] = nameof(Native.GpuConfig.StructSize),
                ["mode"] = nameof(Native.GpuConfig.Mode),
            }),
        ["sony2fuji_raw_source_info_v1"] = new(
            typeof(Native.RawSourceInfoV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.RawSourceInfoV1.Version),
                ["struct_size"] = nameof(Native.RawSourceInfoV1.StructSize),
                ["cfa_kind"] = nameof(Native.RawSourceInfoV1.CfaKind),
                ["capabilities"] = nameof(Native.RawSourceInfoV1.Capabilities),
            }),
        ["sony2fuji_recipe_wb_request"] = new(
            typeof(Native.RecipeWbRequest),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.RecipeWbRequest.Version),
                ["struct_size"] = nameof(Native.RecipeWbRequest.StructSize),
                ["input_path"] = nameof(Native.RecipeWbRequest.InputPath),
                ["processing_version"] = nameof(Native.RecipeWbRequest.ProcessingVersion),
                ["x3f_mode"] = nameof(Native.RecipeWbRequest.X3fMode),
                ["exposure_mode"] = nameof(Native.RecipeWbRequest.ExposureMode),
                ["recipe_active"] = nameof(Native.RecipeWbRequest.RecipeActive),
                ["recipe_strength"] = nameof(Native.RecipeWbRequest.RecipeStrength),
                ["custom_wb"] = nameof(Native.RecipeWbRequest.CustomWb),
                ["temperature"] = nameof(Native.RecipeWbRequest.Temperature),
                ["tint"] = nameof(Native.RecipeWbRequest.Tint),
            }),
        ["sony2fuji_recipe_wb_result"] = new(
            typeof(Native.RecipeWbResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.RecipeWbResult.Version),
                ["struct_size"] = nameof(Native.RecipeWbResult.StructSize),
                ["wb_mode"] = nameof(Native.RecipeWbResult.WbMode),
                ["temperature"] = nameof(Native.RecipeWbResult.Temperature),
                ["tint"] = nameof(Native.RecipeWbResult.Tint),
                ["camera_temperature"] = nameof(Native.RecipeWbResult.CameraTemperature),
                ["camera_tint"] = nameof(Native.RecipeWbResult.CameraTint),
                ["camera_calibrated"] = nameof(Native.RecipeWbResult.CameraCalibrated),
            }),
        ["sony2fuji_wavelet_denoise_config"] = new(
            typeof(Native.WaveletConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.WaveletConfig.Version),
                ["struct_size"] = nameof(Native.WaveletConfig.StructSize),
                ["enabled"] = nameof(Native.WaveletConfig.Enabled),
                ["luma"] = nameof(Native.WaveletConfig.Luma),
                ["chroma"] = nameof(Native.WaveletConfig.Chroma),
                ["coarse"] = nameof(Native.WaveletConfig.Coarse),
            }),
        ["sony2fuji_photo_effects_config"] = new(
            typeof(Native.PhotoEffectsConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.PhotoEffectsConfig.Version),
                ["struct_size"] = nameof(Native.PhotoEffectsConfig.StructSize),
                ["vignette_amount"] = nameof(Native.PhotoEffectsConfig.VignetteAmount),
                ["vignette_midpoint"] = nameof(Native.PhotoEffectsConfig.VignetteMidpoint),
                ["vignette_roundness"] = nameof(Native.PhotoEffectsConfig.VignetteRoundness),
                ["vignette_feather"] = nameof(Native.PhotoEffectsConfig.VignetteFeather),
                ["vignette_highlights"] = nameof(Native.PhotoEffectsConfig.VignetteHighlights),
                ["grain_amount"] = nameof(Native.PhotoEffectsConfig.GrainAmount),
                ["grain_size"] = nameof(Native.PhotoEffectsConfig.GrainSize),
                ["grain_roughness"] = nameof(Native.PhotoEffectsConfig.GrainRoughness),
            }),
        ["sony2fuji_hsl_config"] = new(
            typeof(Native.HslConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HslConfig.Version),
                ["struct_size"] = nameof(Native.HslConfig.StructSize),
                ["hue"] = nameof(Native.HslConfig.Hue),
                ["saturation"] = nameof(Native.HslConfig.Saturation),
                ["lightness"] = nameof(Native.HslConfig.Lightness),
            }),
        ["sony2fuji_tone_controls_config"] = new(
            typeof(Native.ToneControlsConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ToneControlsConfig.Version),
                ["struct_size"] = nameof(Native.ToneControlsConfig.StructSize),
                ["black_point"] = nameof(Native.ToneControlsConfig.BlackPoint),
                ["white_point"] = nameof(Native.ToneControlsConfig.WhitePoint),
                ["vibrance"] = nameof(Native.ToneControlsConfig.Vibrance),
            }),
        ["sony2fuji_atmosphere_config"] = new(
            typeof(Native.AtmosphereConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.AtmosphereConfig.Version),
                ["struct_size"] = nameof(Native.AtmosphereConfig.StructSize),
                ["clarity"] = nameof(Native.AtmosphereConfig.Clarity),
                ["dehaze"] = nameof(Native.AtmosphereConfig.Dehaze),
            }),
        ["sony2fuji_color_grading_config"] = new(
            typeof(Native.ColorGradingConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ColorGradingConfig.Version),
                ["struct_size"] = nameof(Native.ColorGradingConfig.StructSize),
                ["shadows_hue"] = nameof(Native.ColorGradingConfig.ShadowsHue),
                ["shadows_saturation"] = nameof(Native.ColorGradingConfig.ShadowsSaturation),
                ["midtones_hue"] = nameof(Native.ColorGradingConfig.MidtonesHue),
                ["midtones_saturation"] = nameof(Native.ColorGradingConfig.MidtonesSaturation),
                ["highlights_hue"] = nameof(Native.ColorGradingConfig.HighlightsHue),
                ["highlights_saturation"] = nameof(Native.ColorGradingConfig.HighlightsSaturation),
            }),
        ["sony2fuji_color_grading_v2_config"] = new(
            typeof(Native.ColorGradingV2Config),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ColorGradingV2Config.Version),
                ["struct_size"] = nameof(Native.ColorGradingV2Config.StructSize),
                ["shadows_hue"] = nameof(Native.ColorGradingV2Config.ShadowsHue),
                ["shadows_saturation"] = nameof(Native.ColorGradingV2Config.ShadowsSaturation),
                ["shadows_luminance"] = nameof(Native.ColorGradingV2Config.ShadowsLuminance),
                ["midtones_hue"] = nameof(Native.ColorGradingV2Config.MidtonesHue),
                ["midtones_saturation"] = nameof(Native.ColorGradingV2Config.MidtonesSaturation),
                ["midtones_luminance"] = nameof(Native.ColorGradingV2Config.MidtonesLuminance),
                ["highlights_hue"] = nameof(Native.ColorGradingV2Config.HighlightsHue),
                ["highlights_saturation"] = nameof(Native.ColorGradingV2Config.HighlightsSaturation),
                ["highlights_luminance"] = nameof(Native.ColorGradingV2Config.HighlightsLuminance),
                ["global_hue"] = nameof(Native.ColorGradingV2Config.GlobalHue),
                ["global_saturation"] = nameof(Native.ColorGradingV2Config.GlobalSaturation),
                ["global_luminance"] = nameof(Native.ColorGradingV2Config.GlobalLuminance),
                ["blending"] = nameof(Native.ColorGradingV2Config.Blending),
                ["balance"] = nameof(Native.ColorGradingV2Config.Balance),
            }),
        ["sony2fuji_wb_probe_query"] = new(
            typeof(Native.WbProbeQuery),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.WbProbeQuery.Version),
                ["struct_size"] = nameof(Native.WbProbeQuery.StructSize),
                ["norm_x"] = nameof(Native.WbProbeQuery.NormX),
                ["norm_y"] = nameof(Native.WbProbeQuery.NormY),
                ["window_size"] = nameof(Native.WbProbeQuery.WindowSize),
                ["reserved"] = nameof(Native.WbProbeQuery.Reserved),
            }),
        ["sony2fuji_wb_probe_result"] = new(
            typeof(Native.WbProbeResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.WbProbeResult.Version),
                ["struct_size"] = nameof(Native.WbProbeResult.StructSize),
                ["availability"] = nameof(Native.WbProbeResult.Availability),
                ["valid_pixel_count"] = nameof(Native.WbProbeResult.ValidPixelCount),
                ["rejected_overexposed_count"] = nameof(Native.WbProbeResult.RejectedOverexposedCount),
                ["temperature"] = nameof(Native.WbProbeResult.Temperature),
                ["tint"] = nameof(Native.WbProbeResult.Tint),
                ["sampled_rgb"] = nameof(Native.WbProbeResult.SampledRgb),
                ["wb_mul"] = nameof(Native.WbProbeResult.WbMul),
                ["reserved"] = nameof(Native.WbProbeResult.Reserved),
            }),
        ["sony2fuji_tone_curve_config"] = new(
            typeof(Native.ToneCurveConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ToneCurveConfig.Version),
                ["struct_size"] = nameof(Native.ToneCurveConfig.StructSize),
                ["mode"] = nameof(Native.ToneCurveConfig.Mode),
                ["count"] = nameof(Native.ToneCurveConfig.Count),
                ["points"] = nameof(Native.ToneCurveConfig.Points),
            }),
        ["sony2fuji_tone_curve_set_config"] = new(
            typeof(Native.ToneCurveSetConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ToneCurveSetConfig.Version),
                ["struct_size"] = nameof(Native.ToneCurveSetConfig.StructSize),
                ["curves"] = nameof(Native.ToneCurveSetConfig.Master),
            },
            UnrolledArrays: new[]
            {
                new UnrolledArray(
                    "curves",
                    new[]
                    {
                        nameof(Native.ToneCurveSetConfig.Master),
                        nameof(Native.ToneCurveSetConfig.Red),
                        nameof(Native.ToneCurveSetConfig.Green),
                        nameof(Native.ToneCurveSetConfig.Blue),
                    },
                    ElementCStruct: "sony2fuji_tone_curve_config"),
            }),
        ["sony2fuji_tone_curve_parametric_config"] = new(
            typeof(Native.ToneCurveParametricConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ToneCurveParametricConfig.Version),
                ["struct_size"] = nameof(Native.ToneCurveParametricConfig.StructSize),
                ["highlights"] = nameof(Native.ToneCurveParametricConfig.Highlights),
                ["lights"] = nameof(Native.ToneCurveParametricConfig.Lights),
                ["darks"] = nameof(Native.ToneCurveParametricConfig.Darks),
                ["shadows"] = nameof(Native.ToneCurveParametricConfig.Shadows),
                ["split_shadow"] = nameof(Native.ToneCurveParametricConfig.SplitShadow),
                ["split_midtone"] = nameof(Native.ToneCurveParametricConfig.SplitMidtone),
                ["split_highlight"] = nameof(Native.ToneCurveParametricConfig.SplitHighlight),
                ["reserved"] = nameof(Native.ToneCurveParametricConfig.Reserved),
            }),
        ["sony2fuji_tone_curve_set_v2_config"] = new(
            typeof(Native.ToneCurveSetV2Config),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ToneCurveSetV2Config.Version),
                ["struct_size"] = nameof(Native.ToneCurveSetV2Config.StructSize),
                ["apply_to_luminosity"] = nameof(Native.ToneCurveSetV2Config.ApplyToLuminosity),
                ["reserved"] = nameof(Native.ToneCurveSetV2Config.Reserved),
                ["curves"] = nameof(Native.ToneCurveSetV2Config.Master),
                ["parametric"] = nameof(Native.ToneCurveSetV2Config.Parametric),
            },
            UnrolledArrays: new[]
            {
                new UnrolledArray(
                    "curves",
                    new[]
                    {
                        nameof(Native.ToneCurveSetV2Config.Master),
                        nameof(Native.ToneCurveSetV2Config.Red),
                        nameof(Native.ToneCurveSetV2Config.Green),
                        nameof(Native.ToneCurveSetV2Config.Blue),
                    },
                    ElementCStruct: "sony2fuji_tone_curve_config"),
            }),
        ["sony2fuji_geometry_config"] = new(
            typeof(Native.GeometryConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.GeometryConfig.Version),
                ["struct_size"] = nameof(Native.GeometryConfig.StructSize),
                ["crop_x"] = nameof(Native.GeometryConfig.CropX),
                ["crop_y"] = nameof(Native.GeometryConfig.CropY),
                ["crop_width"] = nameof(Native.GeometryConfig.CropWidth),
                ["crop_height"] = nameof(Native.GeometryConfig.CropHeight),
                ["quarter_turns"] = nameof(Native.GeometryConfig.QuarterTurns),
                ["flip_horizontal"] = nameof(Native.GeometryConfig.FlipHorizontal),
                ["flip_vertical"] = nameof(Native.GeometryConfig.FlipVertical),
                ["straighten_degrees"] = nameof(Native.GeometryConfig.StraightenDegrees),
            }),
        ["sony2fuji_perspective_config"] = new(
            typeof(Native.PerspectiveConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.PerspectiveConfig.Version),
                ["struct_size"] = nameof(Native.PerspectiveConfig.StructSize),
                ["horizontal"] = nameof(Native.PerspectiveConfig.Horizontal),
                ["vertical"] = nameof(Native.PerspectiveConfig.Vertical),
            }),
        ["sony2fuji_lens_correction_config"] = new(
            typeof(Native.LensConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.LensConfig.Version),
                ["struct_size"] = nameof(Native.LensConfig.StructSize),
                ["distortion"] = nameof(Native.LensConfig.Distortion),
                ["tca"] = nameof(Native.LensConfig.Tca),
                ["auto_crop"] = nameof(Native.LensConfig.AutoCrop),
                ["profile_id"] = nameof(Native.LensConfig.ProfileId),
            }),
        ["sony2fuji_lens_correction_config_v2"] = new(
            typeof(Native.LensConfigV2),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["base"] = nameof(Native.LensConfigV2.Base),
                ["vignetting"] = nameof(Native.LensConfigV2.Vignetting),
            }),
        ["sony2fuji_lens_profile"] = new(
            typeof(Native.LensProfile),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["id"] = nameof(Native.LensProfile.Id),
                ["maker"] = nameof(Native.LensProfile.Maker),
                ["model"] = nameof(Native.LensProfile.Model),
                ["has_distortion"] = nameof(Native.LensProfile.HasDistortion),
                ["has_tca"] = nameof(Native.LensProfile.HasTca),
                ["is_match"] = nameof(Native.LensProfile.IsMatch),
            }),
        ["sony2fuji_lens_report"] = new(
            typeof(Native.LensReport),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["state"] = nameof(Native.LensReport.State),
                ["camera_make"] = nameof(Native.LensReport.CameraMake),
                ["camera_model"] = nameof(Native.LensReport.CameraModel),
                ["lens_model"] = nameof(Native.LensReport.LensModel),
                ["focal_length"] = nameof(Native.LensReport.FocalLength),
                ["profile"] = nameof(Native.LensReport.Profile),
                ["applied_distortion"] = nameof(Native.LensReport.AppliedDistortion),
                ["applied_tca"] = nameof(Native.LensReport.AppliedTca),
                ["crop_scale"] = nameof(Native.LensReport.CropScale),
            }),
        ["sony2fuji_lens_report_v2"] = new(
            typeof(Native.LensReportV2),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["base"] = nameof(Native.LensReportV2.Base),
                ["has_vignetting"] = nameof(Native.LensReportV2.HasVignetting),
                ["applied_vignetting"] = nameof(Native.LensReportV2.AppliedVignetting),
            }),
        ["sony2fuji_hsl_probe_query"] = new(
            typeof(Native.HslProbeQuery),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HslProbeQuery.Version),
                ["struct_size"] = nameof(Native.HslProbeQuery.StructSize),
                ["source_revision"] = nameof(Native.HslProbeQuery.SourceRevision),
                ["request_revision"] = nameof(Native.HslProbeQuery.RequestRevision),
                ["x"] = nameof(Native.HslProbeQuery.X),
                ["y"] = nameof(Native.HslProbeQuery.Y),
            }),
        ["sony2fuji_hsl_probe_result"] = new(
            typeof(Native.HslProbeResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HslProbeResult.Version),
                ["struct_size"] = nameof(Native.HslProbeResult.StructSize),
                ["source_revision"] = nameof(Native.HslProbeResult.SourceRevision),
                ["request_revision"] = nameof(Native.HslProbeResult.RequestRevision),
                ["width"] = nameof(Native.HslProbeResult.Width),
                ["height"] = nameof(Native.HslProbeResult.Height),
                ["availability"] = nameof(Native.HslProbeResult.Availability),
                ["quality"] = nameof(Native.HslProbeResult.Quality),
                ["rgb"] = nameof(Native.HslProbeResult.Rgb),
                ["hsl"] = nameof(Native.HslProbeResult.Hsl),
                ["weights"] = nameof(Native.HslProbeResult.Weights),
            }),
        ["sony2fuji_ai_denoise_config"] = new(
            typeof(Native.AIConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.AIConfig.Version),
                ["struct_size"] = nameof(Native.AIConfig.StructSize),
                ["enabled"] = nameof(Native.AIConfig.Enabled),
                ["backend"] = nameof(Native.AIConfig.Backend),
                ["model_directory"] = nameof(Native.AIConfig.ModelDirectory),
                ["cache_directory"] = nameof(Native.AIConfig.CacheDirectory),
            }),
        ["sony2fuji_processing_migration_result"] = new(
            typeof(Native.ProcessingMigrationResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ProcessingMigrationResult.Version),
                ["struct_size"] = nameof(Native.ProcessingMigrationResult.StructSize),
                ["source_version"] = nameof(Native.ProcessingMigrationResult.SourceVersion),
                ["target_version"] = nameof(Native.ProcessingMigrationResult.TargetVersion),
                ["disposition"] = nameof(Native.ProcessingMigrationResult.Disposition),
                ["evaluation_count"] = nameof(Native.ProcessingMigrationResult.EvaluationCount),
                ["exposure_ev"] = nameof(Native.ProcessingMigrationResult.ExposureEv),
                ["contrast"] = nameof(Native.ProcessingMigrationResult.Contrast),
                ["highlights"] = nameof(Native.ProcessingMigrationResult.Highlights),
                ["shadows"] = nameof(Native.ProcessingMigrationResult.Shadows),
                ["saturation"] = nameof(Native.ProcessingMigrationResult.Saturation),
                ["black_point"] = nameof(Native.ProcessingMigrationResult.BlackPoint),
                ["white_point"] = nameof(Native.ProcessingMigrationResult.WhitePoint),
                ["vibrance"] = nameof(Native.ProcessingMigrationResult.Vibrance),
                ["clarity"] = nameof(Native.ProcessingMigrationResult.Clarity),
                ["dehaze"] = nameof(Native.ProcessingMigrationResult.Dehaze),
                ["rgb_rmse"] = nameof(Native.ProcessingMigrationResult.RgbRmse),
                ["p99_error"] = nameof(Native.ProcessingMigrationResult.P99Error),
                ["worst_tile_rmse"] = nameof(Native.ProcessingMigrationResult.WorstTileRmse),
                ["detail_rmse"] = nameof(Native.ProcessingMigrationResult.DetailRmse),
            }),
        ["sony2fuji_capture_sharpening_report_v1"] = new(
            typeof(Native.CaptureSharpeningReportV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.CaptureSharpeningReportV1.Version),
                ["struct_size"] = nameof(Native.CaptureSharpeningReportV1.StructSize),
                ["requested"] = nameof(Native.CaptureSharpeningReportV1.Requested),
                ["eligible"] = nameof(Native.CaptureSharpeningReportV1.Eligible),
                ["applied"] = nameof(Native.CaptureSharpeningReportV1.Applied),
                ["auto_source"] = nameof(Native.CaptureSharpeningReportV1.AutoSource),
                ["noise_tiles"] = nameof(Native.CaptureSharpeningReportV1.NoiseTiles),
                ["iterations"] = nameof(Native.CaptureSharpeningReportV1.Iterations),
                ["clipped_pixels"] = nameof(Native.CaptureSharpeningReportV1.ClippedPixels),
                ["applied_sigma"] = nameof(Native.CaptureSharpeningReportV1.AppliedSigma),
                ["estimated_auto_sigma"] = nameof(Native.CaptureSharpeningReportV1.EstimatedAutoSigma),
                ["diffraction_sigma"] = nameof(Native.CaptureSharpeningReportV1.DiffractionSigma),
                ["image_sigma"] = nameof(Native.CaptureSharpeningReportV1.ImageSigma),
                ["pixel_pitch_um"] = nameof(Native.CaptureSharpeningReportV1.PixelPitchUm),
                ["aperture"] = nameof(Native.CaptureSharpeningReportV1.Aperture),
                ["corner_boost"] = nameof(Native.CaptureSharpeningReportV1.CornerBoost),
                ["mean_mask"] = nameof(Native.CaptureSharpeningReportV1.MeanMask),
            }),
        ["sony2fuji_hdr_diagnostic_v1"] = new(
            typeof(Native.HDRDiagnostic),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRDiagnostic.Version),
                ["struct_size"] = nameof(Native.HDRDiagnostic.StructSize),
                ["reason"] = nameof(Native.HDRDiagnostic.Reason),
                ["field"] = nameof(Native.HDRDiagnostic.Field),
            }),
        ["sony2fuji_hdr_source_info_v1"] = new(
            typeof(Native.HDRSourceInfo),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRSourceInfo.Version),
                ["struct_size"] = nameof(Native.HDRSourceInfo.StructSize),
                ["width"] = nameof(Native.HDRSourceInfo.Width),
                ["height"] = nameof(Native.HDRSourceInfo.Height),
                ["orientation"] = nameof(Native.HDRSourceInfo.Orientation),
                ["container"] = nameof(Native.HDRSourceInfo.Container),
                ["protocol"] = nameof(Native.HDRSourceInfo.Protocol),
                ["color_description"] = nameof(Native.HDRSourceInfo.ColorDescription),
                ["content_headroom"] = nameof(Native.HDRSourceInfo.ContentHeadroom),
                ["headroom_kind"] = nameof(Native.HDRSourceInfo.HeadroomKind),
                ["source_sha256"] = nameof(Native.HDRSourceInfo.SourceSha256),
            },
            PrefixEndField: nameof(Native.HDRSourceInfo.CameraCapabilities),
            ReservedFields: new[]
            {
                new ReservedFieldSpec(
                    nameof(Native.HDRSourceInfo.CameraCapabilities),
                    StartOffset: 72,
                    EndOffset: 76,
                    Reason: "Extension tail for sony2fuji_hdr_camera_source_info_v1.capabilities beyond 72B v1 prefix"),
            }),
        ["sony2fuji_hdr_camera_source_info_v1"] = new(
            typeof(Native.HDRSourceInfo),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["base"] = nameof(Native.HDRSourceInfo.Version),
                ["capabilities"] = nameof(Native.HDRSourceInfo.CameraCapabilities),
            },
            FlattenedBaseCStruct: "sony2fuji_hdr_source_info_v1"),
        ["sony2fuji_hdr_decode_options_v1"] = new(
            typeof(Native.HDRDecodeOptions),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRDecodeOptions.Version),
                ["struct_size"] = nameof(Native.HDRDecodeOptions.StructSize),
                ["intent"] = nameof(Native.HDRDecodeOptions.Intent),
                ["long_edge"] = nameof(Native.HDRDecodeOptions.LongEdge),
            }),
        ["sony2fuji_hdr_camera_development_v1"] = new(
            typeof(Native.HDRCameraDevelopment),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRCameraDevelopment.Version),
                ["struct_size"] = nameof(Native.HDRCameraDevelopment.StructSize),
                ["white_balance"] = nameof(Native.HDRCameraDevelopment.WhiteBalance),
                ["exposure_reference"] = nameof(Native.HDRCameraDevelopment.ExposureReference),
                ["temperature"] = nameof(Native.HDRCameraDevelopment.Temperature),
                ["tint"] = nameof(Native.HDRCameraDevelopment.Tint),
                ["fbdd_level"] = nameof(Native.HDRCameraDevelopment.FbddLevel),
                ["lens_flags"] = nameof(Native.HDRCameraDevelopment.LensFlags),
                ["lens_profile_id"] = nameof(Native.HDRCameraDevelopment.LensProfile),
            }),
        ["sony2fuji_hdr_camera_development_v2"] = new(
            typeof(Native.HDRCameraDevelopmentV2),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["base"] = nameof(Native.HDRCameraDevelopmentV2.Base),
                ["profile_path"] = nameof(Native.HDRCameraDevelopmentV2.ProfilePath),
                ["profile_sha256"] = nameof(Native.HDRCameraDevelopmentV2.ProfileSha256),
            }),
        ["sony2fuji_hdr_camera_profile_info_v1"] = new(
            typeof(Native.HDRCameraProfileInfo),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRCameraProfileInfo.Version),
                ["struct_size"] = nameof(Native.HDRCameraProfileInfo.StructSize),
                ["camera_model"] = nameof(Native.HDRCameraProfileInfo.CameraModel),
                ["sha256"] = nameof(Native.HDRCameraProfileInfo.Sha256),
            }),
        ["sony2fuji_hdr_buffer_v1"] = new(
            typeof(Native.HDRBuffer),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRBuffer.Version),
                ["struct_size"] = nameof(Native.HDRBuffer.StructSize),
                ["data"] = nameof(Native.HDRBuffer.Data),
                ["size_bytes"] = nameof(Native.HDRBuffer.SizeBytes),
                ["width"] = nameof(Native.HDRBuffer.Width),
                ["height"] = nameof(Native.HDRBuffer.Height),
                ["stride_bytes"] = nameof(Native.HDRBuffer.StrideBytes),
                ["pixel_format"] = nameof(Native.HDRBuffer.PixelFormat),
                ["color_encoding"] = nameof(Native.HDRBuffer.ColorEncoding),
                ["content_headroom"] = nameof(Native.HDRBuffer.ContentHeadroom),
                ["headroom_kind"] = nameof(Native.HDRBuffer.HeadroomKind),
            }),
        ["sony2fuji_hdr_image_pair_v1"] = new(
            typeof(Native.HDRImagePair),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRImagePair.Version),
                ["struct_size"] = nameof(Native.HDRImagePair.StructSize),
                ["hdr"] = nameof(Native.HDRImagePair.Hdr),
                ["sdr"] = nameof(Native.HDRImagePair.Sdr),
                ["native_width"] = nameof(Native.HDRImagePair.NativeWidth),
                ["native_height"] = nameof(Native.HDRImagePair.NativeHeight),
                ["orientation_applied"] = nameof(Native.HDRImagePair.OrientationApplied),
                ["source_intent"] = nameof(Native.HDRImagePair.SourceIntent),
                ["render_intent"] = nameof(Native.HDRImagePair.RenderIntent),
                ["is_proxy"] = nameof(Native.HDRImagePair.IsProxy),
                ["decode_revision"] = nameof(Native.HDRImagePair.DecodeRevision),
                ["source_headroom"] = nameof(Native.HDRImagePair.SourceHeadroom),
                ["source_headroom_kind"] = nameof(Native.HDRImagePair.SourceHeadroomKind),
                ["source_sha256"] = nameof(Native.HDRImagePair.SourceSha256),
                ["owner_token"] = nameof(Native.HDRImagePair.OwnerToken),
                ["output_native_width"] = nameof(Native.HDRImagePair.OutputNativeWidth),
                ["output_native_height"] = nameof(Native.HDRImagePair.OutputNativeHeight),
            }),
        ["sony2fuji_render_options_v1"] = new(
            typeof(Native.RenderOptions),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.RenderOptions.Version),
                ["struct_size"] = nameof(Native.RenderOptions.StructSize),
                ["input_type"] = nameof(Native.RenderOptions.InputType),
                ["input_pixel_format"] = nameof(Native.RenderOptions.InputPixelFormat),
                ["input_path"] = nameof(Native.RenderOptions.InputPath),
                ["input_pixels"] = nameof(Native.RenderOptions.InputPixels),
                ["input_width"] = nameof(Native.RenderOptions.InputWidth),
                ["input_height"] = nameof(Native.RenderOptions.InputHeight),
                ["input_color_space"] = nameof(Native.RenderOptions.InputColorSpace),
                ["input_is_linear"] = nameof(Native.RenderOptions.InputIsLinear),
                ["intent"] = nameof(Native.RenderOptions.Intent),
                ["size_mode"] = nameof(Native.RenderOptions.SizeMode),
                ["target_width"] = nameof(Native.RenderOptions.TargetWidth),
                ["target_height"] = nameof(Native.RenderOptions.TargetHeight),
                ["long_edge"] = nameof(Native.RenderOptions.LongEdge),
                ["short_edge"] = nameof(Native.RenderOptions.ShortEdge),
                ["preview_long_edge"] = nameof(Native.RenderOptions.PreviewLongEdge),
                ["interactive_preview"] = nameof(Native.RenderOptions.InteractivePreview),
                ["viewport_preview"] = nameof(Native.RenderOptions.ViewportPreview),
                ["reserved"] = nameof(Native.RenderOptions.Reserved),
                ["viewport_roi"] = nameof(Native.RenderOptions.ViewportRoi),
                ["output_target"] = nameof(Native.RenderOptions.OutputTarget),
                ["output_format"] = nameof(Native.RenderOptions.OutputFormat),
                ["output_path"] = nameof(Native.RenderOptions.OutputPath),
                ["jpeg_quality"] = nameof(Native.RenderOptions.JpegQuality),
                ["metadata_privacy_flags"] = nameof(Native.RenderOptions.MetadataPrivacyFlags),
            }),
        ["sony2fuji_hdr_render_options_v1"] = new(
            typeof(Native.HDRRenderOptions),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRRenderOptions.Version),
                ["struct_size"] = nameof(Native.HDRRenderOptions.StructSize),
                ["intent"] = nameof(Native.HDRRenderOptions.Intent),
                ["long_edge"] = nameof(Native.HDRRenderOptions.LongEdge),
            }),
        ["sony2fuji_inspection_sample"] = new(
            typeof(Native.InspectionSample),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.InspectionSample.Version),
                ["struct_size"] = nameof(Native.InspectionSample.StructSize),
                ["r"] = nameof(Native.InspectionSample.R),
                ["g"] = nameof(Native.InspectionSample.G),
                ["b"] = nameof(Native.InspectionSample.B),
                ["reserved0"] = nameof(Native.InspectionSample.Reserved0),
                ["reserved1"] = nameof(Native.InspectionSample.Reserved1),
                ["hue_deg"] = nameof(Native.InspectionSample.HueDeg),
                ["saturation_pct"] = nameof(Native.InspectionSample.SaturationPct),
                ["brightness_pct"] = nameof(Native.InspectionSample.BrightnessPct),
                ["luminance"] = nameof(Native.InspectionSample.Luminance),
            }),
        ["sony2fuji_focus_point_info"] = new(
            typeof(Native.FocusPointInfo),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.FocusPointInfo.Version),
                ["struct_size"] = nameof(Native.FocusPointInfo.StructSize),
                ["available"] = nameof(Native.FocusPointInfo.Available),
                ["status"] = nameof(Native.FocusPointInfo.Status),
                ["source"] = nameof(Native.FocusPointInfo.Source),
                ["focus_mode"] = nameof(Native.FocusPointInfo.FocusMode),
                ["oriented_source_width"] = nameof(Native.FocusPointInfo.OrientedSourceWidth),
                ["oriented_source_height"] = nameof(Native.FocusPointInfo.OrientedSourceHeight),
                ["norm_x"] = nameof(Native.FocusPointInfo.NormX),
                ["norm_y"] = nameof(Native.FocusPointInfo.NormY),
                ["norm_width"] = nameof(Native.FocusPointInfo.NormWidth),
                ["norm_height"] = nameof(Native.FocusPointInfo.NormHeight),
                ["has_box"] = nameof(Native.FocusPointInfo.HasBox),
                ["exif_orientation"] = nameof(Native.FocusPointInfo.ExifOrientation),
                ["raw_flip"] = nameof(Native.FocusPointInfo.RawFlip),
                ["reserved0"] = nameof(Native.FocusPointInfo.Reserved0),
            }),
        ["sony2fuji_focus_point_projection"] = new(
            typeof(Native.FocusPointProjection),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.FocusPointProjection.Version),
                ["struct_size"] = nameof(Native.FocusPointProjection.StructSize),
                ["visible"] = nameof(Native.FocusPointProjection.Visible),
                ["has_box"] = nameof(Native.FocusPointProjection.HasBox),
                ["norm_x"] = nameof(Native.FocusPointProjection.NormX),
                ["norm_y"] = nameof(Native.FocusPointProjection.NormY),
                ["norm_width"] = nameof(Native.FocusPointProjection.NormWidth),
                ["norm_height"] = nameof(Native.FocusPointProjection.NormHeight),
                ["output_width"] = nameof(Native.FocusPointProjection.OutputWidth),
                ["output_height"] = nameof(Native.FocusPointProjection.OutputHeight),
                ["reserved0"] = nameof(Native.FocusPointProjection.Reserved0),
                ["reserved1"] = nameof(Native.FocusPointProjection.Reserved1),
            }),
        ["sony2fuji_hdr_look_info_v1"] = new(
            typeof(Native.HDRLookInfo),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRLookInfo.Version),
                ["struct_size"] = nameof(Native.HDRLookInfo.StructSize),
                ["grid_size"] = nameof(Native.HDRLookInfo.GridSize),
                ["reserved"] = nameof(Native.HDRLookInfo.Reserved),
                ["domain_min"] = nameof(Native.HDRLookInfo.DomainMin),
                ["domain_max"] = nameof(Native.HDRLookInfo.DomainMax),
                ["sha256"] = nameof(Native.HDRLookInfo.Sha256),
            }),
        ["sony2fuji_hdr_export_config_v1"] = new(
            typeof(Native.HDRExportConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRExportConfig.Version),
                ["struct_size"] = nameof(Native.HDRExportConfig.StructSize),
                ["jpeg_quality"] = nameof(Native.HDRExportConfig.JpegQuality),
                ["base_color"] = nameof(Native.HDRExportConfig.BaseColor),
                ["metadata_policy"] = nameof(Native.HDRExportConfig.MetadataPolicy),
                ["metadata_source_path"] = nameof(Native.HDRExportConfig.MetadataSourcePath),
                ["source_sha256"] = nameof(Native.HDRExportConfig.SourceSha256),
            }),
        ["sony2fuji_hdr_sdr_export_config_v1"] = new(
            typeof(Native.HDRSdrExportConfig),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRSdrExportConfig.Version),
                ["struct_size"] = nameof(Native.HDRSdrExportConfig.StructSize),
                ["output_format"] = nameof(Native.HDRSdrExportConfig.OutputFormat),
                ["quality"] = nameof(Native.HDRSdrExportConfig.Quality),
                ["metadata_source_path"] = nameof(Native.HDRSdrExportConfig.MetadataSourcePath),
                ["source_sha256"] = nameof(Native.HDRSdrExportConfig.SourceSha256),
            }),
        ["sony2fuji_hdr_sdr_export_config_v2"] = new(
            typeof(Native.HDRSdrExportConfigV2),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["base"] = nameof(Native.HDRSdrExportConfigV2.Base),
                ["metadata_policy"] = nameof(Native.HDRSdrExportConfigV2.MetadataPolicy),
            }),
        ["sony2fuji_hdr_stream_source_v1"] = new(
            typeof(Native.HDRStreamSource),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRStreamSource.Version),
                ["struct_size"] = nameof(Native.HDRStreamSource.StructSize),
                ["native_width"] = nameof(Native.HDRStreamSource.NativeWidth),
                ["native_height"] = nameof(Native.HDRStreamSource.NativeHeight),
                ["orientation_applied"] = nameof(Native.HDRStreamSource.OrientationApplied),
                ["source_intent"] = nameof(Native.HDRStreamSource.SourceIntent),
                ["decode_revision"] = nameof(Native.HDRStreamSource.DecodeRevision),
                ["decoder_identifier"] = nameof(Native.HDRStreamSource.DecoderIdentifier),
                ["source_sha256"] = nameof(Native.HDRStreamSource.SourceSha256),
                ["context"] = nameof(Native.HDRStreamSource.Context),
                ["read_rows"] = nameof(Native.HDRStreamSource.ReadRows),
                ["finish_decode"] = nameof(Native.HDRStreamSource.FinishDecode),
                ["is_cancelled"] = nameof(Native.HDRStreamSource.IsCancelled),
            }),
        ["sony2fuji_hdr_stream_result_v1"] = new(
            typeof(Native.HDRStreamResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.HDRStreamResult.Version),
                ["struct_size"] = nameof(Native.HDRStreamResult.StructSize),
                ["width"] = nameof(Native.HDRStreamResult.Width),
                ["height"] = nameof(Native.HDRStreamResult.Height),
                ["native_width"] = nameof(Native.HDRStreamResult.NativeWidth),
                ["native_height"] = nameof(Native.HDRStreamResult.NativeHeight),
                ["output_native_width"] = nameof(Native.HDRStreamResult.OutputNativeWidth),
                ["output_native_height"] = nameof(Native.HDRStreamResult.OutputNativeHeight),
                ["decode_revision"] = nameof(Native.HDRStreamResult.DecodeRevision),
                ["source_headroom"] = nameof(Native.HDRStreamResult.SourceHeadroom),
                ["edited_headroom"] = nameof(Native.HDRStreamResult.EditedHeadroom),
            }),
        ["sony2fuji_gpu_surface_desc_v1"] = new(
            typeof(Native.GpuSurfaceDesc),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.GpuSurfaceDesc.Version),
                ["struct_size"] = nameof(Native.GpuSurfaceDesc.StructSize),
                ["surface_kind"] = nameof(Native.GpuSurfaceDesc.SurfaceKind),
                ["pixel_format"] = nameof(Native.GpuSurfaceDesc.PixelFormat),
                ["width"] = nameof(Native.GpuSurfaceDesc.Width),
                ["height"] = nameof(Native.GpuSurfaceDesc.Height),
                ["stride_bytes"] = nameof(Native.GpuSurfaceDesc.StrideBytes),
                ["flags"] = nameof(Native.GpuSurfaceDesc.Flags),
                ["native_handle"] = nameof(Native.GpuSurfaceDesc.NativeHandle),
                ["resource_offset"] = nameof(Native.GpuSurfaceDesc.ResourceOffset),
                ["usage_flags"] = nameof(Native.GpuSurfaceDesc.UsageFlags),
                ["adapter_luid_low"] = nameof(Native.GpuSurfaceDesc.AdapterLuidLow),
                ["adapter_luid_high"] = nameof(Native.GpuSurfaceDesc.AdapterLuidHigh),
            }),
        ["sony2fuji_gpu_surface_caps_v1"] = new(
            typeof(Native.GpuSurfaceCaps),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.GpuSurfaceCaps.Version),
                ["struct_size"] = nameof(Native.GpuSurfaceCaps.StructSize),
                ["supported_surface_kinds"] = nameof(Native.GpuSurfaceCaps.SupportedSurfaceKinds),
                ["adapter_luid_low"] = nameof(Native.GpuSurfaceCaps.AdapterLuidLow),
                ["adapter_luid_high"] = nameof(Native.GpuSurfaceCaps.AdapterLuidHigh),
                ["reserved"] = nameof(Native.GpuSurfaceCaps.Reserved),
            }),
        ["sony2fuji_image_stats_result_v1"] = new(
            typeof(Native.ImageStatsResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ImageStatsResult.Version),
                ["struct_size"] = nameof(Native.ImageStatsResult.StructSize),
                ["flags"] = nameof(Native.ImageStatsResult.Flags),
                ["width"] = nameof(Native.ImageStatsResult.Width),
                ["height"] = nameof(Native.ImageStatsResult.Height),
                ["bins"] = nameof(Native.ImageStatsResult.Bins),
                ["shadows"] = nameof(Native.ImageStatsResult.Shadows),
                ["highlights"] = nameof(Native.ImageStatsResult.Highlights),
                ["clipping_computed"] = nameof(Native.ImageStatsResult.ClippingComputed),
                ["clipping_mask"] = nameof(Native.ImageStatsResult.ClippingMask),
            }),
        ["sony2fuji_mask_overlay_options_v1"] = new(
            typeof(Native.MaskOverlayOptionsV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.MaskOverlayOptionsV1.Version),
                ["struct_size"] = nameof(Native.MaskOverlayOptionsV1.StructSize),
                ["layer_index"] = nameof(Native.MaskOverlayOptionsV1.LayerIndex),
                ["layer_id"] = nameof(Native.MaskOverlayOptionsV1.LayerId),
                ["opacity"] = nameof(Native.MaskOverlayOptionsV1.Opacity),
                ["tint_r"] = nameof(Native.MaskOverlayOptionsV1.TintR),
                ["tint_g"] = nameof(Native.MaskOverlayOptionsV1.TintG),
                ["tint_b"] = nameof(Native.MaskOverlayOptionsV1.TintB),
                ["apply_geometry"] = nameof(Native.MaskOverlayOptionsV1.ApplyGeometry),
                ["reserved0"] = nameof(Native.MaskOverlayOptionsV1.Reserved0),
            }),
        ["sony2fuji_scope_probe_query_v1"] = new(
            typeof(Native.ScopeProbeQueryV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["norm_x"] = nameof(Native.ScopeProbeQueryV1.NormX),
                ["norm_y"] = nameof(Native.ScopeProbeQueryV1.NormY),
                ["radius_px"] = nameof(Native.ScopeProbeQueryV1.RadiusPx),
                ["active"] = nameof(Native.ScopeProbeQueryV1.Active),
            }),
        ["sony2fuji_scope_probe_result_v1"] = new(
            typeof(Native.ScopeProbeResultV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["valid"] = nameof(Native.ScopeProbeResultV1.Valid),
                ["sample_count"] = nameof(Native.ScopeProbeResultV1.SampleCount),
                ["rgb"] = nameof(Native.ScopeProbeResultV1.Rgb),
                ["luma"] = nameof(Native.ScopeProbeResultV1.Luma),
                ["cb"] = nameof(Native.ScopeProbeResultV1.Cb),
                ["cr"] = nameof(Native.ScopeProbeResultV1.Cr),
                ["waveform_x"] = nameof(Native.ScopeProbeResultV1.WaveformX),
                ["waveform_y"] = nameof(Native.ScopeProbeResultV1.WaveformY),
                ["parade_x"] = nameof(Native.ScopeProbeResultV1.ParadeX),
                ["parade_y"] = nameof(Native.ScopeProbeResultV1.ParadeY),
                ["vectorscope_x"] = nameof(Native.ScopeProbeResultV1.VectorscopeX),
                ["vectorscope_y"] = nameof(Native.ScopeProbeResultV1.VectorscopeY),
                ["tone_curve_x"] = nameof(Native.ScopeProbeResultV1.ToneCurveX),
                ["tone_curve_y"] = nameof(Native.ScopeProbeResultV1.ToneCurveY),
            }),
        ["sony2fuji_scope_waveform_col_stats_v1"] = new(
            typeof(Native.ScopeWaveformColStatsV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["min_luma"] = nameof(Native.ScopeWaveformColStatsV1.MinLuma),
                ["p10_luma"] = nameof(Native.ScopeWaveformColStatsV1.P10Luma),
                ["p50_luma"] = nameof(Native.ScopeWaveformColStatsV1.P50Luma),
                ["p90_luma"] = nameof(Native.ScopeWaveformColStatsV1.P90Luma),
                ["max_luma"] = nameof(Native.ScopeWaveformColStatsV1.MaxLuma),
                ["mean_luma"] = nameof(Native.ScopeWaveformColStatsV1.MeanLuma),
            }),
        ["sony2fuji_scope_vectorscope_target_v1"] = new(
            typeof(Native.ScopeVectorscopeTargetV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["x_75"] = nameof(Native.ScopeVectorscopeTargetV1.X75),
                ["y_75"] = nameof(Native.ScopeVectorscopeTargetV1.Y75),
                ["x_100"] = nameof(Native.ScopeVectorscopeTargetV1.X100),
                ["y_100"] = nameof(Native.ScopeVectorscopeTargetV1.Y100),
            }),
        ["sony2fuji_scopes_config_v1"] = new(
            typeof(Native.ScopesConfigV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ScopesConfigV1.Version),
                ["struct_size"] = nameof(Native.ScopesConfigV1.StructSize),
                ["flags"] = nameof(Native.ScopesConfigV1.Flags),
                ["sample_stride"] = nameof(Native.ScopesConfigV1.SampleStride),
                ["waveform_cols"] = nameof(Native.ScopesConfigV1.WaveformCols),
                ["waveform_rows"] = nameof(Native.ScopesConfigV1.WaveformRows),
                ["parade_cols"] = nameof(Native.ScopesConfigV1.ParadeCols),
                ["parade_rows"] = nameof(Native.ScopesConfigV1.ParadeRows),
                ["vectorscope_size"] = nameof(Native.ScopesConfigV1.VectorscopeSize),
                ["tone_curve_sample_mode"] = nameof(Native.ScopesConfigV1.ToneCurveSampleMode),
                ["tone_curve"] = nameof(Native.ScopesConfigV1.ToneCurve),
                ["anchor_count"] = nameof(Native.ScopesConfigV1.AnchorCount),
                ["reserved0"] = nameof(Native.ScopesConfigV1.Reserved0),
                ["anchors"] = nameof(Native.ScopesConfigV1.Anchor0),
                ["live_probe"] = nameof(Native.ScopesConfigV1.LiveProbe),
            },
            UnrolledArrays: new[]
            {
                new UnrolledArray(
                    "anchors",
                    new[]
                    {
                        nameof(Native.ScopesConfigV1.Anchor0),
                        nameof(Native.ScopesConfigV1.Anchor1),
                        nameof(Native.ScopesConfigV1.Anchor2),
                        nameof(Native.ScopesConfigV1.Anchor3),
                    },
                    ElementCStruct: "sony2fuji_scope_probe_query_v1"),
            }),
        ["sony2fuji_scopes_result_v1"] = new(
            typeof(Native.ScopesResultV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.ScopesResultV1.Version),
                ["struct_size"] = nameof(Native.ScopesResultV1.StructSize),
                ["luma_waveform"] = nameof(Native.ScopesResultV1.LumaWaveform),
                ["luma_waveform_capacity"] = nameof(Native.ScopesResultV1.LumaWaveformCapacity),
                ["reserved0"] = nameof(Native.ScopesResultV1.Reserved0),
                ["parade_r"] = nameof(Native.ScopesResultV1.ParadeR),
                ["parade_g"] = nameof(Native.ScopesResultV1.ParadeG),
                ["parade_b"] = nameof(Native.ScopesResultV1.ParadeB),
                ["parade_capacity"] = nameof(Native.ScopesResultV1.ParadeCapacity),
                ["reserved1"] = nameof(Native.ScopesResultV1.Reserved1),
                ["vectorscope"] = nameof(Native.ScopesResultV1.Vectorscope),
                ["vectorscope_capacity"] = nameof(Native.ScopesResultV1.VectorscopeCapacity),
                ["reserved2"] = nameof(Native.ScopesResultV1.Reserved2),
                ["waveform_col_stats"] = nameof(Native.ScopesResultV1.WaveformColStats),
                ["waveform_col_stats_capacity"] = nameof(Native.ScopesResultV1.WaveformColStatsCapacity),
                ["sampled_width"] = nameof(Native.ScopesResultV1.SampledWidth),
                ["sampled_height"] = nameof(Native.ScopesResultV1.SampledHeight),
                ["effective_stride"] = nameof(Native.ScopesResultV1.EffectiveStride),
                ["sampled_pixels"] = nameof(Native.ScopesResultV1.SampledPixels),
                ["vectorscope_targets"] = nameof(Native.ScopesResultV1.VectorscopeTarget0),
                ["skin_line_x0"] = nameof(Native.ScopesResultV1.SkinLineX0),
                ["skin_line_y0"] = nameof(Native.ScopesResultV1.SkinLineY0),
                ["skin_line_x1"] = nameof(Native.ScopesResultV1.SkinLineX1),
                ["skin_line_y1"] = nameof(Native.ScopesResultV1.SkinLineY1),
                ["anchors"] = nameof(Native.ScopesResultV1.Anchor0),
                ["live_probe"] = nameof(Native.ScopesResultV1.LiveProbe),
            },
            UnrolledArrays: new[]
            {
                new UnrolledArray(
                    "vectorscope_targets",
                    new[]
                    {
                        nameof(Native.ScopesResultV1.VectorscopeTarget0),
                        nameof(Native.ScopesResultV1.VectorscopeTarget1),
                        nameof(Native.ScopesResultV1.VectorscopeTarget2),
                        nameof(Native.ScopesResultV1.VectorscopeTarget3),
                        nameof(Native.ScopesResultV1.VectorscopeTarget4),
                        nameof(Native.ScopesResultV1.VectorscopeTarget5),
                    },
                    ElementCStruct: "sony2fuji_scope_vectorscope_target_v1"),
                new UnrolledArray(
                    "anchors",
                    new[]
                    {
                        nameof(Native.ScopesResultV1.Anchor0),
                        nameof(Native.ScopesResultV1.Anchor1),
                        nameof(Native.ScopesResultV1.Anchor2),
                        nameof(Native.ScopesResultV1.Anchor3),
                    },
                    ElementCStruct: "sony2fuji_scope_probe_result_v1"),
            }),
        ["sony2fuji_jpeg_size_estimate_config_v1"] = new(
            typeof(Native.JpegSizeEstimateConfigV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.JpegSizeEstimateConfigV1.Version),
                ["struct_size"] = nameof(Native.JpegSizeEstimateConfigV1.StructSize),
                ["native_width"] = nameof(Native.JpegSizeEstimateConfigV1.NativeWidth),
                ["native_height"] = nameof(Native.JpegSizeEstimateConfigV1.NativeHeight),
                ["long_edge"] = nameof(Native.JpegSizeEstimateConfigV1.LongEdge),
                ["jpeg_quality"] = nameof(Native.JpegSizeEstimateConfigV1.JpegQuality),
                ["color_space"] = nameof(Native.JpegSizeEstimateConfigV1.ColorSpace),
                ["codec"] = nameof(Native.JpegSizeEstimateConfigV1.Codec),
                ["reserved"] = nameof(Native.JpegSizeEstimateConfigV1.Reserved),
            }),
        ["sony2fuji_jpeg_size_estimate_result_v1"] = new(
            typeof(Native.JpegSizeEstimateResultV1),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.JpegSizeEstimateResultV1.Version),
                ["struct_size"] = nameof(Native.JpegSizeEstimateResultV1.StructSize),
                ["output_width"] = nameof(Native.JpegSizeEstimateResultV1.OutputWidth),
                ["output_height"] = nameof(Native.JpegSizeEstimateResultV1.OutputHeight),
                ["used_image_sample"] = nameof(Native.JpegSizeEstimateResultV1.UsedImageSample),
                ["reserved"] = nameof(Native.JpegSizeEstimateResultV1.Reserved),
                ["estimated_bytes"] = nameof(Native.JpegSizeEstimateResultV1.EstimatedBytes),
                ["min_bytes"] = nameof(Native.JpegSizeEstimateResultV1.MinBytes),
                ["max_bytes"] = nameof(Native.JpegSizeEstimateResultV1.MaxBytes),
            }),
        ["sony2fuji_bsh_diagnose_options"] = new(
            typeof(Native.BshDiagnoseOptions),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.BshDiagnoseOptions.Version),
                ["struct_size"] = nameof(Native.BshDiagnoseOptions.StructSize),
                ["sample_stride"] = nameof(Native.BshDiagnoseOptions.SampleStride),
                ["reserved"] = nameof(Native.BshDiagnoseOptions.Reserved),
            }),
        ["sony2fuji_bsh_hsl_channel_stats"] = new(
            typeof(Native.BshHslChannelStats),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["coverage_pct"] = nameof(Native.BshHslChannelStats.CoveragePct),
                ["mean_hue_deg"] = nameof(Native.BshHslChannelStats.MeanHueDeg),
                ["mean_sat_pct"] = nameof(Native.BshHslChannelStats.MeanSatPct),
                ["mean_brightness_pct"] = nameof(Native.BshHslChannelStats.MeanBrightnessPct),
                ["active"] = nameof(Native.BshHslChannelStats.Active),
            }),
        ["sony2fuji_bsh_diagnosis"] = new(
            typeof(Native.BshDiagnosis),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.BshDiagnosis.Version),
                ["struct_size"] = nameof(Native.BshDiagnosis.StructSize),
                ["width"] = nameof(Native.BshDiagnosis.Width),
                ["height"] = nameof(Native.BshDiagnosis.Height),
                ["bit_depth"] = nameof(Native.BshDiagnosis.BitDepth),
                ["channels"] = nameof(Native.BshDiagnosis.Channels),
                ["sampled_pixels"] = nameof(Native.BshDiagnosis.SampledPixels),
                ["blacks_0_10_pct"] = nameof(Native.BshDiagnosis.Blacks0_10Pct),
                ["shadows_10_35_pct"] = nameof(Native.BshDiagnosis.Shadows10_35Pct),
                ["midtones_35_65_pct"] = nameof(Native.BshDiagnosis.Midtones35_65Pct),
                ["lights_65_90_pct"] = nameof(Native.BshDiagnosis.Lights65_90Pct),
                ["highlights_90_100_pct"] = nameof(Native.BshDiagnosis.Highlights90_100Pct),
                ["mean_luma_0_1"] = nameof(Native.BshDiagnosis.MeanLuma01),
                ["luma_p01"] = nameof(Native.BshDiagnosis.LumaP01),
                ["luma_p05"] = nameof(Native.BshDiagnosis.LumaP05),
                ["luma_p25"] = nameof(Native.BshDiagnosis.LumaP25),
                ["luma_p50"] = nameof(Native.BshDiagnosis.LumaP50),
                ["luma_p75"] = nameof(Native.BshDiagnosis.LumaP75),
                ["luma_p95"] = nameof(Native.BshDiagnosis.LumaP95),
                ["luma_p99"] = nameof(Native.BshDiagnosis.LumaP99),
                ["dynamic_spread_p95_minus_p05"] = nameof(Native.BshDiagnosis.DynamicSpreadP95MinusP05),
                ["shadow_crush_pct"] = nameof(Native.BshDiagnosis.ShadowCrushPct),
                ["white_blowout_pct"] = nameof(Native.BshDiagnosis.WhiteBlowoutPct),
                ["channel_clip_high_any_pct"] = nameof(Native.BshDiagnosis.ChannelClipHighAnyPct),
                ["channel_clip_high_r_pct"] = nameof(Native.BshDiagnosis.ChannelClipHighRPct),
                ["channel_clip_high_g_pct"] = nameof(Native.BshDiagnosis.ChannelClipHighGPct),
                ["channel_clip_high_b_pct"] = nameof(Native.BshDiagnosis.ChannelClipHighBPct),
                ["neutral_midtone_coverage_pct"] = nameof(Native.BshDiagnosis.NeutralMidtoneCoveragePct),
                ["r_over_g"] = nameof(Native.BshDiagnosis.ROverG),
                ["b_over_g"] = nameof(Native.BshDiagnosis.BOverG),
                ["cast_hint"] = nameof(Native.BshDiagnosis.CastHint),
                ["mean_s_pct"] = nameof(Native.BshDiagnosis.MeanSPct),
                ["p95_s_pct"] = nameof(Native.BshDiagnosis.P95SPct),
                ["low_sat_pct"] = nameof(Native.BshDiagnosis.LowSatPct),
                ["melting_saturation_pct"] = nameof(Native.BshDiagnosis.MeltingSaturationPct),
                ["melting_warning"] = nameof(Native.BshDiagnosis.MeltingWarning),
                ["reserved"] = nameof(Native.BshDiagnosis.Reserved),
                ["hsl_channels"] = nameof(Native.BshDiagnosis.HslChannel0),
            },
            UnrolledArrays: new[]
            {
                new UnrolledArray(
                    "hsl_channels",
                    new[]
                    {
                        nameof(Native.BshDiagnosis.HslChannel0),
                        nameof(Native.BshDiagnosis.HslChannel1),
                        nameof(Native.BshDiagnosis.HslChannel2),
                        nameof(Native.BshDiagnosis.HslChannel3),
                        nameof(Native.BshDiagnosis.HslChannel4),
                        nameof(Native.BshDiagnosis.HslChannel5),
                        nameof(Native.BshDiagnosis.HslChannel6),
                        nameof(Native.BshDiagnosis.HslChannel7),
                    },
                    ElementCStruct: "sony2fuji_bsh_hsl_channel_stats"),
            }),
        ["sony2fuji_bsh_sample_query"] = new(
            typeof(Native.BshSampleQuery),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.BshSampleQuery.Version),
                ["struct_size"] = nameof(Native.BshSampleQuery.StructSize),
                ["norm_x"] = nameof(Native.BshSampleQuery.NormX),
                ["norm_y"] = nameof(Native.BshSampleQuery.NormY),
                ["radius_norm"] = nameof(Native.BshSampleQuery.RadiusNorm),
                ["reserved"] = nameof(Native.BshSampleQuery.Reserved),
            }),
        ["sony2fuji_bsh_sample_result"] = new(
            typeof(Native.BshSampleResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.BshSampleResult.Version),
                ["struct_size"] = nameof(Native.BshSampleResult.StructSize),
                ["width"] = nameof(Native.BshSampleResult.Width),
                ["height"] = nameof(Native.BshSampleResult.Height),
                ["pixel_x"] = nameof(Native.BshSampleResult.PixelX),
                ["pixel_y"] = nameof(Native.BshSampleResult.PixelY),
                ["sample_count"] = nameof(Native.BshSampleResult.SampleCount),
                ["nearest_hsl_channel"] = nameof(Native.BshSampleResult.NearestHslChannel),
                ["linear_rgb"] = nameof(Native.BshSampleResult.LinearRgb),
                ["srgb_rgb"] = nameof(Native.BshSampleResult.SrgbRgb),
                ["hsb"] = nameof(Native.BshSampleResult.Hsb),
                ["rgb_8bit"] = nameof(Native.BshSampleResult.Rgb8Bit),
            }),
        ["sony2fuji_agent_anchor_sample"] = new(
            typeof(Native.AgentAnchorSample),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["hue_deg"] = nameof(Native.AgentAnchorSample.HueDeg),
                ["saturation_pct"] = nameof(Native.AgentAnchorSample.SaturationPct),
                ["brightness_pct"] = nameof(Native.AgentAnchorSample.BrightnessPct),
                ["luma"] = nameof(Native.AgentAnchorSample.Luma),
                ["is_skin"] = nameof(Native.AgentAnchorSample.IsSkin),
                ["reserved"] = nameof(Native.AgentAnchorSample.Reserved),
            }),
        ["sony2fuji_agent_scopes"] = new(
            typeof(Native.AgentScopes),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.AgentScopes.Version),
                ["struct_size"] = nameof(Native.AgentScopes.StructSize),
                ["highlight_clip_pct"] = nameof(Native.AgentScopes.HighlightClipPct),
                ["shadow_clip_pct"] = nameof(Native.AgentScopes.ShadowClipPct),
                ["oversat_pct"] = nameof(Native.AgentScopes.OversatPct),
                ["luma_mean"] = nameof(Native.AgentScopes.LumaMean),
                ["channel_clip_high_any_pct"] = nameof(Native.AgentScopes.ChannelClipHighAnyPct),
                ["skin_source"] = nameof(Native.AgentScopes.SkinSource),
                ["skin_anchor_index"] = nameof(Native.AgentScopes.SkinAnchorIndex),
                ["skin_detected"] = nameof(Native.AgentScopes.SkinDetected),
                ["skin_in_target_window"] = nameof(Native.AgentScopes.SkinInTargetWindow),
                ["skin_hue_deg"] = nameof(Native.AgentScopes.SkinHueDeg),
                ["skin_saturation_pct"] = nameof(Native.AgentScopes.SkinSaturationPct),
                ["skin_lightness_pct"] = nameof(Native.AgentScopes.SkinLightnessPct),
                ["skin_luma"] = nameof(Native.AgentScopes.SkinLuma),
                ["histogram_bin_count"] = nameof(Native.AgentScopes.HistogramBinCount),
                ["reserved"] = nameof(Native.AgentScopes.Reserved),
                ["histogram"] = nameof(Native.AgentScopes.Histogram),
            }),
        ["sony2fuji_agent_probe_result"] = new(
            typeof(Native.AgentProbeResult),
            new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["version"] = nameof(Native.AgentProbeResult.Version),
                ["struct_size"] = nameof(Native.AgentProbeResult.StructSize),
                ["sample_count"] = nameof(Native.AgentProbeResult.SampleCount),
                ["nearest_hsl_channel"] = nameof(Native.AgentProbeResult.NearestHslChannel),
                ["rgb_8bit"] = nameof(Native.AgentProbeResult.Rgb8Bit),
                ["reserved"] = nameof(Native.AgentProbeResult.Reserved),
                ["anchor"] = nameof(Native.AgentProbeResult.Anchor),
            }),
    };

    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static bool TryGetUnmanagedScalarWidth(UnmanagedType unmanagedType, out int sizeBytes)
    {
        switch (unmanagedType)
        {
            case UnmanagedType.I1:
            case UnmanagedType.U1:
                sizeBytes = 1;
                return true;
            case UnmanagedType.I2:
            case UnmanagedType.U2:
                sizeBytes = 2;
                return true;
            case UnmanagedType.I4:
            case UnmanagedType.U4:
            case UnmanagedType.R4:
            case UnmanagedType.Bool:
                sizeBytes = 4;
                return true;
            case UnmanagedType.I8:
            case UnmanagedType.U8:
            case UnmanagedType.R8:
            case UnmanagedType.SysInt:
            case UnmanagedType.SysUInt:
                sizeBytes = 8;
                return true;
            default:
                sizeBytes = 0;
                return false;
        }
    }

    private static bool TryGetValueTypeUnmanagedSize(Type valueType, out int sizeBytes)
    {
        if (!valueType.IsValueType)
        {
            sizeBytes = 0;
            return false;
        }
        if (valueType == typeof(IntPtr) || valueType == typeof(UIntPtr))
        {
            sizeBytes = IntPtr.Size;
            return true;
        }
        if (valueType.IsEnum)
        {
            sizeBytes = Marshal.SizeOf(Enum.GetUnderlyingType(valueType));
            return true;
        }
        sizeBytes = Marshal.SizeOf(valueType);
        return true;
    }

    private static bool TryGetManagedFieldSize(FieldInfo fieldInfo, out int sizeBytes, out string error)
    {
        var marshalAs = fieldInfo.GetCustomAttribute<MarshalAsAttribute>();
        if (marshalAs is not null)
        {
            switch (marshalAs.Value)
            {
                case UnmanagedType.ByValArray:
                {
                    if (!fieldInfo.FieldType.IsArray || fieldInfo.FieldType.GetElementType() is not { } elementType)
                    {
                        sizeBytes = 0;
                        error = "[MarshalAs(ByValArray)] requires an array field type";
                        return false;
                    }
                    if (marshalAs.SizeConst <= 0)
                    {
                        sizeBytes = 0;
                        error = $"[MarshalAs(ByValArray)] must declare positive SizeConst (got {marshalAs.SizeConst})";
                        return false;
                    }
                    if (!TryGetValueTypeUnmanagedSize(elementType, out var elementSize))
                    {
                        sizeBytes = 0;
                        error = $"unsupported ByValArray element type {elementType.Name}";
                        return false;
                    }
                    if (TryGetUnmanagedScalarWidth(marshalAs.ArraySubType, out var subTypeSize) && subTypeSize != elementSize)
                    {
                        sizeBytes = 0;
                        error = $"ByValArray ArraySubType ({marshalAs.ArraySubType}={subTypeSize}B) mismatches {elementType.Name} ({elementSize}B)";
                        return false;
                    }
                    sizeBytes = marshalAs.SizeConst * elementSize;
                    error = string.Empty;
                    return true;
                }
                case UnmanagedType.LPUTF8Str:
                case UnmanagedType.LPStr:
                case UnmanagedType.LPWStr:
                case UnmanagedType.LPTStr:
                {
                    if (fieldInfo.FieldType != typeof(string))
                    {
                        sizeBytes = 0;
                        error = $"[MarshalAs({marshalAs.Value})] expects string field, got {fieldInfo.FieldType.Name}";
                        return false;
                    }
                    sizeBytes = IntPtr.Size;
                    error = string.Empty;
                    return true;
                }
                default:
                {
                    if (TryGetUnmanagedScalarWidth(marshalAs.Value, out sizeBytes))
                    {
                        error = string.Empty;
                        return true;
                    }
                    sizeBytes = 0;
                    error = $"unsupported [MarshalAs({marshalAs.Value})]";
                    return false;
                }
            }
        }

        if (typeof(Delegate).IsAssignableFrom(fieldInfo.FieldType))
        {
            if (fieldInfo.FieldType.GetCustomAttribute<UnmanagedFunctionPointerAttribute>() is null)
            {
                sizeBytes = 0;
                error = $"delegate field type {fieldInfo.FieldType.Name} is missing [UnmanagedFunctionPointer]";
                return false;
            }
            sizeBytes = IntPtr.Size;
            error = string.Empty;
            return true;
        }

        if (TryGetValueTypeUnmanagedSize(fieldInfo.FieldType, out sizeBytes))
        {
            error = string.Empty;
            return true;
        }

        sizeBytes = 0;
        error = $"reference field of type {fieldInfo.FieldType.Name} is missing [MarshalAs]";
        return false;
    }

    private static string ResolveFixturePath()
    {
        const string relativePath = "Shared/fixtures/abi-layout-v1.json";
        if (File.Exists(relativePath)) return relativePath;
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relativePath);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException("ABI layout fixture not found: " + relativePath);
    }

    internal static void Run()
    {
        Check(IntPtr.Size == 8, "C ABI layout reconciliation requires a 64-bit process");

        using var document = JsonDocument.Parse(File.ReadAllText(ResolveFixturePath()));
        var root = document.RootElement;
        Check(root.GetProperty("version").GetInt32() == 1, "ABI layout fixture version must be 1");

        var sources = root.GetProperty("source").EnumerateArray().Select(item => item.GetString()).ToArray();
        Check(sources.SequenceEqual(new[]
        {
            "lutools/include/sony2fuji/ffi/sony2fuji_c.h",
            "lutools/include/sony2fuji/ffi/sony2fuji_hdr.h",
        }), "ABI layout fixture sources must match canonical C ABI headers");

        var errors = new List<string>();
        var cSizes = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var entry in root.GetProperty("structs").EnumerateArray())
        {
            var cName = entry.GetProperty("name").GetString()
                ?? throw new InvalidDataException("Missing struct name in ABI layout fixture");
            Check(cSizes.TryAdd(cName, entry.GetProperty("size").GetInt32()),
                "Duplicate struct in ABI layout fixture: " + cName);
        }

        foreach (var entry in root.GetProperty("structs").EnumerateArray())
        {
            var cName = entry.GetProperty("name").GetString()!;

            if (UnmappedInNative.Contains(cName))
            {
                Check(!Mappings.ContainsKey(cName), "Struct cannot be both mapped and unmapped: " + cName);
                continue;
            }

            if (!Mappings.TryGetValue(cName, out var mapping))
            {
                errors.Add($"{cName}: missing C# mapping in AbiLayoutChecks");
                continue;
            }

            var clrFields = mapping.ClrType.GetFields(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance);
            var clrFieldByName = clrFields.ToDictionary(field => field.Name, StringComparer.Ordinal);
            var clrFieldOffsets = clrFields.ToDictionary(
                field => field.Name,
                field => Marshal.OffsetOf(mapping.ClrType, field.Name).ToInt32(),
                StringComparer.Ordinal);
            var clrFieldSizes = new Dictionary<string, int>(StringComparer.Ordinal);
            foreach (var fieldInfo in clrFields)
            {
                if (!TryGetManagedFieldSize(fieldInfo, out var managedSize, out var sizeError))
                {
                    errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{fieldInfo.Name}: {sizeError}");
                }
                else
                {
                    clrFieldSizes[fieldInfo.Name] = managedSize;
                }
            }
            var actualStructSize = Marshal.SizeOf(mapping.ClrType);

            var expectedSize = cSizes[cName];
            if (mapping.PrefixEndField is { } prefixEndField)
            {
                if (!clrFieldOffsets.TryGetValue(prefixEndField, out var actualPrefixSize))
                {
                    errors.Add($"{cName} -> Native.{mapping.ClrType.Name}: PrefixEndField '{prefixEndField}' not found on struct");
                }
                else if (actualPrefixSize != expectedSize)
                {
                    errors.Add($"{cName} -> Native.{mapping.ClrType.Name} (prefix before {prefixEndField}): C size={expectedSize}, C# offset={actualPrefixSize}");
                }
            }
            else
            {
                if (actualStructSize != expectedSize)
                {
                    errors.Add($"{cName} -> Native.{mapping.ClrType.Name}: C size={expectedSize}, C# Marshal.SizeOf={actualStructSize}");
                }
            }

            var coveredClrFields = new HashSet<string>(StringComparer.Ordinal);
            var seenMappedClrFields = new HashSet<string>(StringComparer.Ordinal);
            foreach (var (mappedCField, mappedClrField) in mapping.Fields)
            {
                if (!seenMappedClrFields.Add(mappedClrField))
                {
                    errors.Add($"{cName}: duplicate C# field target Native.{mapping.ClrType.Name}.{mappedClrField} in mapping table");
                }
                if (!clrFieldOffsets.ContainsKey(mappedClrField))
                {
                    errors.Add($"{cName}.{mappedCField} -> Native.{mapping.ClrType.Name}.{mappedClrField}: C# field not found on struct");
                }
                else
                {
                    coveredClrFields.Add(mappedClrField);
                }
            }

            var unrolledCFields = mapping.UnrolledArrays?.Select(item => item.CField).ToHashSet(StringComparer.Ordinal)
                ?? new HashSet<string>(StringComparer.Ordinal);

            var cFieldList = new List<(string Name, int Offset, int Size)>();
            var cFieldOffsets = new Dictionary<string, int>(StringComparer.Ordinal);
            foreach (var field in entry.GetProperty("fields").EnumerateArray())
            {
                var cField = field.GetProperty("name").GetString()
                    ?? throw new InvalidDataException($"Missing field name in {cName}");
                var expectedOffset = field.GetProperty("offset").GetInt32();
                var expectedFieldSize = field.GetProperty("size").GetInt32();
                Check(expectedFieldSize > 0, $"Invalid non-positive field size for {cName}.{cField}");
                cFieldList.Add((cField, expectedOffset, expectedFieldSize));
                cFieldOffsets.Add(cField, expectedOffset);

                if (!mapping.Fields.TryGetValue(cField, out var clrField))
                {
                    errors.Add($"{cName}.{cField} (C offset={expectedOffset}, size={expectedFieldSize}): missing field mapping on Native.{mapping.ClrType.Name}");
                    continue;
                }

                if (clrFieldOffsets.TryGetValue(clrField, out var actualOffset) && actualOffset != expectedOffset)
                {
                    errors.Add($"{cName}.{cField} -> Native.{mapping.ClrType.Name}.{clrField}: C offset={expectedOffset}, C# offset={actualOffset}");
                }

                var isFlattenedBaseField = cField == "base" && mapping.FlattenedBaseCStruct is not null;
                if (!unrolledCFields.Contains(cField) && !isFlattenedBaseField
                    && clrFieldSizes.TryGetValue(clrField, out var actualFieldSize)
                    && actualFieldSize != expectedFieldSize)
                {
                    errors.Add($"{cName}.{cField} -> Native.{mapping.ClrType.Name}.{clrField}: C size={expectedFieldSize}, C# marshaled size={actualFieldSize}");
                }
            }

            foreach (var mappedCField in mapping.Fields.Keys)
            {
                if (!cFieldOffsets.ContainsKey(mappedCField))
                {
                    errors.Add($"{cName}.{mappedCField}: mapped in C# check but absent from fixture");
                }
            }

            if (mapping.FlattenedBaseCStruct is { } flattenedBaseCStruct)
            {
                if (!Mappings.TryGetValue(flattenedBaseCStruct, out var baseMapping) || baseMapping.ClrType != mapping.ClrType)
                {
                    errors.Add($"{cName}: invalid FlattenedBaseCStruct '{flattenedBaseCStruct}' for Native.{mapping.ClrType.Name}");
                }
                else
                {
                    if (!cFieldOffsets.TryGetValue("base", out var baseOffset) || baseOffset != 0)
                    {
                        errors.Add($"{cName}: FlattenedBaseCStruct requires C 'base' field at offset 0");
                    }
                    var baseBound = cFieldList.Count > 1 ? cFieldList[1].Offset : expectedSize;
                    if (cSizes.TryGetValue(flattenedBaseCStruct, out var baseSize) && baseSize > baseBound)
                    {
                        errors.Add($"{cName}: flattened base {flattenedBaseCStruct} size ({baseSize}) exceeds limit {baseBound}");
                    }
                    if (cFieldList.Count > 0 && cFieldList[0].Name == "base")
                    {
                        var expectedBaseFieldSize = cFieldList[0].Size;
                        if (cSizes.TryGetValue(flattenedBaseCStruct, out var baseStructSize) && baseStructSize != expectedBaseFieldSize)
                        {
                            errors.Add($"{cName}.base: C field size={expectedBaseFieldSize} mismatches {flattenedBaseCStruct} size={baseStructSize}");
                        }
                        if (baseMapping.PrefixEndField is { } basePrefixField
                            && clrFieldOffsets.TryGetValue(basePrefixField, out var flattenedPrefixEnd)
                            && flattenedPrefixEnd != expectedBaseFieldSize)
                        {
                            errors.Add($"{cName}.base -> Native.{mapping.ClrType.Name} (flattened prefix before {basePrefixField}): C size={expectedBaseFieldSize}, C# span={flattenedPrefixEnd}");
                        }
                    }
                    foreach (var baseClrField in baseMapping.Fields.Values)
                    {
                        if (clrFieldOffsets.ContainsKey(baseClrField))
                        {
                            coveredClrFields.Add(baseClrField);
                        }
                    }
                    if (baseMapping.UnrolledArrays is { } baseArrays)
                    {
                        foreach (var baseArray in baseArrays)
                        {
                            foreach (var baseClrField in baseArray.ClrFields)
                            {
                                if (clrFieldOffsets.ContainsKey(baseClrField))
                                {
                                    coveredClrFields.Add(baseClrField);
                                }
                            }
                        }
                    }
                }
            }

            if (mapping.UnrolledArrays is { } unrolledArrays)
            {
                foreach (var array in unrolledArrays)
                {
                    var cFieldIndex = cFieldList.FindIndex(item => item.Name == array.CField);
                    if (cFieldIndex < 0)
                    {
                        errors.Add($"{cName}.{array.CField}: UnrolledArray C field absent from fixture");
                        continue;
                    }

                    if (array.ClrFields.Count == 0)
                    {
                        errors.Add($"{cName}.{array.CField}: UnrolledArray must list at least one C# field");
                        continue;
                    }

                    if (!mapping.Fields.TryGetValue(array.CField, out var headClrField) || headClrField != array.ClrFields[0])
                    {
                        errors.Add($"{cName}.{array.CField}: UnrolledArray head '{array.ClrFields[0]}' must match Fields['{array.CField}']");
                    }

                    var baseOffset = cFieldList[cFieldIndex].Offset;
                    var expectedArraySize = cFieldList[cFieldIndex].Size;
                    var stride = array.ElementCStruct is { } elementStruct ? cSizes[elementStruct] : array.ElementBytes;
                    if (stride <= 0)
                    {
                        errors.Add($"{cName}.{array.CField}: UnrolledArray element stride must be positive (got {stride})");
                        continue;
                    }

                    var seenElements = new HashSet<string>(StringComparer.Ordinal);
                    for (var index = 0; index < array.ClrFields.Count; index++)
                    {
                        var clrField = array.ClrFields[index];
                        if (!seenElements.Add(clrField))
                        {
                            errors.Add($"{cName}.{array.CField}[{index}]: duplicate C# field Native.{mapping.ClrType.Name}.{clrField} in UnrolledArray");
                            continue;
                        }

                        if (!clrFieldByName.ContainsKey(clrField))
                        {
                            errors.Add($"{cName}.{array.CField}[{index}] -> Native.{mapping.ClrType.Name}.{clrField}: C# field not found on struct");
                            continue;
                        }

                        coveredClrFields.Add(clrField);

                        var expectedOffset = baseOffset + index * stride;
                        var actualOffset = clrFieldOffsets[clrField];
                        if (actualOffset != expectedOffset)
                        {
                            errors.Add($"{cName}.{array.CField}[{index}] -> Native.{mapping.ClrType.Name}.{clrField}: C offset={expectedOffset}, C# offset={actualOffset}");
                        }

                        if (clrFieldSizes.TryGetValue(clrField, out var elementSize) && elementSize != stride)
                        {
                            errors.Add($"{cName}.{array.CField}[{index}] -> Native.{mapping.ClrType.Name}.{clrField}: expected element size={stride}, C# marshaled size={elementSize}");
                        }
                    }

                    var actualArraySize = array.ClrFields.Count * stride;
                    if (actualArraySize != expectedArraySize)
                    {
                        var tailField = array.ClrFields[array.ClrFields.Count - 1];
                        errors.Add($"{cName}.{array.CField} (tail Native.{mapping.ClrType.Name}.{tailField}): C size={expectedArraySize}, C# unrolled size={actualArraySize}");
                    }

                    var expectedSpanLimit = cFieldIndex + 1 < cFieldList.Count
                        ? cFieldList[cFieldIndex + 1].Offset
                        : expectedSize;
                    var actualSpanEnd = baseOffset + actualArraySize;
                    if (actualSpanEnd > expectedSpanLimit)
                    {
                        var tailField = array.ClrFields[array.ClrFields.Count - 1];
                        errors.Add($"{cName}.{array.CField} (tail Native.{mapping.ClrType.Name}.{tailField}): unrolled span [{baseOffset}..{actualSpanEnd}) exceeds C span limit {expectedSpanLimit}");
                    }
                }
            }

            var reservedFields = new Dictionary<string, ReservedFieldSpec>(StringComparer.Ordinal);
            if (mapping.ReservedFields is { } declaredReserved)
            {
                foreach (var spec in declaredReserved)
                {
                    if (!reservedFields.TryAdd(spec.ClrField, spec))
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: duplicate ReservedFieldSpec declaration");
                        continue;
                    }

                    if (string.IsNullOrWhiteSpace(spec.Reason))
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: ReservedFieldSpec must state a non-empty reason");
                    }

                    if (coveredClrFields.Contains(spec.ClrField))
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: field is already mapped to C ABI and cannot also be declared as reserved/padding");
                    }

                    if (!clrFieldOffsets.TryGetValue(spec.ClrField, out var actualOffset))
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: declared reserved/padding field not found on struct");
                        continue;
                    }

                    if (spec.StartOffset < 0 || spec.EndOffset <= spec.StartOffset || spec.EndOffset > actualStructSize)
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: invalid reserved byte range [{spec.StartOffset}..{spec.EndOffset}) for struct size {actualStructSize}");
                        continue;
                    }

                    if (actualOffset != spec.StartOffset)
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: reserved StartOffset={spec.StartOffset}, C# offset={actualOffset}");
                    }

                    if (clrFieldSizes.TryGetValue(spec.ClrField, out var reservedFieldSize)
                        && reservedFieldSize != spec.EndOffset - spec.StartOffset)
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: reserved width {spec.EndOffset - spec.StartOffset}B mismatches C# marshaled size={reservedFieldSize}B");
                    }

                    var nextFieldOffset = clrFieldOffsets.Values
                        .Where(offset => offset > actualOffset)
                        .DefaultIfEmpty(actualStructSize)
                        .Min();
                    if (spec.EndOffset > nextFieldOffset)
                    {
                        errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{spec.ClrField}: reserved range [{spec.StartOffset}..{spec.EndOffset}) overlaps next field/end at offset {nextFieldOffset}");
                    }
                }
            }

            foreach (var fieldInfo in clrFields)
            {
                if (!coveredClrFields.Contains(fieldInfo.Name) && !reservedFields.ContainsKey(fieldInfo.Name))
                {
                    var fieldOffset = clrFieldOffsets[fieldInfo.Name];
                    errors.Add($"{cName} -> Native.{mapping.ClrType.Name}.{fieldInfo.Name} (C# offset={fieldOffset}): unmapped instance field; map to C ABI or declare in ReservedFields with explicit [start..end) byte range");
                }
            }
        }

        Check(cSizes.ContainsKey("sony2fuji_hdr_request_v8"),
            "ABI layout fixture must cover sony2fuji_hdr_request_v8");
        Check(cSizes.ContainsKey("sony2fuji_hdr_request_v9"),
            "ABI layout fixture must cover sony2fuji_hdr_request_v9");

        foreach (var mappedCStruct in Mappings.Keys)
        {
            if (!cSizes.ContainsKey(mappedCStruct))
            {
                errors.Add($"{mappedCStruct}: mapped in AbiLayoutChecks but missing from ABI layout fixture");
            }
        }

        foreach (var (localType, expectedSize) in LocalNativeStructSizes)
        {
            var actualSize = Marshal.SizeOf(localType);
            if (actualSize != expectedSize)
            {
                errors.Add($"Native.{localType.Name}: expected local C ABI size={expectedSize}, C# Marshal.SizeOf={actualSize}");
            }
        }

        var mappedClrTypes = Mappings.Values.Select(item => item.ClrType).ToHashSet();
        var nativeStructs = typeof(Native)
            .GetNestedTypes(BindingFlags.Public | BindingFlags.NonPublic)
            .Where(type => type.IsValueType && !type.IsEnum && !Attribute.IsDefined(type, typeof(CompilerGeneratedAttribute)));
        foreach (var nativeStruct in nativeStructs)
        {
            if (!mappedClrTypes.Contains(nativeStruct) && !LocalNativeStructSizes.ContainsKey(nativeStruct))
            {
                errors.Add($"Native.{nativeStruct.Name}: unmapped managed P/Invoke struct");
            }
        }

        var boundFunctionCount = ReconcileNativeBindings(root, errors);
        var mirroredEnumValueCount = ReconcileEnumMirrors(root, errors);

        if (errors.Count > 0)
        {
            throw new Exception("ABI layout drift detected:\n" + string.Join("\n", errors));
        }

        Console.WriteLine($"PASS: Windows Native.cs ABI layout matches {Mappings.Count} C struct definitions ({cSizes.Count} total in fixture) and {boundFunctionCount} [DllImport] bindings");
        Console.WriteLine($"PASS: Windows mirrors of C ABI enums match the fixture ({EnumTypeMirrors.Length} C# enums, {ConstantMirrors.Length} constants, {mirroredEnumValueCount} values compared)");
    }

    private static string PascalCase(string upperSnake) => string.Concat(
        upperSnake.Split('_', StringSplitOptions.RemoveEmptyEntries)
            .Select(part => part[..1] + part[1..].ToLowerInvariant()));

    private static int ReconcileEnumMirrors(JsonElement root, List<string> errors)
    {
        var enumSizes = new Dictionary<string, int>(StringComparer.Ordinal);
        var enumValues = new Dictionary<string, List<(string Name, long Value)>>(StringComparer.Ordinal);
        var valueByName = new Dictionary<string, long>(StringComparer.Ordinal);
        foreach (var entry in root.GetProperty("enums").EnumerateArray())
        {
            var cEnum = entry.GetProperty("enum").GetString()
                ?? throw new InvalidDataException("Missing enum name in ABI layout fixture");
            enumSizes[cEnum] = entry.GetProperty("size").GetInt32();
            var values = new List<(string Name, long Value)>();
            foreach (var item in entry.GetProperty("values").EnumerateArray())
            {
                var name = item.GetProperty("name").GetString()
                    ?? throw new InvalidDataException($"Missing enumerator name in {cEnum}");
                var value = item.GetProperty("value").GetInt64();
                values.Add((name, value));
                valueByName[name] = value;
            }
            enumValues[cEnum] = values;
        }

        var compared = 0;
        foreach (var mirror in EnumTypeMirrors)
        {
            var label = $"{mirror.CEnum} -> {mirror.ClrType.Name}";
            if (!enumValues.TryGetValue(mirror.CEnum, out var cValues))
            {
                errors.Add($"{label}: C enum absent from abi-layout-v1.json enums");
                continue;
            }
            var underlyingSize = Marshal.SizeOf(Enum.GetUnderlyingType(mirror.ClrType));
            if (underlyingSize != enumSizes[mirror.CEnum])
            {
                errors.Add($"{label}: C size={enumSizes[mirror.CEnum]}, C# underlying size={underlyingSize}");
            }

            var clrMembers = Enum.GetNames(mirror.ClrType).ToDictionary(
                name => name,
                name => Convert.ToInt64(Enum.Parse(mirror.ClrType, name)),
                StringComparer.Ordinal);
            var matched = new HashSet<string>(StringComparer.Ordinal);
            foreach (var (cName, cValue) in cValues)
            {
                if (!cName.StartsWith(mirror.CPrefix, StringComparison.Ordinal))
                {
                    errors.Add($"{label}: {cName} lacks the expected prefix {mirror.CPrefix}");
                    continue;
                }
                var clrName = mirror.Renamed is { } renamed && renamed.TryGetValue(cName, out var alias)
                    ? alias
                    : PascalCase(cName[mirror.CPrefix.Length..]);
                if (!clrMembers.TryGetValue(clrName, out var clrValue))
                {
                    errors.Add($"{label}: fixture value {cName}={cValue} has no C# member {mirror.ClrType.Name}.{clrName}");
                    continue;
                }
                matched.Add(clrName);
                compared++;
                if (clrValue != cValue)
                {
                    errors.Add($"{label}: {cName}={cValue} but {mirror.ClrType.Name}.{clrName}={clrValue}");
                }
            }
            var clientOnly = mirror.ClientOnly ?? Array.Empty<string>();
            foreach (var (clrName, clrValue) in clrMembers)
            {
                if (matched.Contains(clrName)) continue;
                if (clientOnly.Contains(clrName))
                {
                    if (cValues.Any(item => item.Value == clrValue))
                    {
                        errors.Add($"{label}: client-only member {mirror.ClrType.Name}.{clrName}={clrValue} collides with a fixture value");
                    }
                    continue;
                }
                errors.Add($"{label}: C# member {mirror.ClrType.Name}.{clrName}={clrValue} has no fixture counterpart");
            }
        }

        foreach (var mirror in ConstantMirrors)
        {
            if (!valueByName.TryGetValue(mirror.CName, out var cValue))
            {
                errors.Add($"{mirror.Source}: mirrors {mirror.CName}, which is absent from abi-layout-v1.json enums");
                continue;
            }
            compared++;
            if (mirror.Value != cValue)
            {
                errors.Add($"{mirror.Source}={mirror.Value} but fixture {mirror.CName}={cValue}");
            }
        }
        return compared;
    }

    private static int ReconcileNativeBindings(JsonElement root, List<string> errors)
    {
        var abiFunctions = new Dictionary<string, (string ReturnType, int ParamCount)>(StringComparer.Ordinal);
        foreach (var entry in root.GetProperty("functions").EnumerateArray())
        {
            var name = entry.GetProperty("name").GetString()
                ?? throw new InvalidDataException("Missing function name in ABI layout fixture");
            var symbol = entry.GetProperty("symbol").GetString()
                ?? throw new InvalidDataException($"Missing symbol for {name} in ABI layout fixture");
            if (symbol != name)
            {
                errors.Add($"{name}: ABI fixture symbol '{symbol}' differs from name");
            }
            var returnType = entry.GetProperty("return_type").GetString()
                ?? throw new InvalidDataException($"Missing return_type for {name} in ABI layout fixture");
            var paramCount = entry.GetProperty("params").GetArrayLength();
            if (!abiFunctions.TryAdd(name, (returnType, paramCount)))
            {
                errors.Add($"Duplicate function in ABI layout fixture: {name}");
            }
        }

        const BindingFlags StaticMethods = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.DeclaredOnly;
        var assemblies = new[] { typeof(Native).Assembly, typeof(MainWindow).Assembly }.Distinct();
        foreach (var assembly in assemblies)
        {
            foreach (var type in assembly.GetTypes())
            {
                foreach (var method in type.GetMethods(StaticMethods))
                {
                    var dllImport = method.GetCustomAttribute<DllImportAttribute>();
                    if (dllImport is null || !string.Equals(dllImport.Value, "sony2fuji.dll", StringComparison.OrdinalIgnoreCase))
                        continue;
                    if (type != typeof(Native))
                    {
                        errors.Add($"{type.FullName}.{method.Name}: sony2fuji.dll [DllImport] must be consolidated in Native");
                    }
                }
            }
        }

        var boundEntryPoints = new HashSet<string>(StringComparer.Ordinal);
        var bindingCount = 0;
        foreach (var method in typeof(Native).GetMethods(StaticMethods))
        {
            var dllImport = method.GetCustomAttribute<DllImportAttribute>();
            if (dllImport is null) continue;
            bindingCount++;
            if (!string.Equals(dllImport.Value, "sony2fuji.dll", StringComparison.OrdinalIgnoreCase))
            {
                errors.Add($"Native.{method.Name}: unexpected [DllImport] library '{dllImport.Value}'");
                continue;
            }
            if (dllImport.CallingConvention != CallingConvention.Cdecl)
            {
                errors.Add($"Native.{method.Name}: expected CallingConvention.Cdecl, got {dllImport.CallingConvention}");
            }

            var entryPoint = string.IsNullOrEmpty(dllImport.EntryPoint) ? method.Name : dllImport.EntryPoint;
            boundEntryPoints.Add(entryPoint);

            if (LocalNativeEntryPoints.Contains(entryPoint))
            {
                if (abiFunctions.ContainsKey(entryPoint))
                {
                    errors.Add($"Native.{method.Name} ({entryPoint}): listed in LocalNativeEntryPoints but present in shared ABI fixture");
                }
                continue;
            }

            if (!abiFunctions.TryGetValue(entryPoint, out var abiFunc))
            {
                errors.Add($"Native.{method.Name}: entry point '{entryPoint}' not found in abi-layout-v1.json functions");
                continue;
            }

            var actualParamCount = method.GetParameters().Length;
            if (actualParamCount != abiFunc.ParamCount)
            {
                errors.Add($"Native.{method.Name} ({entryPoint}): C param count={abiFunc.ParamCount}, C# param count={actualParamCount}");
            }

            var cIsVoid = string.Equals(abiFunc.ReturnType, "void", StringComparison.Ordinal);
            var csIsVoid = method.ReturnType == typeof(void);
            if (cIsVoid != csIsVoid)
            {
                errors.Add($"Native.{method.Name} ({entryPoint}): C return='{abiFunc.ReturnType}', C# return={method.ReturnType.Name}");
            }
        }

        if (bindingCount == 0)
        {
            errors.Add("Native: no [DllImport] bindings discovered via reflection");
        }

        foreach (var localEntryPoint in LocalNativeEntryPoints)
        {
            if (!boundEntryPoints.Contains(localEntryPoint))
            {
                errors.Add($"LocalNativeEntryPoints: '{localEntryPoint}' is no longer declared on Native");
            }
        }

        foreach (var unbound in UnboundAbiFunctions)
        {
            if (!abiFunctions.ContainsKey(unbound))
            {
                errors.Add($"UnboundAbiFunctions: '{unbound}' is absent from abi-layout-v1.json functions");
            }
            else if (boundEntryPoints.Contains(unbound))
            {
                errors.Add($"UnboundAbiFunctions: '{unbound}' is now bound on Native; remove from UnboundAbiFunctions");
            }
        }

        foreach (var abiName in abiFunctions.Keys)
        {
            if (!boundEntryPoints.Contains(abiName) && !UnboundAbiFunctions.Contains(abiName))
            {
                errors.Add($"{abiName}: present in abi-layout-v1.json functions but neither bound on Native nor registered in UnboundAbiFunctions");
            }
        }

        return bindingCount;
    }
}
