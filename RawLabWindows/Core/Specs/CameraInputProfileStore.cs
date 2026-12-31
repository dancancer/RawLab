using System.Security.Cryptography;
using System.Text.Json;

namespace RawLab.Windows;

public enum CameraInputProfileStoreErrorKind
{
    NotDcpFile,
    TooLarge,
    MissingProfile,
    HashMismatch,
    IoFailed,
    Incompatible,
}

public sealed class CameraInputProfileStoreException : InvalidOperationException
{
    public CameraInputProfileStoreErrorKind Kind { get; }
    public uint NativeErrorCode { get; }

    public CameraInputProfileStoreException(
        CameraInputProfileStoreErrorKind kind,
        string message,
        uint nativeErrorCode = 0u,
        Exception? inner = null)
        : base(message, inner)
    {
        Kind = kind;
        NativeErrorCode = nativeErrorCode;
    }

    public static string LocalizedNativeError(uint errorCode) => (Native.CameraInputProfileError)errorCode switch
    {
        Native.CameraInputProfileError.Malformed => Loc.Text("相机配置文件格式无效或已损坏。"),
        Native.CameraInputProfileError.TooLarge => Loc.Text("相机配置文件过大（上限 128 MB）。"),
        Native.CameraInputProfileError.TripleIlluminant => Loc.Text("暂不支持三光源（DNG 1.6）相机配置文件。"),
        Native.CameraInputProfileError.UnsupportedIlluminant => Loc.Text("相机配置文件包含不支持的标准光源。"),
        Native.CameraInputProfileError.InvalidCalibration => Loc.Text("相机配置文件的色彩标定矩阵无效。"),
        Native.CameraInputProfileError.InvalidTable => Loc.Text("相机配置文件的色相饱和度表或外观表无效。"),
        Native.CameraInputProfileError.InvalidToneCurve => Loc.Text("相机配置文件的色调曲线无效。"),
        Native.CameraInputProfileError.UnsupportedStages => Loc.Text("相机配置文件包含暂不支持的处理阶段。"),
        Native.CameraInputProfileError.CameraModelMismatch => Loc.Text("该相机配置文件与当前照片的相机型号不匹配。"),
        Native.CameraInputProfileError.UnsupportedSource => Loc.Text("当前照片不支持相机输入配置（仅支持普通三色 RAW）。"),
        Native.CameraInputProfileError.UnsupportedProcessingVersion => Loc.Text("相机输入配置仅支持处理版本 v4 及以上。"),
        Native.CameraInputProfileError.NonIdentityDngCalibration => Loc.Text("当前 DNG 包含非单位相机校准矩阵，暂不支持相机输入配置。"),
        Native.CameraInputProfileError.DngVersionTooNew => Loc.Text("相机配置文件的 DNG 版本过高，暂不支持。"),
        _ => Loc.Text("相机配置文件校验失败。"),
    };

    public static CameraInputProfileStoreException NotDcpFile() =>
        new(CameraInputProfileStoreErrorKind.NotDcpFile, Loc.Text("请选择 .dcp 格式的相机配置文件。"));

    public static CameraInputProfileStoreException TooLarge() =>
        new(CameraInputProfileStoreErrorKind.TooLarge, Loc.Text("相机配置文件过大（上限 128 MB）。"));

    public static CameraInputProfileStoreException MissingProfile() =>
        new(CameraInputProfileStoreErrorKind.MissingProfile, Loc.Text("找不到已导入的相机输入配置文件，请重新导入。"));

    public static CameraInputProfileStoreException HashMismatch() =>
        new(CameraInputProfileStoreErrorKind.HashMismatch, Loc.Text("相机输入配置文件内容已变更或校验失败，请重新导入。"));

    public static CameraInputProfileStoreException IoFailed(Exception? inner = null) =>
        new(CameraInputProfileStoreErrorKind.IoFailed, Loc.Text("无法读取相机配置文件。"), inner: inner);

    public static CameraInputProfileStoreException Incompatible(uint nativeErrorCode) =>
        new(CameraInputProfileStoreErrorKind.Incompatible, LocalizedNativeError(nativeErrorCode), nativeErrorCode);
}

public sealed record CameraInputProfileInstallResult(
    CameraInputProfileSettings Settings,
    CameraInputProfileProbeResult Info,
    string FilePath);

public static class CameraInputProfileStore
{
    public const long MaxFileBytes = 128L * 1024L * 1024L;
    private const string IndexFileName = "index.json";
    private static readonly object IndexLock = new();

    public static string AssetPath(string sha256, string directory) =>
        Path.Combine(directory, $"{sha256}.dcp");

    public static string VerifiedPath(CameraInputProfileSettings profile, string directory)
    {
        if (!profile.IsDcpFile || !CameraInputProfileSettings.IsValidLowerHexSha256(profile.Sha256))
            throw CameraInputProfileStoreException.MissingProfile();

        var target = AssetPath(profile.Sha256!, directory);
        if (!File.Exists(target))
            throw CameraInputProfileStoreException.MissingProfile();

        FileInfo info;
        try
        {
            info = new FileInfo(target);
        }
        catch (Exception ex)
        {
            throw CameraInputProfileStoreException.IoFailed(ex);
        }

        if (info.Length > MaxFileBytes)
            throw CameraInputProfileStoreException.TooLarge();
        if (info.Length <= 0)
            throw CameraInputProfileStoreException.HashMismatch();

        string actualSha;
        try
        {
            actualSha = ComputeBoundedSha256(target);
        }
        catch (CameraInputProfileStoreException)
        {
            throw;
        }
        catch (Exception ex)
        {
            throw CameraInputProfileStoreException.IoFailed(ex);
        }

        if (!string.Equals(actualSha, profile.Sha256, StringComparison.Ordinal))
            throw CameraInputProfileStoreException.HashMismatch();

        return target;
    }

    public static string? ResolvePathIfValid(CameraInputProfileSettings profile, string directory)
    {
        try
        {
            return VerifiedPath(profile, directory);
        }
        catch
        {
            return null;
        }
    }

    public static CameraInputProfileInstallResult InstallFromFile(
        string sourcePath,
        string? rawPath,
        string directory,
        ICameraInputProfileGateway? gateway = null)
    {
        if (string.IsNullOrWhiteSpace(sourcePath) ||
            !sourcePath.Trim().EndsWith(".dcp", StringComparison.OrdinalIgnoreCase))
        {
            throw CameraInputProfileStoreException.NotDcpFile();
        }
        if (!File.Exists(sourcePath))
            throw CameraInputProfileStoreException.IoFailed();

        Directory.CreateDirectory(directory);
        var staging = Path.Combine(directory, $".import-{Guid.NewGuid():N}.dcp");
        try
        {
            string streamSha;
            try
            {
                using var input = new FileStream(sourcePath, FileMode.Open, FileAccess.Read, FileShare.Read);
                streamSha = CopyBoundedAndHash(input, staging);
            }
            catch (CameraInputProfileStoreException)
            {
                throw;
            }
            catch (Exception ex)
            {
                throw CameraInputProfileStoreException.IoFailed(ex);
            }

            var activeGateway = gateway ?? DefaultCameraInputProfileGateway.Instance;
            CameraInputProfileProbeResult probe;
            try
            {
                probe = activeGateway.Probe(staging, rawPath);
            }
            catch (CameraInputProfileStoreException)
            {
                throw;
            }
            catch (Exception ex)
            {
                throw CameraInputProfileStoreException.IoFailed(ex);
            }

            if (probe.Status == Native.StatusIoError)
                throw CameraInputProfileStoreException.IoFailed();

            if (probe.ErrorCode != (uint)Native.CameraInputProfileError.Ok)
                throw CameraInputProfileStoreException.Incompatible(probe.ErrorCode);

            if (probe.Status != Native.StatusOk)
            {
                var err = probe.RawErrorCode != 0u
                    ? probe.RawErrorCode
                    : (uint)Native.CameraInputProfileError.Malformed;
                throw CameraInputProfileStoreException.Incompatible(err);
            }

            if (!string.IsNullOrEmpty(rawPath) && !probe.MatchesRaw)
            {
                var rawCode = probe.RawErrorCode != (uint)Native.CameraInputProfileError.Ok
                    ? probe.RawErrorCode
                    : (uint)Native.CameraInputProfileError.CameraModelMismatch;
                throw CameraInputProfileStoreException.Incompatible(rawCode);
            }

            var sha = (probe.Sha256 ?? string.Empty).Trim().ToLowerInvariant();
            if (!CameraInputProfileSettings.IsValidLowerHexSha256(sha) ||
                !string.Equals(sha, streamSha, StringComparison.Ordinal))
            {
                throw CameraInputProfileStoreException.HashMismatch();
            }

            var finalPath = AssetPath(sha, directory);
            try
            {
                File.Move(staging, finalPath, overwrite: true);
            }
            catch (Exception ex)
            {
                throw CameraInputProfileStoreException.IoFailed(ex);
            }

            var record = new StoredCameraInputProfileRecord(
                Sha256: sha,
                ProfileName: probe.ProfileName ?? string.Empty,
                UniqueCameraModel: probe.UniqueCameraModel ?? string.Empty,
                Capabilities: probe.Flags,
                ImportedAtEpochMs: DateTimeOffset.UtcNow.ToUnixTimeMilliseconds());
            lock (IndexLock)
            {
                UpsertIndexLocked(directory, record);
            }

            var trimmedName = probe.ProfileName?.Trim();
            var trimmedModel = probe.UniqueCameraModel?.Trim();
            var settings = new CameraInputProfileSettings
            {
                Source = CameraInputProfileSources.DcpFile,
                Sha256 = sha,
                DngProfileIndex = null,
                ProfileName = string.IsNullOrEmpty(trimmedName) ? null : trimmedName,
                UniqueCameraModel = string.IsNullOrEmpty(trimmedModel) ? null : trimmedModel,
                HueSatMap = true,
                LookTable = true,
                ToneCurve = false,
            };
            return new CameraInputProfileInstallResult(settings, probe, finalPath);
        }
        finally
        {
            try
            {
                if (File.Exists(staging))
                    File.Delete(staging);
            }
            catch
            {
            }
        }
    }

    public static IReadOnlyList<StoredCameraInputProfileRecord> ListImportedProfiles(
        string directory,
        string? matchingCameraModel = null)
    {
        lock (IndexLock)
        {
            var records = ReadIndexLocked(directory);
            var want = matchingCameraModel?.Trim().ToLowerInvariant() ?? string.Empty;
            var filtered = new List<StoredCameraInputProfileRecord>();
            foreach (var rec in records)
            {
                if (!CameraInputProfileSettings.IsValidLowerHexSha256(rec.Sha256)) continue;
                var file = AssetPath(rec.Sha256, directory);
                if (!File.Exists(file)) continue;
                if (!string.IsNullOrEmpty(want))
                {
                    var have = (rec.UniqueCameraModel ?? string.Empty).Trim().ToLowerInvariant();
                    if (!string.IsNullOrEmpty(have) && !string.Equals(have, want, StringComparison.Ordinal))
                        continue;
                }
                filtered.Add(rec);
            }
            filtered.Sort((a, b) => b.ImportedAtEpochMs.CompareTo(a.ImportedAtEpochMs));
            return filtered;
        }
    }

    private static string CopyBoundedAndHash(Stream input, string destinationPath)
    {
        using var hasher = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        using var output = new FileStream(destinationPath, FileMode.Create, FileAccess.Write, FileShare.None);
        var buffer = new byte[64 * 1024];
        long total = 0;
        while (true)
        {
            var read = input.Read(buffer, 0, buffer.Length);
            if (read <= 0) break;
            total += read;
            if (total > MaxFileBytes)
                throw CameraInputProfileStoreException.TooLarge();
            hasher.AppendData(buffer, 0, read);
            output.Write(buffer, 0, read);
        }
        output.Flush(flushToDisk: true);
        if (total == 0)
            throw CameraInputProfileStoreException.Incompatible((uint)Native.CameraInputProfileError.Malformed);
        return Convert.ToHexString(hasher.GetHashAndReset()).ToLowerInvariant();
    }

    private static string ComputeBoundedSha256(string path)
    {
        using var hasher = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        using var input = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        var buffer = new byte[64 * 1024];
        long total = 0;
        while (true)
        {
            var read = input.Read(buffer, 0, buffer.Length);
            if (read <= 0) break;
            total += read;
            if (total > MaxFileBytes)
                throw CameraInputProfileStoreException.TooLarge();
            hasher.AppendData(buffer, 0, read);
        }
        return Convert.ToHexString(hasher.GetHashAndReset()).ToLowerInvariant();
    }

    private static List<StoredCameraInputProfileRecord> ReadIndexLocked(string directory)
    {
        var indexPath = Path.Combine(directory, IndexFileName);
        if (!File.Exists(indexPath)) return [];
        try
        {
            var json = File.ReadAllText(indexPath);
            return JsonSerializer.Deserialize<List<StoredCameraInputProfileRecord>>(json) ?? [];
        }
        catch
        {
            return [];
        }
    }

    private static void UpsertIndexLocked(string directory, StoredCameraInputProfileRecord record)
    {
        var existing = ReadIndexLocked(directory);
        existing.RemoveAll(r => string.Equals(r.Sha256, record.Sha256, StringComparison.Ordinal));
        existing.Add(record);
        Directory.CreateDirectory(directory);
        var indexPath = Path.Combine(directory, IndexFileName);
        var tmp = Path.Combine(directory, $".index-{Guid.NewGuid():N}.tmp");
        try
        {
            var json = JsonSerializer.Serialize(existing);
            File.WriteAllText(tmp, json);
            File.Move(tmp, indexPath, overwrite: true);
        }
        finally
        {
            try
            {
                if (File.Exists(tmp))
                    File.Delete(tmp);
            }
            catch
            {
            }
        }
    }
}
