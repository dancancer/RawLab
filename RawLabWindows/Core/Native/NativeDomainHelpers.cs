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
            "verification_failed" => MapAIModelVerificationMessage(message),
            "ai_model_error" => MapAIModelErrorMessage(message),
            "io_error" => AIModelPackageErrorCode.FileSystemError,
            _ => AIModelPackageErrorCode.InvalidCatalog
        };
        return new AIModelPackageException(code, message, requiredBytes: requiredBytes, availableBytes: availableBytes);
    }

    private static AIModelPackageErrorCode MapAIModelVerificationMessage(string message) =>
        message.Contains("missing", StringComparison.OrdinalIgnoreCase) &&
        message.Contains("archive", StringComparison.OrdinalIgnoreCase)
            ? AIModelPackageErrorCode.FileSystemError
            : message.Contains("size", StringComparison.OrdinalIgnoreCase) &&
              message.Contains("archive", StringComparison.OrdinalIgnoreCase)
                ? AIModelPackageErrorCode.ArchiveSizeMismatch
                : message.Contains("sha", StringComparison.OrdinalIgnoreCase) &&
                  message.Contains("archive", StringComparison.OrdinalIgnoreCase)
                    ? AIModelPackageErrorCode.ArchiveDigestMismatch
                    : AIModelPackageErrorCode.MemberVerificationFailed;

    private static AIModelPackageErrorCode MapAIModelErrorMessage(string message)
    {
        if (message.Contains("URL", StringComparison.Ordinal) ||
            message.Contains("IPv6 host", StringComparison.Ordinal))
            return AIModelPackageErrorCode.InsecureUrl;
        if (message.StartsWith("Archive is missing", StringComparison.Ordinal) ||
            message.StartsWith("Unable to iterate package directory", StringComparison.Ordinal) ||
            message.StartsWith("Unable to query filesystem free space", StringComparison.Ordinal))
            return AIModelPackageErrorCode.FileSystemError;
        if (message.StartsWith("Archive size mismatch", StringComparison.Ordinal))
            return AIModelPackageErrorCode.ArchiveSizeMismatch;
        if (message.StartsWith("Archive SHA-256 mismatch", StringComparison.Ordinal))
            return AIModelPackageErrorCode.ArchiveDigestMismatch;
        if (message.StartsWith("Package ", StringComparison.Ordinal) ||
            message.StartsWith("Unable to stat package member", StringComparison.Ordinal) ||
            message.StartsWith("Unexpected item in package", StringComparison.Ordinal) ||
            message.StartsWith("Duplicate item in package", StringComparison.Ordinal) ||
            message.StartsWith("Expected directory at ", StringComparison.Ordinal) ||
            message.StartsWith("Expected regular file at ", StringComparison.Ordinal) ||
            message.StartsWith("File has multiple hard links", StringComparison.Ordinal) ||
            message.StartsWith("File size mismatch at ", StringComparison.Ordinal) ||
            message.StartsWith("File SHA-256 mismatch at ", StringComparison.Ordinal) ||
            message.StartsWith("Missing expected items in package", StringComparison.Ordinal))
            return AIModelPackageErrorCode.MemberVerificationFailed;
        return AIModelPackageErrorCode.InvalidCatalog;
    }
}
