namespace RawLab.Windows;

/// <summary>识别本身。所有调用都来自 <see cref="ObjectMaskRunner"/> 的同一个串行队列，一次一个；失败抛 <see cref="ObjectMaskFailureException"/>。</summary>
internal interface IObjectMaskCore
{
    /// <summary>装在哪里。没有装好、损坏或不支持时抛 <see cref="ObjectMaskFailureException"/>。</summary>
    string ModelDirectory(CancellationToken token);
    /// <summary>看一遍照片。前一个会话在这里关掉。</summary>
    void Open(SubjectMaskPicture image, string modelDirectory, CancellationToken token);
    ObjectSelection? Select(ObjectPrompt prompt, CancellationToken token);
    ObjectSelection? Refine(ObjectPrompt prompt, long freePixels, long freeCharacters, CancellationToken token);
    void Idle();
    void Close();
}

/// <summary>
/// 照着 <see cref="ObjectSelectState"/> 的要求在单条有序后台队列上排队、取消、计时，再把结果派回界面线程。
/// </summary>
internal sealed class ObjectMaskRunner : IDisposable
{
    internal delegate void Report(Func<ObjectSelectState, IReadOnlyList<ObjectSelectState.Effect>> change);
    /// <summary>准备识别用的图，可以在任意线程上交回来，但一定要交回来一次。</summary>
    internal delegate void PictureProvider(CancellationToken token, Action<SubjectMaskPicture?, Exception?> deliver);

    internal static readonly TimeSpan SettleDelay = TimeSpan.FromMilliseconds(300);

    private readonly IObjectMaskCore core;
    private readonly Report report;
    private readonly Action<Action> dispatch;
    private readonly Action? onQueueIdle;
    private readonly TimeSpan settleDelay;

    // 真正的 FIFO 单有序队列：SemaphoreSlim 不保证唤醒顺序。
    private readonly object queueGate = new();
    private readonly Queue<Action> queue = new();
    private bool draining;

    private readonly List<CancellationTokenSource> running = [];
    private CancellationTokenSource? refining;

    internal ObjectMaskRunner(
        IObjectMaskCore core,
        Report report,
        Action<Action> dispatch,
        Action? onQueueIdle = null,
        TimeSpan? settleDelay = null)
    {
        this.core = core;
        this.report = report;
        this.dispatch = dispatch;
        this.onQueueIdle = onQueueIdle;
        this.settleDelay = settleDelay ?? SettleDelay;
    }

    internal bool IsBusy
    {
        get { lock (queueGate) return draining; }
    }

    public void Dispose()
    {
        foreach (var request in running) request.Cancel();
        Enqueue(core.Close);
    }

    /// <summary>等待队列中当前及之前入队的全部调用执行完毕（关窗口、删模型前等会话真正关闭）。</summary>
    internal Task WaitForIdleAsync()
    {
        var done = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        Enqueue(() => done.TrySetResult());
        return done.Task;
    }

    /// <summary>Write 由客户端自己做，不能传进来。</summary>
    internal void Perform(
        ObjectSelectState.Effect effect,
        PictureProvider picture,
        (long Pixels, long Characters) free)
    {
        switch (effect.Kind)
        {
            case ObjectSelectState.EffectKind.Open:
                Open(effect.Ticket!.Value, picture);
                break;
            case ObjectSelectState.EffectKind.Select:
            {
                var ticket = effect.Ticket!.Value;
                var prompt = effect.Prompt!;
                var request = Begin();
                Enqueue(() =>
                {
                    var result = RunSelect(request.Token, () => core.Select(prompt, request.Token));
                    Finish(request, state => state.Selected(ticket, result));
                });
                break;
            }
            case ObjectSelectState.EffectKind.Settle:
            {
                var ticket = effect.Ticket!.Value;
                _ = Task.Delay(settleDelay).ContinueWith(
                    _ => dispatch(() => report(state => state.Settled(ticket))),
                    TaskScheduler.Default);
                break;
            }
            case ObjectSelectState.EffectKind.Refine:
            {
                var ticket = effect.Ticket!.Value;
                var prompt = effect.Prompt!;
                var request = Begin();
                refining = request;
                Enqueue(() =>
                {
                    var result = RunSelect(request.Token, () =>
                    {
                        var selection = core.Refine(prompt, free.Pixels, free.Characters, request.Token);
                        if (selection == null) return null;
                        var marked = SubjectMaskLensMark.AddTo(selection.Raster, ticket.Photo.Lens);
                        return new ObjectSelection(marked, selection.Coverage, selection.HasFineEdge);
                    });
                    Finish(request, state => state.Refined(ticket, result));
                });
                break;
            }
            case ObjectSelectState.EffectKind.CancelRefine:
                refining?.Cancel();
                break;
            case ObjectSelectState.EffectKind.Cancel:
                foreach (var request in running) request.Cancel();
                break;
            case ObjectSelectState.EffectKind.Idle:
                Enqueue(core.Idle);
                break;
            case ObjectSelectState.EffectKind.Close:
                Enqueue(core.Close);
                break;
            case ObjectSelectState.EffectKind.Write:
                throw new InvalidOperationException("The client writes the object mask layer.");
        }
    }

    private void Open(ObjectSelectState.Ticket ticket, PictureProvider picture)
    {
        var request = Begin();
        // 只在串行队列上读写。核对模型和出图同时进行；没有模型或不支持时不用等图出来。
        string? resolvedDirectory = null;
        var modelReportedFailure = false;
        Enqueue(() =>
        {
            var failure = RunUnit(request.Token, () => resolvedDirectory = core.ModelDirectory(request.Token));
            if (failure == null) return;
            modelReportedFailure = true;
            request.Cancel();
            Finish(request, state => state.Opened(ticket, failure));
        });
        picture(request.Token, (image, error) =>
        {
            Enqueue(() =>
            {
                if (modelReportedFailure) return;
                var failure = RunUnit(request.Token, () =>
                {
                    if (error != null) throw error;
                    if (image == null) throw new ObjectMaskFailureException(ObjectMaskFailure.Failed);
                    var dir = resolvedDirectory ?? throw new ObjectMaskFailureException(ObjectMaskFailure.ModelMissing);
                    core.Open(image, dir, request.Token);
                });
                Finish(request, state => state.Opened(ticket, failure));
            });
        });
    }

    private CancellationTokenSource Begin()
    {
        var request = new CancellationTokenSource();
        running.Add(request);
        return request;
    }

    private void Finish(CancellationTokenSource request, Func<ObjectSelectState, IReadOnlyList<ObjectSelectState.Effect>> change)
    {
        dispatch(() =>
        {
            running.Remove(request);
            if (ReferenceEquals(refining, request)) refining = null;
            report(change);
        });
    }

    private void Enqueue(Action work)
    {
        lock (queueGate)
        {
            queue.Enqueue(work);
            if (!draining)
            {
                draining = true;
                _ = Task.Run(Drain);
            }
        }
    }

    private void Drain()
    {
        while (true)
        {
            Action next;
            lock (queueGate)
            {
                if (queue.Count == 0)
                {
                    draining = false;
                    break;
                }
                next = queue.Dequeue();
            }
            try { next(); }
            catch
            {
                // 队列任务内部已处理异常；这里兜底防止后台队列因未捕获异常中断。
            }
        }
        onQueueIdle?.Invoke();
    }

    private static ObjectMaskFailure? RunUnit(CancellationToken token, Action body)
    {
        if (token.IsCancellationRequested) return ObjectMaskFailure.Cancelled;
        try
        {
            body();
            return null;
        }
        catch (Exception ex)
        {
            return MapException(token, ex);
        }
    }

    private static ObjectSelectResult RunSelect(CancellationToken token, Func<ObjectSelection?> body)
    {
        if (token.IsCancellationRequested) return ObjectSelectResult.Fail(ObjectMaskFailure.Cancelled);
        try
        {
            return ObjectSelectResult.Ok(body());
        }
        catch (Exception ex)
        {
            return ObjectSelectResult.Fail(MapException(token, ex));
        }
    }

    private static ObjectMaskFailure MapException(CancellationToken token, Exception ex)
    {
        if (token.IsCancellationRequested || ex is OperationCanceledException) return ObjectMaskFailure.Cancelled;
        return ex is ObjectMaskFailureException failure ? failure.Failure : ObjectMaskFailure.Failed;
    }
}
