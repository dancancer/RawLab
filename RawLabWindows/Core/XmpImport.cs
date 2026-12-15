using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Xml;

namespace RawLab.Windows;

internal enum XmpImportKind
{
    Unknown = 0,
    EnhancedProfile = 1,
    ParametricPreset = 2,
}

internal sealed record XmpSkippedItem(string Key, string Reason, string Detail)
{
    internal string LocalizedReason => Reason switch
    {
        "unsupported_adobe_camera_profile" => Loc.Text("Adobe 相机配置文件依赖专有显影配置，RawLab 不映射。"),
        "unsupported_local_or_ai_mask" => Loc.Text("局部蒙版、AI 选区或污点修复不参与 XMP 预设导入。"),
        "unsupported_point_color_encoding" => Loc.Text("Adobe 点颜色编码格式不兼容，已忽略。"),
        "unsupported_adaptive_or_proprietary" => Loc.Text("自适应或专有 Adobe 参数无法映射，已忽略。"),
        "unsupported_legacy_process_version" => Loc.Text("旧版处理流程（PV2003 / PV2010）参数不支持映射。"),
        "unsupported_geometry_or_denoise" => Loc.Text("镜头配置文件或 Adobe 降噪参数不参与 XMP 预设导入。"),
        "non_transferable_geometry" => Loc.Text("裁切或透视等几何参数不随 XMP 预设迁移。"),
        "unsupported_named_white_balance" => Loc.Text("命名白平衡预设无法直接换算为色温/色调，已忽略。"),
        "incomplete_xmp_white_balance" => Loc.Text("缺少完整色温信息，无法建立自定义白平衡。"),
        "unsupported_relative_wb" => Loc.Text("相对白平衡增量不参与 XMP 预设导入。"),
        "unsupported_vignette_style" => Loc.Text("仅支持标准暗角样式（Style 1），已忽略此样式设置。"),
        "unsupported_value" => Loc.Text("参数值格式无效或超出支持范围，已忽略。"),
        "unsupported_xmp_tag" => Loc.Text("此 Adobe Camera Raw XMP 标签暂不支持映射。"),
        _ => string.IsNullOrEmpty(Detail) ? Reason : Detail
    };
}

internal sealed record XmpLookTableMetadata(
    int HueDivisions,
    int SatDivisions,
    int ValDivisions,
    string Encoding,
    double MinAmount,
    double MaxAmount);

internal sealed record XmpRgbTableMetadata(
    int Dimensions,
    int Divisions,
    int Primaries,
    int Gamma,
    int Gamut,
    double MinAmount,
    double MaxAmount);

internal sealed record XmpImportReport(
    string Schema,
    XmpImportKind Kind,
    int KindCode,
    string? ProfileName,
    string? Group,
    string? Uuid,
    string? Copyright,
    string? PresetType,
    string? ProcessVersion,
    bool SupportsAmount,
    bool SupportsMonochrome,
    double DefaultAmount,
    bool HasLookTable,
    bool HasRgbTable,
    XmpLookTableMetadata? LookTable,
    XmpRgbTableMetadata? RgbTable,
    int? CubeContractState,
    ulong? SourceBytes,
    string? SourceSha256,
    AdjustmentPayload? PresetPayload,
    IReadOnlyList<string> MappedFields,
    IReadOnlyList<XmpSkippedItem> SkippedItems,
    IReadOnlyList<string> Warnings,
    bool SidecarWritten)
{
    private const string DcNamespace = "http://purl.org/dc/elements/1.1/";
    private const string RdfNamespace = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";

    internal bool HasRawOnlyWhiteBalance =>
        PresetPayload?.Source.IsRaw == true &&
        AdjustmentPayload.Text(PresetPayload[AdjustmentField.WhiteBalanceMode]) == "temperature";

    internal IReadOnlyList<string> LocalizedWarnings => Warnings.Select(LocalizeWarning).ToArray();

    internal static string LocalizeWarning(string warning) => warning switch
    {
        "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target" =>
            Loc.Text("包含仅适用于 RAW 的白平衡（色温/色调），无法应用到 JPEG/PNG/TIFF 等栅格照片。"),
        "ToneCurvePV2012 adjusted (approximate: >33-point decimation or monotone overshoot clamping)" =>
            Loc.Text("色调曲线已近似调整（超过 33 点重采样或非单调过冲钳制）。"),
        "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT" =>
            Loc.Text("Enhanced Profile 附带的滑块参数（crs:Parameters）不会烘焙到独立 LUT 中。"),
        _ => warning
    };

    internal string ResolvedDisplayName(string? dcTitle = null, string? sourcePath = null, string? sourceName = null)
    {
        if (!string.IsNullOrWhiteSpace(ProfileName))
            return ProfileName.Trim();
        if (!string.IsNullOrWhiteSpace(dcTitle))
            return dcTitle.Trim();
        if (!string.IsNullOrWhiteSpace(sourcePath))
        {
            var stem = Path.GetFileNameWithoutExtension(sourcePath).Trim();
            if (stem.Length > 0) return stem;
        }
        if (!string.IsNullOrWhiteSpace(sourceName))
        {
            var stem = Path.GetFileNameWithoutExtension(sourceName).Trim();
            if (stem.Length > 0) return stem;
        }
        return Loc.Text("未命名 XMP");
    }

    // 仅在原生 XMP 解析已通过安全与结构校验后调用，用于提取 dc:title 作为名称回退。
    internal static string? ExtractDcTitle(byte[]? xmlBytes)
    {
        if (xmlBytes == null || xmlBytes.Length == 0 || xmlBytes.Length > XmpImporter.MaxXmpBytes)
            return null;

        var settings = new XmlReaderSettings
        {
            DtdProcessing = DtdProcessing.Prohibit,
            XmlResolver = null,
            IgnoreComments = true,
            IgnoreProcessingInstructions = true,
            MaxCharactersInDocument = XmpImporter.MaxXmpBytes,
        };

        try
        {
            using var stream = new MemoryStream(xmlBytes, writable: false);
            using var reader = XmlReader.Create(stream, settings);
            var insideTitle = false;
            var titleDepth = 0;
            var insideLi = false;
            string? currentLiLang = null;
            var currentLiText = new StringBuilder();
            var directTitleText = new StringBuilder();
            var candidates = new List<(string? Lang, string Text)>();

            while (reader.Read())
            {
                switch (reader.NodeType)
                {
                    case XmlNodeType.Element:
                    {
                        var isTitle = reader.LocalName == "title" &&
                            (reader.NamespaceURI == DcNamespace || reader.Prefix == "dc");
                        if (!insideTitle && isTitle)
                        {
                            if (!reader.IsEmptyElement)
                            {
                                insideTitle = true;
                                titleDepth = reader.Depth;
                                directTitleText.Clear();
                            }
                            break;
                        }
                        if (insideTitle)
                        {
                            var isLi = reader.LocalName == "li" &&
                                (reader.NamespaceURI == RdfNamespace || reader.Prefix == "rdf" || string.IsNullOrEmpty(reader.Prefix));
                            if (isLi && !reader.IsEmptyElement)
                            {
                                insideLi = true;
                                currentLiLang = reader.GetAttribute("xml:lang") ?? reader.GetAttribute("lang");
                                currentLiText.Clear();
                            }
                        }
                        break;
                    }
                    case XmlNodeType.Text:
                    case XmlNodeType.CDATA:
                    case XmlNodeType.SignificantWhitespace:
                    case XmlNodeType.Whitespace:
                        if (!insideTitle) break;
                        if (insideLi) currentLiText.Append(reader.Value);
                        else directTitleText.Append(reader.Value);
                        break;
                    case XmlNodeType.EndElement:
                        if (!insideTitle) break;
                        if (insideLi && reader.LocalName == "li")
                        {
                            var trimmed = currentLiText.ToString().Trim();
                            if (trimmed.Length > 0)
                                candidates.Add((currentLiLang, trimmed));
                            insideLi = false;
                            currentLiLang = null;
                            currentLiText.Clear();
                        }
                        if (reader.Depth == titleDepth)
                        {
                            insideTitle = false;
                            var resolved = ResolveCandidates(candidates, directTitleText);
                            if (resolved != null) return resolved;
                        }
                        break;
                }
            }

            return ResolveCandidates(candidates, directTitleText);
        }
        catch (XmlException)
        {
            return null;
        }
        catch (ArgumentException)
        {
            return null;
        }
    }

    private static string? ResolveCandidates(List<(string? Lang, string Text)> candidates, StringBuilder directTitleText)
    {
        foreach (var candidate in candidates)
        {
            if (string.Equals(candidate.Lang, "x-default", StringComparison.OrdinalIgnoreCase))
                return candidate.Text;
        }
        if (candidates.Count > 0)
            return candidates[0].Text;
        var direct = directTitleText.ToString().Trim();
        return direct.Length > 0 ? direct : null;
    }
}

internal sealed record XmpInspectionResult(
    XmpImportReport Report,
    string DisplayName,
    string? DcTitle = null);

internal sealed record XmpPresetImportDraft(
    string SourcePath,
    XmpInspectionResult Inspection);

internal sealed record XmpEnhancedProfileConversion(
    byte[] CubeData,
    XmpImportReport Report,
    string DisplayName,
    string? DcTitle = null);

internal enum XmpImportErrorKind
{
    SecurityLimit,
    InvalidXml,
    Unsupported,
    IoError,
    ProcessingError,
    NothingMappable,
    NotEnhancedProfile,
}

internal sealed class XmpImportException : Exception
{
    internal XmpImportException(XmpImportErrorKind kind, string code = "", string rawMessage = "", Exception? inner = null)
        : base(MessageFor(kind, code, rawMessage), inner)
    {
        Kind = kind;
        Code = code;
        RawMessage = rawMessage;
    }

    internal XmpImportErrorKind Kind { get; }
    internal string Code { get; }
    internal string RawMessage { get; }

    private static string MessageFor(XmpImportErrorKind kind, string code, string message) => kind switch
    {
        XmpImportErrorKind.SecurityLimit => code switch
        {
            "xml_doctype_rejected" or "xmp_forbidden_dtd" =>
                Loc.Text("XMP 文件包含不受支持的 DTD 或实体声明，出于安全考虑已拒绝导入。"),
            "xmp_too_large" =>
                Loc.Text("XMP 文件超过 16 MiB 安全大小限制。"),
            "xml_depth_exceeded" or "xml_node_limit_exceeded" or "xml_attribute_limit_exceeded"
                or "xmp_depth_limit" or "xmp_node_limit" or "xmp_attribute_limit" =>
                Loc.Text("XMP 文件结构嵌套或节点数量超出安全限制。"),
            _ => string.IsNullOrWhiteSpace(message) ? Loc.Text("XMP 文件超出安全限制。") : message
        },
        XmpImportErrorKind.InvalidXml => string.IsNullOrWhiteSpace(message)
            ? Loc.Text("XMP 文件格式无效或已损坏。")
            : Loc.Format("XMP 文件格式无效：{0}", message),
        XmpImportErrorKind.Unsupported => code == "not_enhanced_profile"
            ? Loc.Text("此 XMP 文件不含嵌入 LUT 查找表（RGBTable / LookTable）。")
            : string.IsNullOrWhiteSpace(message) ? Loc.Text("暂不支持导入此 XMP 文件。") : message,
        XmpImportErrorKind.IoError => string.IsNullOrWhiteSpace(message)
            ? Loc.Text("无法读取 XMP 文件。")
            : message,
        XmpImportErrorKind.ProcessingError => string.IsNullOrWhiteSpace(message)
            ? Loc.Text("转换 XMP 文件时发生错误。")
            : message,
        XmpImportErrorKind.NothingMappable =>
            Loc.Text("此 XMP 文件没有可导入的调整参数。"),
        XmpImportErrorKind.NotEnhancedProfile =>
            Loc.Text("此 XMP 文件不含嵌入 LUT 查找表（RGBTable / LookTable）。"),
        _ => Loc.Text("转换 XMP 文件时发生错误。")
    };
}

internal static class XmpImporter
{
    internal const int MaxXmpBytes = 16 * 1024 * 1024;

    private static readonly HashSet<string> SecurityLimitCodes = new(StringComparer.Ordinal)
    {
        "xml_doctype_rejected", "xmp_too_large", "xml_depth_exceeded",
        "xml_node_limit_exceeded", "xml_attribute_limit_exceeded",
        "xmp_forbidden_dtd", "xmp_depth_limit", "xmp_node_limit", "xmp_attribute_limit"
    };

    internal static XmpInspectionResult InspectFile(string path)
    {
        if (string.IsNullOrWhiteSpace(path))
            throw new XmpImportException(XmpImportErrorKind.InvalidXml, "invalid_argument");

        Native.DcpBlob reportBlob = default;
        Native.DcpBlob errorBlob = default;
        try
        {
            var status = Native.sony2fuji_xmp_inspect_file(path, out _, ref reportBlob, ref errorBlob);
            if (status != Native.StatusOk)
                throw MapError(status, ref errorBlob);

            var reportJson = Native.ConsumeBlobUtf8(ref reportBlob);
            var report = ParseReportJson(reportJson);
            var dcTitle = ExtractDcTitleIfNeeded(report, path);
            var displayName = report.ResolvedDisplayName(dcTitle: dcTitle, sourcePath: path);
            return new XmpInspectionResult(report, displayName, dcTitle);
        }
        finally
        {
            ReleaseIfAllocated(ref reportBlob);
            ReleaseIfAllocated(ref errorBlob);
        }
    }

    internal static XmpInspectionResult InspectBytes(byte[] xmlBytes, string sourceName = "")
    {
        ArgumentNullException.ThrowIfNull(xmlBytes);

        Native.DcpBlob reportBlob = default;
        Native.DcpBlob errorBlob = default;
        GCHandle handle = default;
        try
        {
            if (xmlBytes.Length > 0)
                handle = GCHandle.Alloc(xmlBytes, GCHandleType.Pinned);
            var ptr = xmlBytes.Length == 0 ? IntPtr.Zero : handle.AddrOfPinnedObject();
            var status = Native.sony2fuji_xmp_inspect_bytes(
                ptr,
                checked((nuint)xmlBytes.LongLength),
                sourceName,
                out _,
                ref reportBlob,
                ref errorBlob);
            if (status != Native.StatusOk)
                throw MapError(status, ref errorBlob);

            var reportJson = Native.ConsumeBlobUtf8(ref reportBlob);
            var report = ParseReportJson(reportJson);
            var dcTitle = ExtractDcTitleIfNeeded(report, xmlBytes);
            var displayName = report.ResolvedDisplayName(dcTitle: dcTitle, sourceName: sourceName);
            return new XmpInspectionResult(report, displayName, dcTitle);
        }
        finally
        {
            if (handle.IsAllocated) handle.Free();
            ReleaseIfAllocated(ref reportBlob);
            ReleaseIfAllocated(ref errorBlob);
        }
    }

    internal static XmpEnhancedProfileConversion ConvertEnhancedProfileFile(string path)
    {
        if (string.IsNullOrWhiteSpace(path))
            throw new XmpImportException(XmpImportErrorKind.InvalidXml, "invalid_argument");

        Native.DcpBlob cubeBlob = default;
        Native.DcpBlob reportBlob = default;
        Native.DcpBlob errorBlob = default;
        try
        {
            var status = Native.sony2fuji_xmp_convert_enhanced_profile_file(
                path,
                ref cubeBlob,
                ref reportBlob,
                ref errorBlob);
            if (status != Native.StatusOk)
                throw MapError(status, ref errorBlob);

            var cubeData = Native.ConsumeBlobBytes(ref cubeBlob);
            var reportJson = Native.ConsumeBlobUtf8(ref reportBlob);
            var report = ParseReportJson(reportJson);
            if (report.Kind != XmpImportKind.EnhancedProfile || cubeData.Length == 0)
                throw new XmpImportException(XmpImportErrorKind.NotEnhancedProfile);

            var dcTitle = ExtractDcTitleIfNeeded(report, path);
            var displayName = report.ResolvedDisplayName(dcTitle: dcTitle, sourcePath: path);
            return new XmpEnhancedProfileConversion(cubeData, report, displayName, dcTitle);
        }
        finally
        {
            ReleaseIfAllocated(ref cubeBlob);
            ReleaseIfAllocated(ref reportBlob);
            ReleaseIfAllocated(ref errorBlob);
        }
    }

    internal static XmpEnhancedProfileConversion ConvertEnhancedProfileBytes(byte[] xmlBytes, string sourceName = "")
    {
        ArgumentNullException.ThrowIfNull(xmlBytes);

        Native.DcpBlob cubeBlob = default;
        Native.DcpBlob reportBlob = default;
        Native.DcpBlob errorBlob = default;
        GCHandle handle = default;
        try
        {
            if (xmlBytes.Length > 0)
                handle = GCHandle.Alloc(xmlBytes, GCHandleType.Pinned);
            var ptr = xmlBytes.Length == 0 ? IntPtr.Zero : handle.AddrOfPinnedObject();
            var status = Native.sony2fuji_xmp_convert_enhanced_profile_bytes(
                ptr,
                checked((nuint)xmlBytes.LongLength),
                sourceName,
                ref cubeBlob,
                ref reportBlob,
                ref errorBlob);
            if (status != Native.StatusOk)
                throw MapError(status, ref errorBlob);

            var cubeData = Native.ConsumeBlobBytes(ref cubeBlob);
            var reportJson = Native.ConsumeBlobUtf8(ref reportBlob);
            var report = ParseReportJson(reportJson);
            if (report.Kind != XmpImportKind.EnhancedProfile || cubeData.Length == 0)
                throw new XmpImportException(XmpImportErrorKind.NotEnhancedProfile);

            var dcTitle = ExtractDcTitleIfNeeded(report, xmlBytes);
            var displayName = report.ResolvedDisplayName(dcTitle: dcTitle, sourceName: sourceName);
            return new XmpEnhancedProfileConversion(cubeData, report, displayName, dcTitle);
        }
        finally
        {
            if (handle.IsAllocated) handle.Free();
            ReleaseIfAllocated(ref cubeBlob);
            ReleaseIfAllocated(ref reportBlob);
            ReleaseIfAllocated(ref errorBlob);
        }
    }

    internal static XmpImportReport ParseReportJson(string json)
    {
        if (string.IsNullOrWhiteSpace(json))
            throw new XmpImportException(XmpImportErrorKind.ProcessingError, "empty_report");

        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object)
                throw new XmpImportException(XmpImportErrorKind.ProcessingError, "invalid_report_json");

            var schema = OptionalString(root, "schema") ?? "rawlab.xmp_import.v1";
            var kind = OptionalString(root, "kind") switch
            {
                "enhanced_profile" => XmpImportKind.EnhancedProfile,
                "parametric_preset" => XmpImportKind.ParametricPreset,
                _ => XmpImportKind.Unknown
            };
            var kindCode = OptionalInt32(root, "kind_code") ?? 0;

            XmpLookTableMetadata? lookTable = null;
            if (root.TryGetProperty("look_table", out var ltEl) && ltEl.ValueKind == JsonValueKind.Object)
            {
                lookTable = new XmpLookTableMetadata(
                    OptionalInt32(ltEl, "hue_divisions") ?? 0,
                    OptionalInt32(ltEl, "sat_divisions") ?? 0,
                    OptionalInt32(ltEl, "val_divisions") ?? 0,
                    OptionalString(ltEl, "encoding") ?? "linear",
                    OptionalDouble(ltEl, "min_amount") ?? 0.0,
                    OptionalDouble(ltEl, "max_amount") ?? 1.0);
            }

            XmpRgbTableMetadata? rgbTable = null;
            if (root.TryGetProperty("rgb_table", out var rtEl) && rtEl.ValueKind == JsonValueKind.Object)
            {
                rgbTable = new XmpRgbTableMetadata(
                    OptionalInt32(rtEl, "dimensions") ?? 0,
                    OptionalInt32(rtEl, "divisions") ?? 0,
                    OptionalInt32(rtEl, "primaries") ?? 0,
                    OptionalInt32(rtEl, "gamma") ?? 0,
                    OptionalInt32(rtEl, "gamut") ?? 0,
                    OptionalDouble(rtEl, "min_amount") ?? 0.0,
                    OptionalDouble(rtEl, "max_amount") ?? 1.0);
            }

            AdjustmentPayload? presetPayload = null;
            if (root.TryGetProperty("preset_payload", out var payloadEl) && payloadEl.ValueKind == JsonValueKind.Object)
            {
                presetPayload = AdjustmentPayload.Parse(payloadEl.GetRawText());
            }

            var mappedFields = new List<string>();
            if (root.TryGetProperty("mapped_fields", out var mappedEl) && mappedEl.ValueKind == JsonValueKind.Array)
            {
                foreach (var item in mappedEl.EnumerateArray())
                {
                    if (item.ValueKind == JsonValueKind.String && item.GetString() is { } s)
                        mappedFields.Add(s);
                }
            }

            var skippedItems = new List<XmpSkippedItem>();
            if (root.TryGetProperty("skipped_items", out var skippedEl) && skippedEl.ValueKind == JsonValueKind.Array)
            {
                foreach (var item in skippedEl.EnumerateArray())
                {
                    if (item.ValueKind != JsonValueKind.Object) continue;
                    var key = OptionalString(item, "key") ?? "";
                    var reason = OptionalString(item, "reason") ?? "";
                    var detail = OptionalString(item, "detail") ?? "";
                    skippedItems.Add(new XmpSkippedItem(key, reason, detail));
                }
            }

            var warnings = new List<string>();
            if (root.TryGetProperty("warnings", out var warningsEl) && warningsEl.ValueKind == JsonValueKind.Array)
            {
                foreach (var item in warningsEl.EnumerateArray())
                {
                    if (item.ValueKind == JsonValueKind.String && item.GetString() is { } w)
                        warnings.Add(w);
                }
            }

            return new XmpImportReport(
                Schema: schema,
                Kind: kind,
                KindCode: kindCode,
                ProfileName: OptionalString(root, "profile_name"),
                Group: OptionalString(root, "group"),
                Uuid: OptionalString(root, "uuid"),
                Copyright: OptionalString(root, "copyright"),
                PresetType: OptionalString(root, "preset_type"),
                ProcessVersion: OptionalString(root, "process_version"),
                SupportsAmount: OptionalBool(root, "supports_amount") ?? false,
                SupportsMonochrome: OptionalBool(root, "supports_monochrome") ?? false,
                DefaultAmount: OptionalDouble(root, "default_amount") ?? 1.0,
                HasLookTable: OptionalBool(root, "has_look_table") ?? false,
                HasRgbTable: OptionalBool(root, "has_rgb_table") ?? false,
                LookTable: lookTable,
                RgbTable: rgbTable,
                CubeContractState: OptionalInt32(root, "cube_contract_state"),
                SourceBytes: OptionalUInt64(root, "source_bytes"),
                SourceSha256: OptionalString(root, "source_sha256"),
                PresetPayload: presetPayload,
                MappedFields: mappedFields.AsReadOnly(),
                SkippedItems: skippedItems.AsReadOnly(),
                Warnings: warnings.AsReadOnly(),
                SidecarWritten: OptionalBool(root, "sidecar_written") ?? false);
        }
        catch (XmpImportException)
        {
            throw;
        }
        catch (Exception error) when (error is JsonException or AdjustmentTransferException or InvalidDataException or FormatException)
        {
            throw new XmpImportException(XmpImportErrorKind.ProcessingError, "invalid_report_json", error.Message, error);
        }
    }

    private static string? ExtractDcTitleIfNeeded(XmpImportReport report, string path)
    {
        if (!string.IsNullOrWhiteSpace(report.ProfileName))
            return null;
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            using var ms = new MemoryStream();
            var buf = new byte[64 * 1024];
            var total = 0;
            while (true)
            {
                var read = stream.Read(buf, 0, buf.Length);
                if (read == 0) break;
                total += read;
                if (total > MaxXmpBytes) return null;
                ms.Write(buf, 0, read);
            }
            return XmpImportReport.ExtractDcTitle(ms.ToArray());
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return null;
        }
    }

    private static string? ExtractDcTitleIfNeeded(XmpImportReport report, byte[] xmlBytes) =>
        string.IsNullOrWhiteSpace(report.ProfileName) ? XmpImportReport.ExtractDcTitle(xmlBytes) : null;

    private static XmpImportException MapError(int status, ref Native.DcpBlob errorBlob)
    {
        var raw = Native.ConsumeBlobUtf8(ref errorBlob);
        var code = "";
        var message = "";
        if (!string.IsNullOrWhiteSpace(raw))
        {
            try
            {
                using var doc = JsonDocument.Parse(raw);
                if (doc.RootElement.ValueKind == JsonValueKind.Object)
                {
                    code = OptionalString(doc.RootElement, "code") ?? "";
                    message = OptionalString(doc.RootElement, "message") ?? "";
                }
            }
            catch (JsonException)
            {
                message = raw;
            }
        }

        if (SecurityLimitCodes.Contains(code))
            return new XmpImportException(XmpImportErrorKind.SecurityLimit, code, message);

        return status switch
        {
            Native.StatusIoError => new XmpImportException(XmpImportErrorKind.IoError, code, message),
            Native.StatusUnsupported => code == "not_enhanced_profile"
                ? new XmpImportException(XmpImportErrorKind.NotEnhancedProfile, code, message)
                : new XmpImportException(XmpImportErrorKind.Unsupported, code, message),
            Native.StatusProcessingError => new XmpImportException(XmpImportErrorKind.ProcessingError, code, message),
            _ => new XmpImportException(XmpImportErrorKind.InvalidXml, code, message)
        };
    }

    private static void ReleaseIfAllocated(ref Native.DcpBlob blob)
    {
        if (blob.Data != IntPtr.Zero)
        {
            Native.ReleaseBlob(ref blob);
            blob = default;
        }
    }

    private static string? OptionalString(JsonElement obj, string key) =>
        obj.TryGetProperty(key, out var el) && el.ValueKind == JsonValueKind.String ? el.GetString() : null;

    private static int? OptionalInt32(JsonElement obj, string key) =>
        obj.TryGetProperty(key, out var el) && el.ValueKind == JsonValueKind.Number && el.TryGetInt32(out var v) ? v : null;

    private static ulong? OptionalUInt64(JsonElement obj, string key) =>
        obj.TryGetProperty(key, out var el) && el.ValueKind == JsonValueKind.Number && el.TryGetUInt64(out var v) ? v : null;

    private static double? OptionalDouble(JsonElement obj, string key) =>
        obj.TryGetProperty(key, out var el) && el.ValueKind == JsonValueKind.Number && el.TryGetDouble(out var v) ? v : null;

    private static bool? OptionalBool(JsonElement obj, string key) =>
        obj.TryGetProperty(key, out var el) && el.ValueKind is JsonValueKind.True or JsonValueKind.False ? el.GetBoolean() : null;
}
