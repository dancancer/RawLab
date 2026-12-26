namespace RawLab.Windows;

/// <summary>「选择物体」识别模型仓库：支持断点续传，每次启动后首次装载前全量校验 SHA-256，坏包即删。</summary>
internal sealed class ObjectMaskModel
{
    private readonly AIModelPackageStore store;
    private readonly object gate = new();
    private bool verifiedThisSession;

    internal ObjectMaskModel(AIModelPackageStore store) => this.store = store;

    internal static ObjectMaskModel Create(string root, string? catalogKey = null)
    {
        var key = catalogKey ?? ObjectMaskNative.CatalogKey() ?? "unavailable-object-mask";
        return new(new AIModelPackageStore(root, AIModelCatalog.BundledDescriptor(key), resumeDownloads: true));
    }

    internal ulong DownloadBytes => store.Descriptor?.ArchiveBytes ?? 0;

    internal long UsedBytes() => store.UsedBytes();

    internal string? InstalledPackageDirectory() => store.InstalledPackageDirectory();

    /// <summary>
    /// 在后台串行队列上核对模型包。每次应用启动后首次装载前做全量 SHA-256 校验（防止同长度坏文件导致反复报请重试）；
    /// 校验不通过时删除坏包并返回 Damaged = true，让工具留在面板里提示重新下载。
    /// </summary>
    internal (string? Directory, bool Damaged) ResolveVerifiedDirectory(CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var descriptor = store.Descriptor;
        var candidate = store.InstalledDirectoryPath;
        if (descriptor == null || candidate == null || !Directory.Exists(candidate))
        {
            lock (gate) verifiedThisSession = false;
            return (null, false);
        }

        bool alreadyVerified;
        lock (gate) alreadyVerified = verifiedThisSession;
        if (alreadyVerified)
        {
            if (store.InstalledPackageDirectory() is { } fast) return (fast, false);
            lock (gate) verifiedThisSession = false;
        }

        try
        {
            AIModelPackageStore.VerifyAndNormalizeStagingTree(candidate, descriptor, token);
            lock (gate) verifiedThisSession = true;
            return (candidate, false);
        }
        catch (AIModelPackageException ex) when (ex.Code == AIModelPackageErrorCode.Cancelled)
        {
            throw new OperationCanceledException(token);
        }
        catch (AIModelPackageException ex) when (ex.Code == AIModelPackageErrorCode.MemberVerificationFailed)
        {
            lock (gate) verifiedThisSession = false;
            try { store.RemoveInstalledPackages(); }
            catch (AIModelPackageException) { }
            return (null, true);
        }
        catch (AIModelPackageException ex)
        {
            // 杀毒软件或备份临时占用文件等 I/O 错不能删掉已下载的 73 MB 模型；按失败报请重试，下次放开即可通过。
            lock (gate) verifiedThisSession = false;
            throw new ObjectMaskFailureException(ObjectMaskFailure.Failed, ex.Message);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            lock (gate) verifiedThisSession = false;
            throw new ObjectMaskFailureException(ObjectMaskFailure.Failed, ex.Message);
        }
    }

    internal async Task DownloadAsync(CancellationToken token, Action<AIModelInstallPhase> onProgress)
    {
        await store.DownloadAndInstallAsync(token, onProgress).ConfigureAwait(false);
        lock (gate) verifiedThisSession = true;
    }

    internal void Remove()
    {
        store.RemoveInstalledPackages();
        lock (gate) verifiedThisSession = false;
    }
}
