using System.Text.Json;

namespace RawLab.Windows;

internal static class NativeDomainHelpers
{
    internal static (string Reason, string Message) ParseErrorBlob(ref Native.DcpBlob errorBlob, string fallback = "Native operation failed.")
    {
        var raw = Native.ConsumeBlobUtf8(ref errorBlob);
        if (string.IsNullOrWhiteSpace(raw))
            return (string.Empty, fallback);
        try
        {
            using var doc = JsonDocument.Parse(raw);
            if (doc.RootElement.ValueKind == JsonValueKind.Object)
            {
                var reason = doc.RootElement.TryGetProperty("reason", out var r) && r.ValueKind == JsonValueKind.String
                    ? r.GetString() ?? string.Empty
                    : string.Empty;
                var msg = doc.RootElement.TryGetProperty("message", out var m) && m.ValueKind == JsonValueKind.String
                    ? m.GetString() ?? fallback
                    : raw;
                return (reason, msg);
            }
        }
        catch (JsonException) { }
        return (string.Empty, raw);
    }

    internal static AdjustmentTransferException MapTransferException(string reason, string message)
    {
        var failure = reason switch
        {
            "unsupported_version" => AdjustmentFailure.UnsupportedVersion,
            "empty_scope" => AdjustmentFailure.EmptyScope,
            "draft_requires_preflight" => AdjustmentFailure.Draft,
            "incompatible" => AdjustmentFailure.Incompatible,
            "missing_look" => AdjustmentFailure.MissingLook,
            "unrepresentable" => AdjustmentFailure.Unrepresentable,
            _ => AdjustmentFailure.InvalidPayload
        };
        return new AdjustmentTransferException(failure, message);
    }

    internal static Exception MapBatchJournalException(string reason, string message) => reason switch
    {
        "unsupported_future" => new InvalidDataException(string.IsNullOrWhiteSpace(message)
            ? Loc.Text("无法读取此版本的批量任务。")
            : message),
        "io_error" => new IOException(message),
        _ => new InvalidDataException(message)
    };

    internal static AIModelPackageException MapAIModelException(string reason, string message, ulong requiredBytes = 0, ulong availableBytes = 0)
    {
        var code = reason switch
        {
            "insecure_url" => AIModelPackageErrorCode.InsecureUrl,
            "insufficient_disk_space" => AIModelPackageErrorCode.InsufficientDiskSpace,
            "verification_failed" => message.Contains("missing", StringComparison.OrdinalIgnoreCase) &&
                                     message.Contains("archive", StringComparison.OrdinalIgnoreCase)
                ? AIModelPackageErrorCode.FileSystemError
                : message.Contains("size", StringComparison.OrdinalIgnoreCase) &&
                  message.Contains("archive", StringComparison.OrdinalIgnoreCase)
                    ? AIModelPackageErrorCode.ArchiveSizeMismatch
                    : message.Contains("sha", StringComparison.OrdinalIgnoreCase) &&
                      message.Contains("archive", StringComparison.OrdinalIgnoreCase)
                        ? AIModelPackageErrorCode.ArchiveDigestMismatch
                        : AIModelPackageErrorCode.MemberVerificationFailed,
            "io_error" => AIModelPackageErrorCode.FileSystemError,
            _ => AIModelPackageErrorCode.InvalidCatalog
        };
        return new AIModelPackageException(code, message, requiredBytes: requiredBytes, availableBytes: availableBytes);
    }
}
