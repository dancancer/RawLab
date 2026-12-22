using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RawLab.Windows;

internal sealed record ScopesComputationResult(
    ScopesSnapshot Snapshot,
    ScopesRenderedImages Images);

internal sealed class ScopesCoordinator
{
    internal const int MaxCachedImages = 2;

    internal delegate ScopesSnapshot ComputeDelegate(
        byte[] pixels,
        int width,
        int height,
        int strideBytes,
        int pixelFormat,
        ScopesComputeOptions options);

    private sealed record CachedPixelBuffer(
        object CacheKey,
        byte[] Pixels,
        int Width,
        int Height,
        int StrideBytes);

    private sealed record Job(
        long Generation,
        long CacheEpoch,
        object CacheKey,
        Func<BitmapSource?> SourceProvider,
        ScopesComputeOptions Options,
        Dispatcher? CallbackDispatcher,
        Action<ScopesComputationResult> OnReady,
        Action<Exception>? OnError);

    private readonly object sync = new();
    private readonly ComputeDelegate compute;
    private readonly List<CachedPixelBuffer> cachedBuffers = new(MaxCachedImages);
    private Job? pendingJob;
    private bool isRunning;
    private long generation;
    private long cacheEpoch;

    internal ScopesCoordinator(ComputeDelegate? compute = null)
    {
        this.compute = compute ?? ScopesNative.ComputeScopes;
    }

    internal int CachedImageCountForTests
    {
        get
        {
            lock (sync)
            {
                return cachedBuffers.Count;
            }
        }
    }

    internal long GenerationForTests
    {
        get
        {
            lock (sync)
            {
                return generation;
            }
        }
    }

    internal long Schedule(
        BitmapSource sourceImage,
        ScopesComputeOptions options,
        Action<ScopesComputationResult> onReady,
        Action<Exception>? onError = null,
        Dispatcher? callbackDispatcher = null)
    {
        ArgumentNullException.ThrowIfNull(sourceImage);
        if (!sourceImage.IsFrozen && sourceImage.CanFreeze)
        {
            sourceImage.Freeze();
        }
        return Schedule(
            sourceImage,
            () => sourceImage,
            options,
            onReady,
            onError,
            callbackDispatcher ?? sourceImage.Dispatcher);
    }

    internal long Schedule(
        object cacheKey,
        Func<BitmapSource?> sourceProvider,
        ScopesComputeOptions options,
        Action<ScopesComputationResult> onReady,
        Action<Exception>? onError = null,
        Dispatcher? callbackDispatcher = null)
    {
        ArgumentNullException.ThrowIfNull(cacheKey);
        ArgumentNullException.ThrowIfNull(sourceProvider);
        ArgumentNullException.ThrowIfNull(options);
        ArgumentNullException.ThrowIfNull(onReady);

        var dispatcher = callbackDispatcher ?? Dispatcher.CurrentDispatcher;
        long nextGen;
        var shouldLaunch = false;
        lock (sync)
        {
            generation++;
            nextGen = generation;
            pendingJob = new Job(nextGen, cacheEpoch, cacheKey, sourceProvider, options, dispatcher, onReady, onError);
            if (!isRunning)
            {
                isRunning = true;
                shouldLaunch = true;
            }
        }

        if (shouldLaunch)
        {
            _ = Task.Run(ProcessLoop);
        }
        return nextGen;
    }

    internal void CancelAll(bool purgeCaches = false)
    {
        lock (sync)
        {
            generation++;
            pendingJob = null;
            if (purgeCaches)
            {
                cacheEpoch++;
                cachedBuffers.Clear();
            }
        }
    }

    internal void ClearCaches()
    {
        lock (sync)
        {
            cacheEpoch++;
            cachedBuffers.Clear();
        }
    }

    private void ProcessLoop()
    {
        while (true)
        {
            Job? job;
            lock (sync)
            {
                job = pendingJob;
                pendingJob = null;
                if (job == null)
                {
                    isRunning = false;
                    return;
                }
            }

            try
            {
                var buffer = GetOrExtractBuffer(job.CacheKey, job.SourceProvider, job.CacheEpoch);
                if (buffer == null || IsStale(job.Generation, job.CacheEpoch))
                {
                    continue;
                }

                var snapshot = compute(
                    buffer.Pixels,
                    buffer.Width,
                    buffer.Height,
                    buffer.StrideBytes,
                    Native.PixelFormatBgra8,
                    job.Options);

                if (IsStale(job.Generation, job.CacheEpoch))
                {
                    continue;
                }

                var images = ScopesTraceRenderer.RenderAll(snapshot);
                if (IsStale(job.Generation, job.CacheEpoch))
                {
                    continue;
                }

                var result = new ScopesComputationResult(snapshot, images);
                Deliver(job, () =>
                {
                    if (!IsStale(job.Generation, job.CacheEpoch))
                    {
                        job.OnReady(result);
                    }
                });
            }
            catch (Exception error)
            {
                if (!IsStale(job.Generation, job.CacheEpoch) && job.OnError != null)
                {
                    Deliver(job, () =>
                    {
                        if (!IsStale(job.Generation, job.CacheEpoch))
                        {
                            job.OnError(error);
                        }
                    });
                }
            }
        }
    }

    private CachedPixelBuffer? GetOrExtractBuffer(object cacheKey, Func<BitmapSource?> sourceProvider, long expectedEpoch)
    {
        lock (sync)
        {
            if (cacheEpoch != expectedEpoch)
            {
                return null;
            }
            for (var i = 0; i < cachedBuffers.Count; i++)
            {
                if (ReferenceEquals(cachedBuffers[i].CacheKey, cacheKey))
                {
                    var hit = cachedBuffers[i];
                    if (i != cachedBuffers.Count - 1)
                    {
                        cachedBuffers.RemoveAt(i);
                        cachedBuffers.Add(hit);
                    }
                    return hit;
                }
            }
        }

        var sourceImage = sourceProvider();
        if (sourceImage == null)
        {
            return null;
        }
        if (!sourceImage.IsFrozen && sourceImage.CanFreeze)
        {
            sourceImage.Freeze();
        }
        var (bgra8, width, height, stride) = RenderEngine.ExtractBGRA8Preview(sourceImage);
        if (width <= 0 || height <= 0 || bgra8.Length == 0)
        {
            return null;
        }
        var extracted = new CachedPixelBuffer(cacheKey, bgra8, width, height, stride);

        lock (sync)
        {
            if (cacheEpoch != expectedEpoch)
            {
                return null;
            }
            for (var i = 0; i < cachedBuffers.Count; i++)
            {
                if (ReferenceEquals(cachedBuffers[i].CacheKey, cacheKey))
                {
                    return cachedBuffers[i];
                }
            }
            if (cachedBuffers.Count >= MaxCachedImages)
            {
                cachedBuffers.RemoveAt(0);
            }
            cachedBuffers.Add(extracted);
            return extracted;
        }
    }

    private bool IsStale(long jobGeneration, long jobEpoch)
    {
        lock (sync)
        {
            return jobGeneration != generation || jobEpoch != cacheEpoch;
        }
    }

    private static void Deliver(Job job, Action callback)
    {
        var dispatcher = job.CallbackDispatcher;
        if (dispatcher == null || dispatcher.CheckAccess())
        {
            callback();
            return;
        }
        _ = dispatcher.BeginInvoke(callback, DispatcherPriority.Background);
    }
}
