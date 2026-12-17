using System.IO;
using System.Runtime.ExceptionServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;
using System.Threading.Channels;

namespace RawLab.Windows;

public enum BatchStatus { Waiting, Running, Publishing, Succeeded, Failed }

public sealed record BatchFrozenSettings
{
    [JsonRequired] public int Version { get; init; } = 1;
    [JsonRequired] public int SettingsVersion { get; init; } = 1;
    [JsonRequired] public int Ordinal { get; init; }
    private AdjustmentSnapshot settings = new Adjustments().Capture();
    public required AdjustmentSnapshot Settings { get => settings.Copy(); init => settings = value.Copy(); }
    public string? Look { get; init; }
    public string? LookSha256 { get; init; }
    public string LookName { get; init; } = "中性";
    [JsonRequired] public ExportFormat OutputFormat { get; init; }
    [JsonPropertyName("tiff_compression")] public TiffCompression TiffCompression { get; init; } = TiffCompression.Deflate;
    [JsonPropertyName("color_space")] public ExportColorSpace ExportColorSpace { get; init; } = ExportColorSpace.Srgb;
    [JsonPropertyName("jpeg_quality")] public int JpegQuality { get; init; } = ExportJpegQuality.Default;
    public int? LongEdge { get; init; }
    public OutputSharpening OutputSharpening { get; init; } = OutputSharpening.Off;
    [JsonPropertyName("include_location")] public bool IncludeLocation { get; init; }
    [JsonPropertyName("include_serial_numbers")] public bool IncludeSerialNumbers { get; init; }
    [JsonIgnore] public OutputSharpening EffectiveOutputSharpening =>
        OutputFormat == ExportFormat.RenderedDng ? OutputSharpening.Off : OutputSharpening;
    [JsonIgnore] public TiffCompression EffectiveTiffCompression =>
        OutputFormat.SupportsTiffCompression() ? TiffCompression : TiffCompression.Deflate;
    [JsonIgnore] public ExportColorSpace EffectiveExportColorSpace =>
        OutputFormat.SupportsExportColorSpace() && Settings.HDR is not { Mode: HDRMode.Hdr }
            ? ExportColorSpace
            : ExportColorSpace.Srgb;
    [JsonIgnore] public int EffectiveJpegQuality =>
        OutputFormat.SupportsJpegQuality() ? ExportJpegQuality.Clamp(JpegQuality) : ExportJpegQuality.Default;
    [JsonIgnore] public bool EffectiveIncludeLocation =>
        OutputFormat != ExportFormat.RenderedDng && IncludeLocation;
    [JsonIgnore] public bool EffectiveIncludeSerialNumbers =>
        OutputFormat != ExportFormat.RenderedDng && IncludeSerialNumbers;

    public BatchFrozenSettings Copy() => this with { Settings = Settings.Copy() };
    public static string Checksum(string path) =>
        FileDigestCache.Shared.GetDigest(path).Sha256Hex.ToLowerInvariant();
    public void Validate()
    {
        if (Version != 1 || SettingsVersion != 1 || Ordinal < 0 || !Enum.IsDefined(OutputFormat) ||
            !Enum.IsDefined(OutputSharpening) ||
            !Enum.IsDefined(TiffCompression) ||
            !Enum.IsDefined(ExportColorSpace) ||
            !ExportJpegQuality.IsValid(JpegQuality) ||
            LongEdge is {} edge && !ExportSize.IsValid(edge) ||
            Look == null && LookSha256 != null || Look != null &&
            (LookSha256?.Length != 64 || LookSha256.Any(c => !"0123456789abcdef".Contains(c))))
            throw new InvalidDataException("Invalid frozen batch item.");
        _ = Settings.Restore();
    }
    public void VerifyLook()
    {
        if (Look != null && (!File.Exists(Look) || Checksum(Look) != LookSha256))
            throw new InvalidOperationException(Loc.Text("任务使用的外观文件不可用，请重新创建任务。"));
    }
}

public sealed record BatchItem(Guid Id, string Input, OriginalIdentity Identity)
{
    public bool Selected { get; init; }
    public BatchStatus Status { get; init; }
    public string? Output { get; init; }
    public OriginalIdentity? CompletedIdentity { get; init; }
    public string? Error { get; init; }
    public string? ValidationError { get; init; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public bool? HDRJpegIncompatible { get; init; }
    public BatchFrozenSettings? Frozen { get; init; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool AwaitingTargetSettings { get; init; }
    [System.Text.Json.Serialization.JsonIgnore] public bool CanSelect=>ValidationError==null;
    public static BatchItem Create(string input) => new(Guid.NewGuid(), Path.GetFullPath(input), OriginalIdentity.Read(input));
    public string StatusText => ValidationError!=null ? Loc.Text("验证失败") : Status switch {
        BatchStatus.Waiting => Loc.Text("等待导出"), BatchStatus.Running or BatchStatus.Publishing => Loc.Text("正在导出"),
        BatchStatus.Succeeded => Loc.Text("已导出"), _ => Loc.Text("导出失败")
    };
}

public sealed class BatchJob
{
    public const string UniformFrozen = "uniform_frozen", PerTargetFrozen = "per_target_frozen";
    [JsonPropertyName("settings_mode")] public string? SettingsMode { get; set; }
    [JsonIgnore] public string Mode => SettingsMode ?? UniformFrozen;
    public int Version { get; set; } = 1;
    public Guid Id { get; set; } = Guid.NewGuid();
    public string Source { get; set; } = "";
    public bool SourceIsProRAW { get; set; }
    public bool SourceSupportsCameraHDR { get; set; }
    [JsonIgnore] internal bool HasCameraHDRSource => SourceIsProRAW || SourceSupportsCameraHDR;
    public AdjustmentSnapshot Settings { get; set; } = new Adjustments().Capture();
    public int AIBackend { get; set; } = 2;
    public string AIDeviceID { get; set; } = "";
    public string? Look { get; set; }
    public string LookName { get; set; } = "中性";
    public string? OutputDirectory { get; set; }
    // Png remains for journals written before the explicit output format was added.
    public bool Png { get; set; }
    public ExportFormat? OutputFormat { get; set; }
    [System.Text.Json.Serialization.JsonIgnore]
    public ExportFormat Format
    {
        get => OutputFormat ?? (Png ? ExportFormat.Png : ExportFormat.Jpeg);
        set { OutputFormat = value; Png = value == ExportFormat.Png; Version = Math.Max(Version, 2); }
    }
    // Null is deliberately the original-size default, including for journals
    // written by older versions that do not have this property.
    public int? LongEdge { get; set; }
    public OutputSharpening OutputSharpening { get; set; } = OutputSharpening.Off;
    [JsonPropertyName("tiff_compression")] public TiffCompression TiffCompression { get; set; } = TiffCompression.Deflate;
    [JsonPropertyName("color_space")] public ExportColorSpace ExportColorSpace { get; set; } = ExportColorSpace.Srgb;
    [JsonPropertyName("jpeg_quality")] public int JpegQuality { get; set; } = ExportJpegQuality.Default;
    [JsonPropertyName("include_location")] public bool IncludeLocation { get; set; }
    [JsonPropertyName("include_serial_numbers")] public bool IncludeSerialNumbers { get; set; }
    [JsonIgnore] public OutputSharpening EffectiveOutputSharpening =>
        Format == ExportFormat.RenderedDng ? OutputSharpening.Off : OutputSharpening;
    [JsonIgnore] public TiffCompression EffectiveTiffCompression =>
        Format.SupportsTiffCompression() ? TiffCompression : TiffCompression.Deflate;
    [JsonIgnore] public ExportColorSpace EffectiveExportColorSpace =>
        Format.SupportsExportColorSpace() && Settings.HDR is not { Mode: HDRMode.Hdr }
            ? ExportColorSpace
            : ExportColorSpace.Srgb;
    [JsonIgnore] public int EffectiveJpegQuality =>
        Format.SupportsJpegQuality() ? ExportJpegQuality.Clamp(JpegQuality) : ExportJpegQuality.Default;
    [JsonIgnore] public bool EffectiveIncludeLocation =>
        Format != ExportFormat.RenderedDng && IncludeLocation;
    [JsonIgnore] public bool EffectiveIncludeSerialNumbers =>
        Format != ExportFormat.RenderedDng && IncludeSerialNumbers;
    public bool Started { get; set; }
    public bool Interrupted { get; set; }
    public bool Cancelled { get; set; }
    public string? Error { get; set; }
    public List<BatchItem> Items { get; set; } = [];
    public int SelectedCount => Items.Count(x => x.Selected && x.CanSelect);
    public int SucceededCount => Items.Count(x => x.Selected && x.CanSelect && x.Status == BatchStatus.Succeeded);
    public int FailedCount => Items.Count(x => x.Selected && x.CanSelect && x.Status == BatchStatus.Failed);
    public int RemainingCount => SelectedCount - SucceededCount - FailedCount;
    [System.Text.Json.Serialization.JsonIgnore]
    public string Suffix => Format.Suffix();
    public static BatchJob Create(string source, AdjustmentSnapshot settings, string? look, string name) => new() {
        Source = source, Settings = settings.Copy(), Look = look, LookName = name
    };
    public BatchJob Copy() => new() {
        Version=Version, SettingsMode=SettingsMode, Id=Id, Source=Source, SourceIsProRAW=SourceIsProRAW,
        SourceSupportsCameraHDR=SourceSupportsCameraHDR, Settings=Settings.Copy(), AIBackend=AIBackend, AIDeviceID=AIDeviceID, Look=Look, LookName=LookName,
        OutputDirectory=OutputDirectory, Png=Png, OutputFormat=OutputFormat, LongEdge=LongEdge, OutputSharpening=OutputSharpening,
        TiffCompression=TiffCompression, ExportColorSpace=ExportColorSpace, JpegQuality=JpegQuality, IncludeLocation=IncludeLocation,
        IncludeSerialNumbers=IncludeSerialNumbers, Started=Started, Interrupted=Interrupted, Cancelled=Cancelled,
        Error=Error, Items=Items.Select(x => x with { Frozen = x.Frozen?.Copy() }).ToList()
    };
    public BatchFrozenSettings SnapshotFor(BatchItem item, Func<string, X3fMode>? resolveX3fMode = null) => Mode == PerTargetFrozen
        ? item.Frozen ?? throw new InvalidDataException("Missing frozen batch item.")
        : new() { Ordinal = 0, Settings = PhotoInput.PrepareBatchSettings(Source, item.Input, Settings.Restore(), resolveX3fMode).Capture(),
            Look = Look, LookName = LookName, OutputFormat = Format, TiffCompression = EffectiveTiffCompression,
            ExportColorSpace = EffectiveExportColorSpace, JpegQuality = EffectiveJpegQuality, LongEdge = LongEdge, OutputSharpening = EffectiveOutputSharpening,
            IncludeLocation = EffectiveIncludeLocation, IncludeSerialNumbers = EffectiveIncludeSerialNumbers };
    public string TemporaryPath(BatchItem item) => Path.Combine(OutputDirectory!, $".rawlab-{Id}-{item.Id}.{(item.Frozen?.OutputFormat ?? Format).Suffix()}");

    public void Validate()
    {
        if (Version is < 1 or > 3 || Mode is not (UniformFrozen or PerTargetFrozen))
            throw new InvalidDataException(Loc.Text("无法读取此版本的批量任务。"));
        if (AIBackend is not (0 or 2 or 3)) throw new InvalidDataException("Invalid Windows AI backend in batch journal.");
        if (AIDeviceID is not {Length:<=256}) throw new InvalidDataException("Invalid Windows AI device in batch journal.");
        _ = Settings.Restore();
        if (Settings.HDR is { Mode: HDRMode.Hdr } && Format == ExportFormat.Tiff)
            throw new InvalidDataException(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"));
        if (Settings.HDR is { Mode: HDRMode.Hdr } && PhotoInput.IsRaw(Source) && !HasCameraHDRSource)
            throw new InvalidDataException(Loc.Text("不支持此相机 RAW 的 HDR 显影。"));
        if (Settings.HDR is { Mode: HDRMode.Hdr } &&
            Settings.ProRAWDecodeVersion != (SourceIsProRAW ? HDRNative.ProRAWDecodeVersion : (int?)null))
            throw new InvalidDataException(Loc.Text("不支持此处理版本，原有记录未被覆盖。"));
        if (AIBackend == 0 && (Settings.ActiveAIDenoise || Items.Any(item => item.Frozen?.Settings.ActiveAIDenoise == true)))
            throw new InvalidDataException(Loc.Text("AI 降噪不支持 CPU，请重新创建使用 GPU 的批量任务。"));
        if (!Enum.IsDefined(OutputSharpening))
            throw new InvalidDataException("Invalid output sharpening in batch journal.");
        if (!Enum.IsDefined(TiffCompression))
            throw new InvalidDataException("Invalid TIFF compression in batch journal.");
        if (!Enum.IsDefined(ExportColorSpace))
            throw new InvalidDataException("Invalid export color space in batch journal.");
        if (!ExportJpegQuality.IsValid(JpegQuality))
            throw new InvalidDataException("Invalid JPEG quality in batch journal.");
        if (Mode != PerTargetFrozen)
        {
            if (Version == 3 || Items.Any(x => x.Frozen != null || x.AwaitingTargetSettings)) throw new InvalidDataException("Frozen items require per-target mode.");
            return;
        }
        if (Version != 3 || Items.Count == 0 || Items.Select(x => x.Id).Distinct().Count() != Items.Count ||
            Items.Select(x => x.Identity.FileID ?? Path.GetFullPath(x.Input).ToUpperInvariant()).Distinct().Count() != Items.Count)
            throw new InvalidDataException("Invalid per-target batch.");
        for (var i = 0; i < Items.Count; i++)
        {
            var item = Items[i];
            var frozen = item.Frozen;
            if (item.AwaitingTargetSettings)
            {
                if (!Started || !HasCameraHDRSource || Settings.HDR is not { Mode: HDRMode.Hdr } ||
                    !item.Selected || !item.CanSelect || item.Status != BatchStatus.Failed || frozen != null)
                    throw new InvalidDataException("Invalid deferred batch item.");
                continue;
            }
            if (frozen == null || frozen.Ordinal != i) throw new InvalidDataException("Missing frozen batch item or order.");
            frozen.Validate();
        }
    }
}

public sealed class BatchJournal
{
    public static string DefaultDirectory => AppPaths.Default.BatchDirectory;
    public string DirectoryPath { get; }
    private string PathName => Path.Combine(DirectoryPath, "job.json");
    public string? LastQuarantinedPath { get; private set; }
    // 上次写出后的 stat 快照；仅当卷带 USN 变更记录时才能证明磁盘上仍是本进程写出的那份。
    private WindowsStatSnapshot? writtenStat;
    private readonly object journalLock = new();
    private readonly Dictionary<Guid, string> nativeGenerations = new();
    // Save() 实际执行整读盘校验的次数（测试锚点：跳过逻辑必须真的跳过）。
    public int DiskReloads { get; private set; }
    public BatchJournal(string directory) => DirectoryPath = directory;
    public void Save(BatchJob job)
    {
        lock (journalLock) SaveLocked(job);
    }

    private void SaveLocked(BatchJob job)
    {
        // 仅当磁盘文件带 USN 独立变化标记且与上次写出的 stat 快照逐字段一致（长度、三时戳、FileID、Usn）才跳过整读回；
        // NTFS 内核时钟以 ~15.6ms tick 印刻时戳，同 tick 等长原地覆写只能靠 USN 识破；
        // Usn==0（卷未启用 USN Journal）或 stat 不可靠时一律回读，防外部未来版本文件被静默覆盖。
        var trusted = writtenStat is { Usn: > 0 };
        if (!trusted || !WindowsFileIdentity.TryReadStat(PathName, out var current) || current != writtenStat!.Value)
        { DiskReloads++; _ = ReadJobLocked(); }
        Validate(job);
        AtomicJson.Write(PathName, job);
        if (Native.IsNativeLibraryAvailable())
        {
            SaveNativeJob(job);
        }
        WindowsFileIdentity.TryReadStat(PathName, out var written);
        writtenStat = written;
    }

    internal void RecordRow(BatchJob job, int rowIndex)
    {
        lock (journalLock)
        {
            Validate(job);
            if (!Native.IsNativeLibraryAvailable())
            {
                SaveLocked(job);
                return;
            }
            if (Native.sony2fuji_batch_journal_open(DirectoryPath, out var journal) != 0 || journal == IntPtr.Zero)
                throw new IOException("Cannot open native batch journal.");
            try
            {
                nativeGenerations.TryGetValue(job.Id, out var gen);
                var jobJson = BuildNativeJobJson(job, gen);
                var st = Native.sony2fuji_batch_journal_record_row_json(journal, jobJson, checked((nuint)rowIndex));
                if (st != 0)
                {
                    var err = Marshal.PtrToStringUTF8(Native.sony2fuji_batch_journal_last_error(journal)) ?? "Failed to record batch row.";
                    throw new IOException(err);
                }
                if (string.IsNullOrEmpty(gen))
                {
                    Native.DcpBlob outBlob = default;
                    var loadSt = Native.sony2fuji_batch_journal_load_json(journal, job.Id.ToString("D"), ref outBlob, out var found);
                    var loadedJson = Native.ConsumeBlobUtf8(ref outBlob);
                    if (loadSt == 0 && found != 0 && !string.IsNullOrWhiteSpace(loadedJson))
                    {
                        CaptureNativeGeneration(job.Id, loadedJson);
                    }
                }
            }
            finally { Native.sony2fuji_batch_journal_close(journal); }
        }
    }

    private void SaveNativeJob(BatchJob job)
    {
        if (Native.sony2fuji_batch_journal_open(DirectoryPath, out var journal) != 0 || journal == IntPtr.Zero)
            throw new IOException("Cannot open native batch journal.");
        try
        {
            nativeGenerations.TryGetValue(job.Id, out var currentGen);
            var jobJson = BuildNativeJobJson(job, currentGen);
            Native.DcpBlob genBlob = default;
            var st = Native.sony2fuji_batch_journal_save_json(journal, jobJson, ref genBlob);
            var newGen = Native.ConsumeBlobUtf8(ref genBlob);
            if (st != 0)
            {
                var err = Marshal.PtrToStringUTF8(Native.sony2fuji_batch_journal_last_error(journal)) ?? "Failed to save batch job.";
                throw new IOException(err);
            }
            if (!string.IsNullOrEmpty(newGen))
            {
                nativeGenerations[job.Id] = newGen;
            }
            DiscardSupersededNativeJobs(journal, job.Id);
        }
        finally { Native.sony2fuji_batch_journal_close(journal); }
    }

    // BatchJournal on Windows tracks a single active job slot (`job.json`).
    // Discard older GUID-named native snapshots after saving the new active job
    // without calling `pending_json` (which would inspect and quarantine `job.json`).
    private void DiscardSupersededNativeJobs(IntPtr journal, Guid activeJobId)
    {
        if (!Directory.Exists(DirectoryPath)) return;
        foreach (var file in Directory.EnumerateFiles(DirectoryPath, "*.json"))
        {
            var stem = Path.GetFileNameWithoutExtension(file);
            if (!Guid.TryParseExact(stem, "D", out var otherId) || otherId == activeJobId)
                continue;
            _ = Native.sony2fuji_batch_journal_discard(journal, stem);
            nativeGenerations.Remove(otherId);
        }
    }

    private void CaptureNativeGeneration(Guid jobId, string nativeJson)
    {
        try
        {
            using var doc = JsonDocument.Parse(nativeJson);
            if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                doc.RootElement.TryGetProperty("generation", out var genEl) &&
                genEl.ValueKind == JsonValueKind.String &&
                genEl.GetString() is { Length: > 0 } gen)
            {
                nativeGenerations[jobId] = gen;
            }
        }
        catch (JsonException)
        {
        }
    }

    internal static uint ComputeCrc32(byte[] data) =>
        Native.IsNativeLibraryAvailable()
            ? Native.sony2fuji_batch_journal_crc32(data, (nuint)data.Length)
            : 0u;

    private static string NativeFormatWire(ExportFormat format) => format switch
    {
        ExportFormat.Png => "png",
        ExportFormat.Tiff => "tiff",
        ExportFormat.RenderedDng => "rendered_dng",
        _ => "jpeg"
    };

    private static string NativeSharpeningWire(OutputSharpening sharpening) => sharpening switch
    {
        OutputSharpening.Low => "low",
        OutputSharpening.Standard => "standard",
        OutputSharpening.High => "high",
        _ => "off"
    };

    private static string NativeRowStatusWire(BatchStatus status) => status switch
    {
        BatchStatus.Running => "processing",
        BatchStatus.Publishing => "publishing",
        BatchStatus.Succeeded => "succeeded",
        BatchStatus.Failed => "failed",
        _ => "pending"
    };

    private static JsonObject ToNativeSafeSettings(AdjustmentSnapshot snapshot)
    {
        var node = JsonSerializer.SerializeToNode(snapshot)?.AsObject() ?? new JsonObject();
        if (node.TryGetPropertyValue("SettingsVersion", out var sv) && sv != null && sv.GetValue<int>() > 1)
            node["SettingsVersion"] = 1;
        node["ai_denoise_enabled"] = snapshot.ActiveAIDenoise;
        return node;
    }

    private static string BuildNativeJobJson(BatchJob job, string? generation = null)
    {
        var itemsExtra = job.Items.ToDictionary(
            x => x.Id.ToString("D"),
            x => new
            {
                selected = x.Selected,
                identity = x.Identity,
                completed_identity = x.CompletedIdentity,
                validation_error = x.ValidationError,
                hdr_jpeg_incompatible = x.HDRJpegIncompatible,
                win_settings = x.Frozen?.Settings
            });

        var nativeJob = new Dictionary<string, object?>
        {
            ["version"] = job.Version,
            ["settings_mode"] = job.Mode,
            ["id"] = job.Id.ToString("D"),
            ["generation"] = generation ?? "",
            ["source"] = new
            {
                path = job.Source,
                is_proraw = job.SourceIsProRAW,
                supports_camera_hdr = job.SourceSupportsCameraHDR,
                settings = ToNativeSafeSettings(job.Settings),
                win_settings = job.Settings,
                look = job.Look,
                look_name = job.LookName,
                output_directory = job.OutputDirectory,
                png = job.Png,
                started = job.Started,
                interrupted = job.Interrupted,
                cancelled = job.Cancelled,
                items_extra = itemsExtra
            },
            ["output_format"] = NativeFormatWire(job.Format),
            ["long_edge"] = job.LongEdge,
            ["output_sharpening"] = NativeSharpeningWire(job.EffectiveOutputSharpening),
            ["tiff_compression"] = job.Format == ExportFormat.Tiff || job.EffectiveTiffCompression != TiffCompression.Deflate
                ? job.EffectiveTiffCompression.WireValue() : null,
            ["color_space"] = job.EffectiveExportColorSpace != ExportColorSpace.Srgb
                ? job.EffectiveExportColorSpace.WireValue() : null,
            ["jpeg_quality"] = job.Format.SupportsJpegQuality() || job.EffectiveJpegQuality != ExportJpegQuality.Default
                ? job.EffectiveJpegQuality : null,
            ["include_location"] = job.EffectiveIncludeLocation,
            ["include_serial_numbers"] = job.EffectiveIncludeSerialNumbers,
            ["ai_backend"] = job.AIBackend,
            ["ai_device_id"] = job.AIDeviceID,
            ["global_error"] = job.Error,
            ["rows"] = job.Items.Select(item =>
            {
                var row = new Dictionary<string, object?>
                {
                    ["id"] = item.Id.ToString("D"),
                    ["input_path"] = item.Input,
                    ["display_name"] = Path.GetFileName(item.Input),
                    ["source_kind"] = PhotoInput.IsRaw(item.Input) ? "raw" : "raster",
                    ["status"] = NativeRowStatusWire(item.Status),
                    ["error"] = item.Error,
                    ["output_name"] = item.Output != null ? Path.GetFileName(item.Output) : "",
                    ["output_uri"] = item.Output,
                    ["output_ready"] = item.Status == BatchStatus.Succeeded && item.Output != null,
                    ["awaiting_target_settings"] = item.AwaitingTargetSettings
                };
                if (item.Frozen is { } f)
                {
                    var frozenDict = new Dictionary<string, object?>
                    {
                        ["version"] = f.Version,
                        ["settings_version"] = f.SettingsVersion,
                        ["ordinal"] = f.Ordinal,
                        ["settings"] = ToNativeSafeSettings(f.Settings),
                        ["look_name"] = f.LookName,
                        ["output_format"] = NativeFormatWire(f.OutputFormat),
                        ["output_sharpening"] = NativeSharpeningWire(f.EffectiveOutputSharpening)
                    };
                    if (!string.IsNullOrEmpty(f.Look)) frozenDict["look"] = f.Look;
                    if (!string.IsNullOrEmpty(f.LookSha256)) frozenDict["look_sha256"] = f.LookSha256;
                    if (f.LongEdge.HasValue) frozenDict["long_edge"] = f.LongEdge.Value;
                    if (f.OutputFormat == ExportFormat.Tiff || f.EffectiveTiffCompression != TiffCompression.Deflate)
                        frozenDict["tiff_compression"] = f.EffectiveTiffCompression.WireValue();
                    if (f.EffectiveExportColorSpace != ExportColorSpace.Srgb)
                        frozenDict["color_space"] = f.EffectiveExportColorSpace.WireValue();
                    if (f.OutputFormat.SupportsJpegQuality() || f.EffectiveJpegQuality != ExportJpegQuality.Default)
                        frozenDict["jpeg_quality"] = f.EffectiveJpegQuality;
                    if (f.EffectiveIncludeLocation)
                        frozenDict["include_location"] = true;
                    if (f.EffectiveIncludeSerialNumbers)
                        frozenDict["include_serial_numbers"] = true;
                    row["frozen"] = frozenDict;
                }
                return row;
            }).ToArray()
        };
        return JsonSerializer.Serialize(nativeJob);
    }

    public void FreezeLook(BatchJob job)
    {
        if (job.Look == null) return;
        Directory.CreateDirectory(DirectoryPath);
        var copy = Path.Combine(DirectoryPath, job.Id + Path.GetExtension(job.Look));
        File.Copy(job.Look, copy);
        job.Look = copy;
    }

    private static void Validate(BatchJob job)
    {
        job.Validate();
        if (Native.IsNativeLibraryAvailable())
        {
            Native.DcpBlob normBlob = default, errBlob = default;
            var st = Native.sony2fuji_batch_journal_validate_job_json(BuildNativeJobJson(job), ref normBlob, ref errBlob);
            _ = Native.ConsumeBlobUtf8(ref normBlob);
            if (st != 0)
            {
                var (reason, msg) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                throw NativeDomainHelpers.MapBatchJournalException(reason, msg);
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
        }
    }

    public string QuarantineCorruptJob()
    {
        string? nativeQuarantined = null;
        void RecordNativeQuarantine(IntPtr journal, string id)
        {
            Native.DcpBlob qBlob = default;
            var status = Native.sony2fuji_batch_journal_quarantine(journal, id, ref qBlob);
            var qJson = Native.ConsumeBlobUtf8(ref qBlob);
            if (status != 0 || string.IsNullOrWhiteSpace(qJson)) return;
            using var qDoc = JsonDocument.Parse(qJson);
            if (qDoc.RootElement.ValueKind != JsonValueKind.Array) return;
            foreach (var movedEl in qDoc.RootElement.EnumerateArray())
            {
                if (movedEl.ValueKind != JsonValueKind.String || movedEl.GetString() is not { Length: > 0 } name)
                    continue;
                var movedPath = Path.Combine(DirectoryPath, name);
                if (name.StartsWith("job.json.corrupt-", StringComparison.OrdinalIgnoreCase) || nativeQuarantined == null)
                    nativeQuarantined = movedPath;
            }
        }
        if (Native.IsNativeLibraryAvailable() && Directory.Exists(DirectoryPath))
        {
            if (Native.sony2fuji_batch_journal_open(DirectoryPath, out var journal) == 0 && journal != IntPtr.Zero)
            {
                try
                {
                    // Quarantine legacy/sidecar job.json explicitly BEFORE pending_json, because native
                    // BatchJournal::pending() silently quarantines corrupt "job.json" without returning "job".
                    if (File.Exists(PathName))
                    {
                        RecordNativeQuarantine(journal, "job");
                    }
                    Native.DcpBlob pendBlob = default;
                    var pendStatus = Native.sony2fuji_batch_journal_pending_json(journal, ref pendBlob);
                    var pendJson = Native.ConsumeBlobUtf8(ref pendBlob);
                    if (pendStatus == 0 && !string.IsNullOrWhiteSpace(pendJson))
                    {
                        using var doc = JsonDocument.Parse(pendJson);
                        if (doc.RootElement.ValueKind == JsonValueKind.Array)
                        {
                            foreach (var idEl in doc.RootElement.EnumerateArray())
                            {
                                if (idEl.ValueKind == JsonValueKind.String && idEl.GetString() is { } jid)
                                {
                                    RecordNativeQuarantine(journal, jid);
                                }
                            }
                        }
                    }
                }
                finally { Native.sony2fuji_batch_journal_close(journal); }
            }
        }
        if (!File.Exists(PathName))
        {
            nativeGenerations.Clear();
            if (nativeQuarantined != null)
            {
                LastQuarantinedPath = nativeQuarantined;
                return nativeQuarantined;
            }
            return PathName;
        }
        var now = DateTime.UtcNow.ToString("yyyyMMdd-HHmmss");
        var baseName = $"job.json.corrupt-{now}";
        var candidate = Path.Combine(DirectoryPath, baseName);
        var suffix = 1;
        while (File.Exists(candidate))
        {
            candidate = Path.Combine(DirectoryPath, $"{baseName}-{suffix++}");
        }
        File.Move(PathName, candidate);
        nativeGenerations.Clear();
        LastQuarantinedPath = candidate;
        return candidate;
    }

    private static bool IsFutureInteger(JsonElement owner, string name, int limit) =>
        owner.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number &&
        value.TryGetInt32(out var number) && number > limit;

    private static bool TryGetObject(JsonElement owner, string name, out JsonElement value)
    {
        var camel = char.ToLowerInvariant(name[0]) + name[1..];
        return (owner.TryGetProperty(name, out value) || owner.TryGetProperty(camel, out value)) &&
            value.ValueKind == JsonValueKind.Object;
    }

    // 「已处理版本」等字段高于本端当前值 = 可识别但更新；不得按损坏隔离后被 Save 覆盖。
    private static bool HasFutureSettings(JsonElement settings)
    {
        if (settings.ValueKind != JsonValueKind.Object) return false;
        if (IsFutureInteger(settings, "SettingsVersion", AdjustmentSnapshot.CurrentSettingsVersion) ||
            IsFutureInteger(settings, "settingsVersion", AdjustmentSnapshot.CurrentSettingsVersion) ||
            IsFutureInteger(settings, "settings_version", AdjustmentSnapshot.CurrentSettingsVersion)) return true;
        if (TryGetObject(settings, "Processing", out var processing) &&
            IsFutureInteger(processing, "version", ProcessingIdentity.Current.Version)) return true;
        if (IsFutureInteger(settings, "MasterRecipeSettingsVersion", 5)) return true;
        if (IsFutureInteger(settings, "ProRAWDecodeVersion", HDRNative.ProRAWDecodeVersion)) return true;
        if (TryGetObject(settings, "HDR", out var hdr))
        {
            if (IsFutureInteger(hdr, "hdr_processing_version", 10) || IsFutureInteger(hdr, "record_version", 11)) return true;
            if (TryGetObject(hdr, "camera_development", out var camera) && IsFutureInteger(camera, "version", 1)) return true;
        }
        return false;
    }

    private static bool HasFutureFrozen(JsonElement frozen)
    {
        if (IsFutureInteger(frozen, "Version", 1) || IsFutureInteger(frozen, "version", 1) ||
            IsFutureInteger(frozen, "SettingsVersion", 1) || IsFutureInteger(frozen, "settingsVersion", 1) ||
            IsFutureInteger(frozen, "settings_version", 1))
            return true;
        return TryGetObject(frozen, "Settings", out var frozenSettings) && HasFutureSettings(frozenSettings);
    }

    internal static bool IsUnsupportedFutureJournal(string path)
    {
        try
        {
            var bytes = File.ReadAllBytes(path);
            var trimmed = Encoding.UTF8.GetString(bytes).TrimStart();
            if (!trimmed.StartsWith('{') && Native.IsNativeLibraryAvailable())
            {
                if (Native.sony2fuji_batch_journal_is_future_bytes(bytes, (nuint)bytes.Length, 3) != 0)
                    return true;
            }
            using var doc = JsonDocument.Parse(trimmed);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return false;
            if (IsFutureInteger(root, "Version", 3) || IsFutureInteger(root, "version", 3)) return true;
            if (TryGetObject(root, "Settings", out var settings) && HasFutureSettings(settings)) return true;
            if (TryGetObject(root, "Source", out var source))
            {
                if (TryGetObject(source, "Settings", out var sourceSettings) && HasFutureSettings(sourceSettings)) return true;
                if (TryGetObject(source, "win_settings", out var winSettings) && HasFutureSettings(winSettings)) return true;
                if (TryGetObject(source, "items_extra", out var itemsExtra))
                {
                    foreach (var extra in itemsExtra.EnumerateObject())
                    {
                        if (extra.Value.ValueKind == JsonValueKind.Object &&
                            TryGetObject(extra.Value, "win_settings", out var itemWinSettings) &&
                            HasFutureSettings(itemWinSettings))
                            return true;
                    }
                }
            }
            if ((root.TryGetProperty("Items", out var items) || root.TryGetProperty("items", out items)) &&
                items.ValueKind == JsonValueKind.Array)
            {
                foreach (var item in items.EnumerateArray())
                {
                    if (item.ValueKind == JsonValueKind.Object &&
                        TryGetObject(item, "Frozen", out var frozen) &&
                        HasFutureFrozen(frozen))
                        return true;
                }
            }
            if (root.TryGetProperty("rows", out var rows) && rows.ValueKind == JsonValueKind.Array)
            {
                foreach (var row in rows.EnumerateArray())
                {
                    if (row.ValueKind == JsonValueKind.Object &&
                        TryGetObject(row, "Frozen", out var frozen) &&
                        HasFutureFrozen(frozen))
                        return true;
                }
            }
            return false;
        }
        catch
        {
            return false;
        }
    }

    // 与 EditPersistence.IsCorruptEntryException 同一边界：只有内容解析/校验错误才算损坏；
    // 读不了（I/O、权限、共享冲突）必须原样抛出，避免把合法任务误隔离。
    private static bool IsCorruptBatchEntryException(Exception error) => error is
        JsonException or InvalidDataException or ArgumentException or InvalidOperationException or
        IndexOutOfRangeException or KeyNotFoundException or NullReferenceException or FormatException or
        OverflowException or NotSupportedException;

    private BatchJob? ReadJob()
    {
        lock (journalLock) return ReadJobLocked();
    }

    private BatchJob? ReadJobLocked()
    {
        // 任何一次读盘（含异常/隔离分支）都使上次写出指纹失效，后续 Save 不得沿用旧快照跳过。
        writtenStat = null;
        LastQuarantinedPath = null;
        if (!File.Exists(PathName))
        {
            return ReadNativePendingJobFallback();
        }
        try
        {
            var job = AtomicJson.Read<BatchJob>(PathName);
            Validate(job);
            if (Native.IsNativeLibraryAvailable())
            {
                // Merge authoritative row status updates from the native SQLite/journal store when present.
                if (Native.sony2fuji_batch_journal_open(DirectoryPath, out var journal) == 0 && journal != IntPtr.Zero)
                {
                    try
                    {
                        Native.DcpBlob outBlob = default;
                        var st = Native.sony2fuji_batch_journal_load_json(journal, job.Id.ToString("D"), ref outBlob, out var found);
                        var nativeJson = Native.ConsumeBlobUtf8(ref outBlob);
                        if (st == 0 && found != 0 && !string.IsNullOrWhiteSpace(nativeJson))
                        {
                            CaptureNativeGeneration(job.Id, nativeJson);
                            MergeNativeRowUpdates(job, nativeJson);
                        }
                    }
                    finally { Native.sony2fuji_batch_journal_close(journal); }
                }
            }
            return job;
        }
        catch (Exception error) when (IsCorruptBatchEntryException(error))
        {
            if (IsUnsupportedFutureJournal(PathName)) throw;
            var quarantined = QuarantineCorruptJob();
            System.Diagnostics.Trace.TraceWarning(
                "RawLab batch journal quarantined corrupt entry {0} ({1}: {2})", quarantined, error.GetType().Name, error.Message);
            return null;
        }
    }

    internal static bool MergeNativeRowUpdates(BatchJob job, string nativeJson)
    {
        if (string.IsNullOrWhiteSpace(nativeJson)) return false;
        try
        {
            using var doc = JsonDocument.Parse(nativeJson);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return false;
            if (!root.TryGetProperty("rows", out var rowsEl) || rowsEl.ValueKind != JsonValueKind.Array)
                return false;

            var itemIndexById = new Dictionary<Guid, int>(job.Items.Count);
            for (var i = 0; i < job.Items.Count; i++)
                itemIndexById[job.Items[i].Id] = i;

            JsonElement extras = default;
            if (root.TryGetProperty("source", out var sourceEl) && sourceEl.ValueKind == JsonValueKind.Object)
            {
                if (sourceEl.TryGetProperty("started", out var startedEl) && startedEl.ValueKind == JsonValueKind.True)
                    job.Started = true;
                if (sourceEl.TryGetProperty("cancelled", out var cancelledEl) && cancelledEl.ValueKind == JsonValueKind.True)
                    job.Cancelled = true;
                if (sourceEl.TryGetProperty("interrupted", out var interruptedEl) && interruptedEl.ValueKind == JsonValueKind.True)
                    job.Interrupted = true;
                _ = sourceEl.TryGetProperty("items_extra", out extras);
            }

            if (root.TryGetProperty("global_error", out var ge) && ge.ValueKind == JsonValueKind.String && string.IsNullOrEmpty(job.Error))
                job.Error = ge.GetString();

            var updated = false;
            foreach (var rEl in rowsEl.EnumerateArray())
            {
                if (rEl.ValueKind != JsonValueKind.Object) continue;
                if (!rEl.TryGetProperty("id", out var idEl) || idEl.ValueKind != JsonValueKind.String) continue;
                if (!Guid.TryParse(idEl.GetString(), out var rowId) || !itemIndexById.TryGetValue(rowId, out var idx))
                    continue;

                var existing = job.Items[idx];
                var nativeStatus = rEl.TryGetProperty("status", out var rst) && rst.ValueKind == JsonValueKind.String
                    ? ParseNativeRowStatus(rst.GetString())
                    : existing.Status;
                var nativeOutput = rEl.TryGetProperty("output_uri", out var ou) && ou.ValueKind == JsonValueKind.String
                    ? ou.GetString()
                    : null;
                var nativeError = rEl.TryGetProperty("error", out var errEl) && errEl.ValueKind == JsonValueKind.String
                    ? errEl.GetString()
                    : null;
                var awaitingTarget = rEl.TryGetProperty("awaiting_target_settings", out var aw) && aw.ValueKind == JsonValueKind.True;

                OriginalIdentity? completedIdentity = null;
                var idKey = rowId.ToString("D");
                if (extras.ValueKind == JsonValueKind.Object &&
                    extras.TryGetProperty(idKey, out var extraObj) &&
                    extraObj.ValueKind == JsonValueKind.Object &&
                    extraObj.TryGetProperty("completed_identity", out var ciObj) &&
                    ciObj.ValueKind == JsonValueKind.Object)
                {
                    completedIdentity = ciObj.Deserialize<OriginalIdentity>();
                }

                var nativeRank = RowStatusRank(nativeStatus);
                var existingRank = RowStatusRank(existing.Status);
                if (nativeRank > existingRank)
                {
                    job.Items[idx] = existing with
                    {
                        Status = nativeStatus,
                        Output = nativeOutput ?? existing.Output,
                        Error = nativeStatus == BatchStatus.Succeeded ? null : (nativeError ?? existing.Error),
                        CompletedIdentity = completedIdentity ?? existing.CompletedIdentity,
                        AwaitingTargetSettings = awaitingTarget || existing.AwaitingTargetSettings
                    };
                    updated = true;
                }
                else if (nativeRank == existingRank &&
                    ((nativeOutput != null && existing.Output == null) ||
                     (nativeError != null && existing.Error == null && nativeStatus != BatchStatus.Succeeded) ||
                     (completedIdentity != null && existing.CompletedIdentity == null)))
                {
                    job.Items[idx] = existing with
                    {
                        Output = existing.Output ?? nativeOutput,
                        Error = existing.Status == BatchStatus.Succeeded ? null : (existing.Error ?? nativeError),
                        CompletedIdentity = existing.CompletedIdentity ?? completedIdentity
                    };
                    updated = true;
                }
            }
            return updated;
        }
        catch (JsonException)
        {
            return false;
        }
    }

    private static BatchStatus ParseNativeRowStatus(string? value) => value switch
    {
        "processing" => BatchStatus.Running,
        "publishing" or "needs_confirmation" => BatchStatus.Publishing,
        "succeeded" => BatchStatus.Succeeded,
        "failed" => BatchStatus.Failed,
        _ => BatchStatus.Waiting
    };

    private static int RowStatusRank(BatchStatus status) => status switch
    {
        BatchStatus.Waiting => 0,
        BatchStatus.Running => 1,
        BatchStatus.Publishing => 2,
        BatchStatus.Failed => 3,
        BatchStatus.Succeeded => 3,
        _ => 0
    };

    private BatchJob? ReadNativePendingJobFallback()
    {
        if (!Native.IsNativeLibraryAvailable() || !Directory.Exists(DirectoryPath))
            return null;
        if (!Directory.EnumerateFiles(DirectoryPath, "*.json").Any())
            return null;
        if (Native.sony2fuji_batch_journal_open(DirectoryPath, out var journal) != 0 || journal == IntPtr.Zero)
            return null;
        try
        {
            Native.DcpBlob pendBlob = default;
            if (Native.sony2fuji_batch_journal_pending_json(journal, ref pendBlob) != 0)
            {
                _ = Native.ConsumeBlobUtf8(ref pendBlob);
                return null;
            }
            var pendJson = Native.ConsumeBlobUtf8(ref pendBlob);
            if (string.IsNullOrWhiteSpace(pendJson)) return null;
            using var idsDoc = JsonDocument.Parse(pendJson);
            var firstId = idsDoc.RootElement.EnumerateArray().FirstOrDefault(e => e.ValueKind == JsonValueKind.String).GetString();
            if (string.IsNullOrEmpty(firstId)) return null;
            Native.DcpBlob jobBlob = default;
            var st = Native.sony2fuji_batch_journal_load_json(journal, firstId, ref jobBlob, out var found);
            var jobJson = Native.ConsumeBlobUtf8(ref jobBlob);
            if (st != 0 || found == 0 || string.IsNullOrWhiteSpace(jobJson)) return null;
            var parsed = ParseNativeJobJson(jobJson);
            CaptureNativeGeneration(parsed.Id, jobJson);
            return parsed;
        }
        catch (Exception)
        {
            return null;
        }
        finally { Native.sony2fuji_batch_journal_close(journal); }
    }

    private static BatchJob ParseNativeJobJson(string jobJson)
    {
        using var doc = JsonDocument.Parse(jobJson);
        var root = doc.RootElement;
        var sourceEl = root.GetProperty("source");
        var job = new BatchJob
        {
            Version = root.GetProperty("version").GetInt32(),
            SettingsMode = root.GetProperty("settings_mode").GetString(),
            Id = Guid.Parse(root.GetProperty("id").GetString()!),
            Source = sourceEl.TryGetProperty("path", out var sp) ? sp.GetString() ?? "" : "",
            SourceIsProRAW = sourceEl.TryGetProperty("is_proraw", out var ip) && ip.ValueKind == JsonValueKind.True,
            SourceSupportsCameraHDR = sourceEl.TryGetProperty("supports_camera_hdr", out var sh) && sh.ValueKind == JsonValueKind.True,
            Settings = sourceEl.TryGetProperty("win_settings", out var wst) ? wst.Deserialize<AdjustmentSnapshot>()!
                : sourceEl.TryGetProperty("settings", out var st) ? st.Deserialize<AdjustmentSnapshot>()!
                : new Adjustments().Capture(),
            AIBackend = root.TryGetProperty("ai_backend", out var ab) ? ab.GetInt32() : 2,
            AIDeviceID = root.TryGetProperty("ai_device_id", out var ad) ? ad.GetString() ?? "" : "",
            Look = sourceEl.TryGetProperty("look", out var lk) ? lk.GetString() : null,
            LookName = sourceEl.TryGetProperty("look_name", out var ln) ? ln.GetString() ?? "中性" : "中性",
            OutputDirectory = sourceEl.TryGetProperty("output_directory", out var od) ? od.GetString() : null,
            Png = sourceEl.TryGetProperty("png", out var pg) && pg.ValueKind == JsonValueKind.True,
            OutputFormat = root.TryGetProperty("output_format", out var of) ? of.GetString() switch
            {
                "png" => ExportFormat.Png,
                "tiff" or "tif" => ExportFormat.Tiff,
                "rendered_dng" => ExportFormat.RenderedDng,
                _ => ExportFormat.Jpeg
            } : null,
            LongEdge = root.TryGetProperty("long_edge", out var le) && le.ValueKind == JsonValueKind.Number ? le.GetInt32() : null,
            OutputSharpening = root.TryGetProperty("output_sharpening", out var os) ? os.GetString() switch
            {
                "low" => OutputSharpening.Low,
                "standard" => OutputSharpening.Standard,
                "high" => OutputSharpening.High,
                _ => OutputSharpening.Off
            } : OutputSharpening.Off,
            TiffCompression = root.TryGetProperty("tiff_compression", out var tc) && tc.ValueKind == JsonValueKind.String
                ? TiffCompressionExtensions.FromWireValue(tc.GetString())
                : TiffCompression.Deflate,
            ExportColorSpace = root.TryGetProperty("color_space", out var cs) && cs.ValueKind == JsonValueKind.String
                ? ExportColorSpaceExtensions.FromWireValue(cs.GetString())
                : ExportColorSpace.Srgb,
            JpegQuality = root.TryGetProperty("jpeg_quality", out var jq) && jq.ValueKind == JsonValueKind.Number
                ? jq.GetInt32()
                : ExportJpegQuality.Default,
            IncludeLocation = root.TryGetProperty("include_location", out var il) && il.ValueKind == JsonValueKind.True,
            IncludeSerialNumbers = root.TryGetProperty("include_serial_numbers", out var isn) && isn.ValueKind == JsonValueKind.True,
            Started = sourceEl.TryGetProperty("started", out var st2) && st2.ValueKind == JsonValueKind.True,
            Interrupted = sourceEl.TryGetProperty("interrupted", out var ir) && ir.ValueKind == JsonValueKind.True,
            Cancelled = sourceEl.TryGetProperty("cancelled", out var cn) && cn.ValueKind == JsonValueKind.True,
            Error = root.TryGetProperty("global_error", out var ge) ? ge.GetString() : null
        };
        if (root.TryGetProperty("rows", out var rowsEl) && rowsEl.ValueKind == JsonValueKind.Array)
        {
            var extras = sourceEl.TryGetProperty("items_extra", out var exEl) ? exEl : default;
            foreach (var rEl in rowsEl.EnumerateArray())
            {
                var idStr = rEl.GetProperty("id").GetString()!;
                var input = rEl.GetProperty("input_path").GetString() ?? "";
                var extra = extras.ValueKind == JsonValueKind.Object && extras.TryGetProperty(idStr, out var ex) ? ex : default;
                var identity = extra.ValueKind == JsonValueKind.Object && extra.TryGetProperty("identity", out var idObj)
                    ? idObj.Deserialize<OriginalIdentity>()!
                    : OriginalIdentity.Read(input);
                BatchFrozenSettings? frozen = null;
                if (rEl.TryGetProperty("frozen", out var fEl) && fEl.ValueKind == JsonValueKind.Object)
                {
                    frozen = new BatchFrozenSettings
                    {
                        Version = fEl.GetProperty("version").GetInt32(),
                        SettingsVersion = fEl.GetProperty("settings_version").GetInt32(),
                        Ordinal = fEl.GetProperty("ordinal").GetInt32(),
                        Settings = extra.ValueKind == JsonValueKind.Object && extra.TryGetProperty("win_settings", out var fws) && fws.ValueKind == JsonValueKind.Object
                            ? fws.Deserialize<AdjustmentSnapshot>()!
                            : fEl.GetProperty("settings").Deserialize<AdjustmentSnapshot>()!,
                        Look = fEl.TryGetProperty("look", out var fl) ? fl.GetString() : null,
                        LookSha256 = fEl.TryGetProperty("look_sha256", out var fls) ? fls.GetString() : null,
                        LookName = fEl.TryGetProperty("look_name", out var fln) ? fln.GetString() ?? "中性" : "中性",
                        OutputFormat = fEl.TryGetProperty("output_format", out var fof) ? fof.GetString() switch
                        {
                            "png" => ExportFormat.Png,
                            "tiff" or "tif" => ExportFormat.Tiff,
                            "rendered_dng" => ExportFormat.RenderedDng,
                            _ => ExportFormat.Jpeg
                        } : ExportFormat.Jpeg,
                        LongEdge = fEl.TryGetProperty("long_edge", out var fle) && fle.ValueKind == JsonValueKind.Number ? fle.GetInt32() : null,
                        OutputSharpening = fEl.TryGetProperty("output_sharpening", out var fos) ? fos.GetString() switch
                        {
                            "low" => OutputSharpening.Low,
                            "standard" => OutputSharpening.Standard,
                            "high" => OutputSharpening.High,
                            _ => OutputSharpening.Off
                        } : OutputSharpening.Off,
                        TiffCompression = fEl.TryGetProperty("tiff_compression", out var ftc) && ftc.ValueKind == JsonValueKind.String
                            ? TiffCompressionExtensions.FromWireValue(ftc.GetString())
                            : TiffCompression.Deflate,
                        ExportColorSpace = fEl.TryGetProperty("color_space", out var fcs) && fcs.ValueKind == JsonValueKind.String
                            ? ExportColorSpaceExtensions.FromWireValue(fcs.GetString())
                            : ExportColorSpace.Srgb,
                        JpegQuality = fEl.TryGetProperty("jpeg_quality", out var fjq) && fjq.ValueKind == JsonValueKind.Number
                            ? fjq.GetInt32()
                            : ExportJpegQuality.Default,
                        IncludeLocation = fEl.TryGetProperty("include_location", out var fil) && fil.ValueKind == JsonValueKind.True,
                        IncludeSerialNumbers = fEl.TryGetProperty("include_serial_numbers", out var fisn) && fisn.ValueKind == JsonValueKind.True
                    };
                }
                job.Items.Add(new BatchItem(Guid.Parse(idStr), input, identity)
                {
                    Selected = extra.ValueKind != JsonValueKind.Object || !extra.TryGetProperty("selected", out var sel) || sel.ValueKind == JsonValueKind.True,
                    Status = rEl.TryGetProperty("status", out var rst) ? ParseNativeRowStatus(rst.GetString()) : BatchStatus.Waiting,
                    Output = rEl.TryGetProperty("output_uri", out var ou) ? ou.GetString() : null,
                    CompletedIdentity = extra.ValueKind == JsonValueKind.Object && extra.TryGetProperty("completed_identity", out var ci) && ci.ValueKind == JsonValueKind.Object
                        ? ci.Deserialize<OriginalIdentity>()
                        : null,
                    Error = rEl.TryGetProperty("error", out var rer) ? rer.GetString() : null,
                    ValidationError = extra.ValueKind == JsonValueKind.Object && extra.TryGetProperty("validation_error", out var ve) ? ve.GetString() : null,
                    HDRJpegIncompatible = extra.ValueKind == JsonValueKind.Object && extra.TryGetProperty("hdr_jpeg_incompatible", out var hji) && hji.ValueKind is JsonValueKind.True or JsonValueKind.False
                        ? hji.GetBoolean()
                        : null,
                    Frozen = frozen,
                    AwaitingTargetSettings = rEl.TryGetProperty("awaiting_target_settings", out var aw) && aw.ValueKind == JsonValueKind.True
                });
            }
        }
        job.Validate();
        return job;
    }

    public BatchJob? Load()
    {
        lock (journalLock)
        {
            var job = ReadJobLocked();
            if (job == null) return null;
            if (job.LongEdge is { } edge && !ExportSize.IsValid(edge)) job.LongEdge = null;
            for (var i = 0; i < job.Items.Count; i++)
            {
                var item = job.Items[i];
                if (item.Status is not (BatchStatus.Running or BatchStatus.Publishing)) continue;
                var published = item.Status == BatchStatus.Publishing && item.Output != null && File.Exists(item.Output) &&
                    item.CompletedIdentity?.SameContent(OriginalIdentity.Read(item.Output)) == true;
                job.Items[i] = item with { Status = published ? BatchStatus.Succeeded : BatchStatus.Waiting, Error = null };
                job.Interrupted = true;
                CleanupTemporary(job, item);
            }
            if (job.Started && job.RemainingCount > 0) job.Interrupted = true;
            return job;
        }
    }

    public void Discard(BatchJob job)
    {
        lock (journalLock)
        {
            if (Native.IsNativeLibraryAvailable() && Directory.Exists(DirectoryPath))
            {
                if (Native.sony2fuji_batch_journal_open(DirectoryPath, out var journal) == 0 && journal != IntPtr.Zero)
                {
                    try { _ = Native.sony2fuji_batch_journal_discard(journal, job.Id.ToString("D")); }
                    finally { Native.sony2fuji_batch_journal_close(journal); }
                }
            }
            if (File.Exists(PathName)) File.Delete(PathName);
            nativeGenerations.Remove(job.Id);
            writtenStat = null;
            ReleaseResources(job);
        }
    }

    public void ReleaseResources(BatchJob job)
    {
        foreach (var item in job.Items) CleanupTemporary(job, item);
        if (job.Look != null && Path.GetDirectoryName(job.Look) == DirectoryPath && Path.GetFileNameWithoutExtension(job.Look) == job.Id.ToString())
            File.Delete(job.Look);
        foreach (var item in job.Items)
            if (item.Frozen?.Look is {} look && Path.GetDirectoryName(look) == DirectoryPath &&
                Path.GetFileNameWithoutExtension(look) == item.Id.ToString()) File.Delete(look);
    }

    private static void CleanupTemporary(BatchJob job, BatchItem item)
    {
        if (job.OutputDirectory == null) return;
        try { File.Delete(job.TemporaryPath(item)); } catch (IOException) { } catch (UnauthorizedAccessException) { }
    }
}

public sealed class OutputWriteException(string message, Exception? inner = null) : IOException(message, inner);

public static class BatchRunner
{
    public delegate void Render(string input, Adjustments settings, string? look, string destination);
    public delegate void SizedRender(string input, Adjustments settings, string? look, string destination, int? longEdge);
    public delegate void SharpenedRender(string input, Adjustments settings, string? look, string destination, int? longEdge, OutputSharpening outputSharpening);
    public delegate void ExportOptionsRender(string input, Adjustments settings, string? look, string destination, int? longEdge, OutputSharpening outputSharpening, ExportFormat format, TiffCompression tiffCompression, ExportColorSpace exportColorSpace);
    public delegate void ExportPrivacyOptionsRender(string input, Adjustments settings, string? look, string destination, int? longEdge, OutputSharpening outputSharpening, ExportFormat format, TiffCompression tiffCompression, ExportColorSpace exportColorSpace, bool includeLocation, bool includeSerialNumbers);
    public delegate void ExportFullOptionsRender(string input, Adjustments settings, string? look, string destination, int? longEdge, OutputSharpening outputSharpening, ExportFormat format, TiffCompression tiffCompression, ExportColorSpace exportColorSpace, bool includeLocation, bool includeSerialNumbers, int jpegQuality);
    internal delegate void Stage1Prepare(string input, BatchFrozenSettings snapshot, CancellationToken cancellation);

    private const int PipelineChannelCapacity = 2;
    private static readonly object OutputReservationLock = new();

    private sealed record DecodedItemWork(
        int Index,
        BatchItem Item,
        BatchFrozenSettings? Snapshot,
        Exception? Error);

    private sealed record RenderedItemWork(
        int Index,
        BatchItem Item,
        BatchFrozenSettings Snapshot,
        string TemporaryPath);

    public static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                           Action<BatchJob, string?> changed, Render render,
                           Func<string, X3fMode>? resolveX3fMode = null) =>
        Run(job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, _, _) => render(input, settings, look, destination), resolveX3fMode);

    public static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                           Action<BatchJob, string?> changed, SizedRender render,
                           Func<string, X3fMode>? resolveX3fMode = null) =>
        Run(job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, _) => render(input, settings, look, destination, longEdge), resolveX3fMode);

    public static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                           Action<BatchJob, string?> changed, SharpenedRender render,
                           Func<string, X3fMode>? resolveX3fMode = null)
    {
        RunCore(job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, sharpening, _, _, _, _, _, _) => render(input, settings, look, destination, longEdge, sharpening),
            resolveX3fMode, prepareStage1: null);
    }

    public static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                           Action<BatchJob, string?> changed, ExportOptionsRender render,
                           Func<string, X3fMode>? resolveX3fMode = null)
    {
        RunCore(job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace, _, _, _) =>
                render(input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace),
            resolveX3fMode, prepareStage1: null);
    }

    public static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                           Action<BatchJob, string?> changed, ExportPrivacyOptionsRender render,
                           Func<string, X3fMode>? resolveX3fMode = null)
    {
        RunCore(job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, _) =>
                render(input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers),
            resolveX3fMode, prepareStage1: null);
    }

    public static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                           Action<BatchJob, string?> changed, ExportFullOptionsRender render,
                           Func<string, X3fMode>? resolveX3fMode = null)
    {
        RunCore(job, journal, failuresOnly, cancellation, changed, render, resolveX3fMode, prepareStage1: null);
    }

    internal static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                             Action<BatchJob, string?> changed, SharpenedRender render,
                             Func<string, X3fMode>? resolveX3fMode, Stage1Prepare? prepareStage1,
                             int? decodeConcurrencyOverride = null, int? encodeConcurrencyOverride = null)
    {
        RunCore(
            job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, sharpening, _, _, _, _, _, _) => render(input, settings, look, destination, longEdge, sharpening),
            resolveX3fMode, prepareStage1, decodeConcurrencyOverride, encodeConcurrencyOverride);
    }

    internal static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                             Action<BatchJob, string?> changed, ExportOptionsRender render,
                             Func<string, X3fMode>? resolveX3fMode, Stage1Prepare? prepareStage1,
                             int? decodeConcurrencyOverride = null, int? encodeConcurrencyOverride = null)
    {
        RunCore(
            job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace, _, _, _) =>
                render(input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace),
            resolveX3fMode, prepareStage1, decodeConcurrencyOverride, encodeConcurrencyOverride);
    }

    internal static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                             Action<BatchJob, string?> changed, ExportPrivacyOptionsRender render,
                             Func<string, X3fMode>? resolveX3fMode, Stage1Prepare? prepareStage1,
                             int? decodeConcurrencyOverride = null, int? encodeConcurrencyOverride = null)
    {
        RunCore(
            job, journal, failuresOnly, cancellation, changed,
            (input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, _) =>
                render(input, settings, look, destination, longEdge, sharpening, format, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers),
            resolveX3fMode,
            prepareStage1, decodeConcurrencyOverride, encodeConcurrencyOverride);
    }

    internal static void Run(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                             Action<BatchJob, string?> changed, ExportFullOptionsRender render,
                             Func<string, X3fMode>? resolveX3fMode, Stage1Prepare? prepareStage1,
                             int? decodeConcurrencyOverride = null, int? encodeConcurrencyOverride = null)
    {
        RunCore(
            job, journal, failuresOnly, cancellation, changed, render, resolveX3fMode,
            prepareStage1, decodeConcurrencyOverride, encodeConcurrencyOverride);
    }

    internal static int RecommendedStageConcurrency(Native.ExecutorStageKind stage, int fallback)
    {
        if (Native.IsNativeLibraryAvailable())
        {
            try
            {
                var value = Native.sony2fuji_executor_recommended_concurrency((uint)stage);
                if (value > 0) return checked((int)Math.Clamp(value, 1u, 16u));
            }
            catch (DllNotFoundException) { }
            catch (EntryPointNotFoundException) { }
            catch (BadImageFormatException) { }
        }
        return Math.Max(1, fallback);
    }

    private static void RunCore(BatchJob job, BatchJournal journal, bool failuresOnly, CancellationToken cancellation,
                                Action<BatchJob, string?> changed, ExportFullOptionsRender render,
                                Func<string, X3fMode>? resolveX3fMode, Stage1Prepare? prepareStage1,
                                int? decodeConcurrencyOverride = null, int? encodeConcurrencyOverride = null)
    {
        job.Validate();
        if (job.SelectedCount == 0) throw new InvalidOperationException(Loc.Text("请至少选择一张照片。"));
        if (job.OutputDirectory == null) throw new OutputWriteException(Loc.Text("选择输出文件夹"));
        if (job.Mode == BatchJob.UniformFrozen && job.Look != null && !File.Exists(job.Look))
            throw new InvalidOperationException(Loc.Text("任务使用的外观文件不可用，请重新创建任务。"));
        VerifyDestination(job.OutputDirectory);

        job.Started = true;
        job.Interrupted = false;
        job.Cancelled = false;
        job.Error = null;
        journal.Save(job);

        var eligible = new List<(int Index, BatchItem Item)>();
        for (var i = 0; i < job.Items.Count; i++)
        {
            var item = job.Items[i];
            if (!item.Selected || !item.CanSelect || item.AwaitingTargetSettings || item.Status == BatchStatus.Succeeded ||
                (failuresOnly && item.Status != BatchStatus.Failed)) continue;
            eligible.Add((i, item));
        }

        if (eligible.Count == 0)
        {
            if (cancellation.IsCancellationRequested) job.Cancelled = true;
            journal.Save(job);
            changed(job.Copy(), null);
            return;
        }

        int decodeConcurrency = Math.Max(1, decodeConcurrencyOverride ??
            RecommendedStageConcurrency(Native.ExecutorStageKind.Decode, Math.Clamp(Environment.ProcessorCount, 1, 4)));
        int encodeConcurrency = Math.Max(1, encodeConcurrencyOverride ??
            RecommendedStageConcurrency(Native.ExecutorStageKind.Encode, Math.Clamp(Environment.ProcessorCount, 1, 2)));

        var jobStateLock = new object();
        var callbackLock = new object();
        var reservedOutputs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        using var pipelineAbortCts = new CancellationTokenSource();
        using var decodeSemaphore = new SemaphoreSlim(decodeConcurrency, decodeConcurrency);
        ExceptionDispatchInfo? fatalError = null;

        void RecordFatal(Exception error)
        {
            Interlocked.CompareExchange(ref fatalError, ExceptionDispatchInfo.Capture(error), null);
            pipelineAbortCts.Cancel();
        }

        void NotifyChanged(BatchJob snapshot, string? errorMessage)
        {
            lock (callbackLock) changed(snapshot, errorMessage);
        }

        var stage1ToStage2 = Channel.CreateBounded<Task<DecodedItemWork>>(new BoundedChannelOptions(PipelineChannelCapacity)
        {
            SingleWriter = true,
            SingleReader = true,
            FullMode = BoundedChannelFullMode.Wait
        });
        var stage2ToStage3 = Channel.CreateBounded<RenderedItemWork>(new BoundedChannelOptions(PipelineChannelCapacity)
        {
            SingleWriter = true,
            SingleReader = encodeConcurrency == 1,
            FullMode = BoundedChannelFullMode.Wait
        });

        try
        {
            var stage1Task = Task.Run(async () =>
            {
                try
                {
                    foreach (var entry in eligible)
                    {
                        if (cancellation.IsCancellationRequested || pipelineAbortCts.IsCancellationRequested)
                            break;

                        var decodeTask = Task.Run(async () =>
                        {
                            await decodeSemaphore.WaitAsync(pipelineAbortCts.Token).ConfigureAwait(false);
                            try
                            {
                                if (cancellation.IsCancellationRequested || pipelineAbortCts.IsCancellationRequested)
                                    return new DecodedItemWork(entry.Index, entry.Item, null, new OperationCanceledException(cancellation));

                                if (!entry.Item.Identity.SameFile(OriginalIdentity.Read(entry.Item.Input)))
                                    throw new InvalidOperationException(Loc.Text("原始文件已被替换，请重新选择照片。"));
                                var snapshot = job.SnapshotFor(entry.Item, resolveX3fMode);
                                if (job.Mode == BatchJob.PerTargetFrozen) snapshot.VerifyLook();
                                prepareStage1?.Invoke(entry.Item.Input, snapshot, cancellation);
                                return new DecodedItemWork(entry.Index, entry.Item, snapshot, null);
                            }
                            catch (Exception ex)
                            {
                                return new DecodedItemWork(entry.Index, entry.Item, null, ex);
                            }
                            finally
                            {
                                decodeSemaphore.Release();
                            }
                        });

                        await stage1ToStage2.Writer.WriteAsync(decodeTask, pipelineAbortCts.Token).ConfigureAwait(false);
                    }
                }
                catch (OperationCanceledException) when (pipelineAbortCts.IsCancellationRequested || cancellation.IsCancellationRequested)
                {
                }
                finally
                {
                    stage1ToStage2.Writer.TryComplete();
                }
            });

            var stage3Tasks = Enumerable.Range(0, encodeConcurrency).Select(_ => Task.Run(async () =>
            {
                await foreach (var work in stage2ToStage3.Reader.ReadAllAsync().ConfigureAwait(false))
                {
                    var item = work.Item;
                    var temporary = work.TemporaryPath;
                    string? destination = null;
                    bool publishedFile = false;
                    try
                    {
                        if (Volatile.Read(ref fatalError) != null)
                            continue;

                        var name = Path.GetFileNameWithoutExtension(item.Input) + "-" + SafeName(work.Snapshot.LookName);
                        var suffix = work.Snapshot.OutputFormat.Suffix();
                        destination = ReserveUniqueOutput(job.OutputDirectory!, name, suffix, reservedOutputs);
                        item = item with
                        {
                            Status = BatchStatus.Publishing,
                            Output = destination,
                            CompletedIdentity = OriginalIdentity.Read(temporary)
                        };

                        lock (jobStateLock)
                        {
                            job.Items[work.Index] = item;
                            if (Native.IsNativeLibraryAvailable()) journal.RecordRow(job, work.Index);
                            journal.Save(job);
                        }

                        try
                        {
                            File.Move(temporary, destination, overwrite: false);
                            publishedFile = true;
                        }
                        catch (IOException error)
                        {
                            throw new OutputWriteException(Loc.Text("无法写入成片，请检查输出位置和剩余空间。"), error);
                        }

                        BatchJob succeededSnapshot;
                        lock (jobStateLock)
                        {
                            job.Items[work.Index] = item with { Status = BatchStatus.Succeeded, Error = null };
                            if (Native.IsNativeLibraryAvailable()) journal.RecordRow(job, work.Index);
                            journal.Save(job);
                            succeededSnapshot = job.Copy();
                        }
                        NotifyChanged(succeededSnapshot, null);
                    }
                    catch (Exception error)
                    {
                        BatchJob failedSnapshot;
                        lock (jobStateLock)
                        {
                            job.Items[work.Index] = item with { Status = BatchStatus.Failed, Error = error.Message };
                            try
                            {
                                if (Native.IsNativeLibraryAvailable()) journal.RecordRow(job, work.Index);
                                journal.Save(job);
                            }
                            catch (IOException) { }
                            catch (UnauthorizedAccessException) { }
                            failedSnapshot = job.Copy();
                        }
                        NotifyChanged(failedSnapshot, null);

                        if (IsStorageFailure(error))
                        {
                            RecordFatal(error);
                        }
                        else
                        {
                            try { VerifyDestination(job.OutputDirectory!); }
                            catch (Exception destError) { RecordFatal(destError); }
                        }
                    }
                    finally
                    {
                        if (destination != null) ReleaseReservedOutput(destination, reservedOutputs);
                        if (!publishedFile)
                        {
                            try { File.Delete(temporary); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                        }
                    }
                }
            })).ToArray();

            var stage2Task = Task.Run(async () =>
            {
                try
                {
                    await foreach (var decodeTask in stage1ToStage2.Reader.ReadAllAsync().ConfigureAwait(false))
                    {
                        if (cancellation.IsCancellationRequested)
                        {
                            lock (jobStateLock) job.Cancelled = true;
                            pipelineAbortCts.Cancel();
                            break;
                        }
                        if (Volatile.Read(ref fatalError) != null || pipelineAbortCts.IsCancellationRequested)
                            break;

                        var decoded = await decodeTask.ConfigureAwait(false);
                        if (cancellation.IsCancellationRequested)
                        {
                            lock (jobStateLock) job.Cancelled = true;
                            pipelineAbortCts.Cancel();
                            break;
                        }
                        if (Volatile.Read(ref fatalError) != null || pipelineAbortCts.IsCancellationRequested)
                            break;

                        // 每张照片不再建删探针文件；目录存在性检查足以在渲染前拦截被移除/弹出的输出盘。
                        if (!Directory.Exists(job.OutputDirectory))
                            throw new OutputWriteException(Loc.Text("无法写入输出目录，请检查访问权限和剩余空间。"));

                        var item = decoded.Item;
                        BatchJob runningSnapshot;
                        lock (jobStateLock)
                        {
                            job.Items[decoded.Index] = item with { Status = BatchStatus.Running, Error = null };
                            journal.Save(job);
                            runningSnapshot = job.Copy();
                        }
                        NotifyChanged(runningSnapshot, null);

                        var temporary = job.TemporaryPath(item);
                        try
                        {
                            if (decoded.Error != null) ExceptionDispatchInfo.Capture(decoded.Error).Throw();
                            var snapshot = decoded.Snapshot!;
                            render(item.Input, snapshot.Settings.Restore(), snapshot.Look, temporary, snapshot.LongEdge,
                                snapshot.EffectiveOutputSharpening, snapshot.OutputFormat, snapshot.EffectiveTiffCompression, snapshot.EffectiveExportColorSpace,
                                snapshot.EffectiveIncludeLocation, snapshot.EffectiveIncludeSerialNumbers, snapshot.EffectiveJpegQuality);
                            await stage2ToStage3.Writer.WriteAsync(
                                new RenderedItemWork(decoded.Index, item, snapshot, temporary)).ConfigureAwait(false);
                        }
                        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
                        {
                            try { File.Delete(temporary); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                            lock (jobStateLock)
                            {
                                job.Items[decoded.Index] = item with { Status = BatchStatus.Waiting, Error = null };
                                job.Cancelled = true;
                                journal.Save(job);
                            }
                            pipelineAbortCts.Cancel();
                            break;
                        }
                        catch (Exception error)
                        {
                            try { File.Delete(temporary); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                            BatchJob failedSnapshot;
                            lock (jobStateLock)
                            {
                                job.Items[decoded.Index] = item with { Status = BatchStatus.Failed, Error = error.Message };
                                journal.Save(job);
                                failedSnapshot = job.Copy();
                            }
                            NotifyChanged(failedSnapshot, null);
                            if (IsStorageFailure(error))
                            {
                                RecordFatal(error);
                                break;
                            }
                            VerifyDestination(job.OutputDirectory!);
                        }

                        if (cancellation.IsCancellationRequested)
                        {
                            lock (jobStateLock) job.Cancelled = true;
                            pipelineAbortCts.Cancel();
                            break;
                        }
                    }
                }
                catch (Exception error)
                {
                    RecordFatal(error);
                }
                finally
                {
                    stage2ToStage3.Writer.TryComplete();
                }
            });

            Task.WhenAll(stage1Task, stage2Task, Task.WhenAll(stage3Tasks)).GetAwaiter().GetResult();
            fatalError?.Throw();
        }
        catch (Exception error)
        {
            BatchJob interruptedSnapshot;
            lock (jobStateLock)
            {
                job.Interrupted = true;
                job.Error = error.Message;
                try { journal.Save(job); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                interruptedSnapshot = job.Copy();
            }
            NotifyChanged(interruptedSnapshot, error.Message);
            throw;
        }

        BatchJob finalSnapshot;
        lock (jobStateLock)
        {
            if (cancellation.IsCancellationRequested) job.Cancelled = true;
            journal.Save(job);
            finalSnapshot = job.Copy();
        }
        NotifyChanged(finalSnapshot, null);
    }

    public static string UniqueOutput(string directory, string name, string suffix)
    {
        lock (OutputReservationLock)
        {
            return FindUniqueOutputLocked(directory, name, suffix, reserved: null);
        }
    }

    internal static string ReserveUniqueOutput(string directory, string name, string suffix, HashSet<string> reserved)
    {
        lock (OutputReservationLock)
        {
            var path = FindUniqueOutputLocked(directory, name, suffix, reserved);
            reserved.Add(path);
            return path;
        }
    }

    internal static void ReleaseReservedOutput(string path, HashSet<string> reserved)
    {
        lock (OutputReservationLock) reserved.Remove(path);
    }

    private static string FindUniqueOutputLocked(string directory, string name, string suffix, HashSet<string>? reserved)
    {
        for (var i = 0; ; i++)
        {
            var path = Path.Combine(directory, name + (i == 0 ? "" : $"-{i}") + "." + suffix);
            if (!File.Exists(path) && !Directory.Exists(path) && (reserved == null || !reserved.Contains(path)))
                return path;
        }
    }
    private static string SafeName(string value) => new(value.Take(80).Select(c => Path.GetInvalidFileNameChars().Contains(c) || c is '/' or '\\' ? '-' : c).ToArray());
    private static bool IsStorageFailure(Exception error) => error is OutputWriteException or UnauthorizedAccessException ||
        (error is IOException && (error.HResult & 0xffff) is 39 or 112 or 5 or 19);
    private static void VerifyDestination(string directory)
    {
        var probe = Path.Combine(directory, ".rawlab-write-" + Guid.NewGuid());
        try { using (var stream = new FileStream(probe, FileMode.CreateNew)) stream.WriteByte(0); File.Delete(probe); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { throw new OutputWriteException(Loc.Text("无法写入输出目录，请检查访问权限和剩余空间。"), error); }
    }
}
