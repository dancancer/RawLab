using System.Net;
using System.Net.Http;

namespace RawLab.Windows;

/// <summary>可以续传的下载：中断后留下已经下好的部分，下次从那里接着下。只在建立时要求了才这样做。</summary>
internal sealed partial class AIModelPackageStore
{
    private readonly bool resumeDownloads;

    /// <summary>名字里带校验值，换了模型包不会接错；也不带会被当作残留清掉的前缀。</summary>
    private static string ResumableName(AIModelPackageDescriptor descriptor) => $"partial-{descriptor.ArchiveSha256}";

    /// <summary>网络或用户中断的可以接着下；内容不对、磁盘写满的留着没有用。</summary>
    private static bool CanResumeAfter(AIModelPackageErrorCode code) => code is
        AIModelPackageErrorCode.Cancelled or AIModelPackageErrorCode.NetworkUnavailable or
        AIModelPackageErrorCode.NetworkTimeout or AIModelPackageErrorCode.NetworkError or
        AIModelPackageErrorCode.HttpNotFound or AIModelPackageErrorCode.HttpStatus;

    private static ulong ResumeOffset(string partPath, ulong expectedBytes)
    {
        var part = new FileInfo(partPath);
        if (!part.Exists) return 0;
        if (!TempCleanup.IsReparsePoint(part) && (ulong)part.Length <= expectedBytes) return (ulong)part.Length;
        TryDeleteFileSafe(partPath);
        return 0;
    }

    /// <summary>服务器从要求的位置接着给。给错位置时按内容不对处理，删掉重来。</summary>
    private static bool ContinuesAt(HttpResponseMessage response, ulong offset)
    {
        if (offset == 0) return false;
        if (response.StatusCode == HttpStatusCode.PartialContent && response.Content.Headers.ContentRange?.From == (long)offset) return true;
        if (response.StatusCode is HttpStatusCode.PartialContent or HttpStatusCode.RequestedRangeNotSatisfiable)
            throw new AIModelPackageException(AIModelPackageErrorCode.ArchiveSizeMismatch, "The server cannot continue the download");
        return false;
    }

    /// <summary>已装好的和没下完的一共占多少空间。</summary>
    internal long UsedBytes()
    {
        try
        {
            var root = new DirectoryInfo(StorageRoot);
            return root.Exists ? root.EnumerateFiles("*", SearchOption.AllDirectories).Sum(file => file.Length) : 0;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { return 0; }
    }
}
