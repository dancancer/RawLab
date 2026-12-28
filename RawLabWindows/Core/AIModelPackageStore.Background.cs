namespace RawLab.Windows;

internal sealed partial class AIModelPackageStore
{
    // 取消以后安装还要一会儿才停下；这时又开始下载的话，两次会删掉对方正在用的文件。
    private readonly SemaphoreSlim installGate = new(1, 1);

    /// <summary>可以在界面线程上调用：下载、检查、解包和安装都在后台，<paramref name="onProgress"/> 也从后台线程调用。</summary>
    internal Task<string> DownloadAndInstallAsync(
        CancellationToken cancellationToken = default,
        Action<AIModelInstallPhase>? onProgress = null) => Task.Run(async () =>
    {
        try { await installGate.WaitAsync(cancellationToken); }
        catch (OperationCanceledException) { throw new AIModelPackageException(AIModelPackageErrorCode.Cancelled); }
        try { return await InstallAsync(cancellationToken, onProgress); }
        finally { installGate.Release(); }
    });
}
