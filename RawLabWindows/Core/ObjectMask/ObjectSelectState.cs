namespace RawLab.Windows;

/// <summary>
/// 「选择物体」工具的状态。只有规则，不碰界面、线程和模型：每件事是一个方法，返回接下来要做的事，
/// 由客户端照做，做完再用同一张 <see cref="Ticket"/> 报告结果。规则与 Mac 版和共享场景一致。
/// </summary>
internal sealed class ObjectSelectState
{
    /// <summary>一次请求的身份。返回时 Opening 和 Ask 都还是现在的才接受：退一步再点新点，步数相同但提示不同。</summary>
    internal readonly record struct Ticket(int Opening, int Ask, ObjectMaskPhoto Photo);

    internal enum EffectKind { Open, Select, Settle, Refine, Write, CancelRefine, Cancel, Idle, Close }

    internal sealed record Effect(
        EffectKind Kind,
        Ticket? Ticket = null,
        ObjectPrompt? Prompt = null,
        ObjectSelection? Selection = null)
    {
        internal static Effect Open(Ticket ticket) => new(EffectKind.Open, Ticket: ticket);
        internal static Effect Select(Ticket ticket, ObjectPrompt prompt) => new(EffectKind.Select, Ticket: ticket, Prompt: prompt);
        /// <summary>停手一会儿以后调用 <see cref="Settled"/>。</summary>
        internal static Effect Settle(Ticket ticket) => new(EffectKind.Settle, Ticket: ticket);
        internal static Effect Refine(Ticket ticket, ObjectPrompt prompt) => new(EffectKind.Refine, Ticket: ticket, Prompt: prompt);
        /// <summary>等到可以写入时，用 <see cref="MayWrite"/> 核对，加一层，再报告 <see cref="Written"/> 或 <see cref="NotWritten"/>。</summary>
        internal static Effect Write(Ticket ticket, ObjectSelection selection) => new(EffectKind.Write, Ticket: ticket, Selection: selection);
        internal static readonly Effect CancelRefine = new(EffectKind.CancelRefine);
        /// <summary>中断所有正在做和排队的事。</summary>
        internal static readonly Effect Cancel = new(EffectKind.Cancel);
        /// <summary>放掉模型，留照片和特征。</summary>
        internal static readonly Effect Idle = new(EffectKind.Idle);
        internal static readonly Effect Close = new(EffectKind.Close);
    }

    internal enum NoticeKind
    {
        NothingFound,
        EdgesNotRefined,
        PhotoChanged,
        TooManyPoints,
        Failed,
        Unsupported,
        MaskTooLarge,
        OutOfMemory,
        DeviceMissing,
        StackFull
    }

    internal enum HintKind { ModelMissing, Preparing, Draw, Finding, Correct, StillWrong, Refining, Notice }

    internal readonly record struct Hint(HintKind Kind, NoticeKind? Notice = null)
    {
        internal static readonly Hint ModelMissing = new(HintKind.ModelMissing);
        internal static readonly Hint Preparing = new(HintKind.Preparing);
        internal static readonly Hint Draw = new(HintKind.Draw);
        internal static readonly Hint Finding = new(HintKind.Finding);
        internal static readonly Hint Correct = new(HintKind.Correct);
        internal static readonly Hint StillWrong = new(HintKind.StillWrong);
        internal static readonly Hint Refining = new(HintKind.Refining);
        internal static Hint FromNotice(NoticeKind notice) => new(HintKind.Notice, notice);
    }

    private enum SessionState { Closed, Opening, Ready, ModelMissing }

    private enum Stage
    {
        Idle,      // 没有要做的：还没有提示，或上一次没成，等用户的下一个动作
        Asking,    // 现在的提示还没有答案
        Coarse,    // 有选区，边缘还是粗的
        Settling,
        Refining,
        Refined,
        Writing
    }

    private sealed record Shown(int Ask, ObjectSelection? Selection);

    private sealed class Tool(ObjectMaskPhoto photo)
    {
        internal ObjectMaskPhoto Photo { get; } = photo;
        internal List<ObjectPrompt> Steps { get; } = [];
        internal Shown? Shown { get; set; }
        internal Stage Stage { get; set; } = Stage.Idle;
        internal bool Finishing { get; set; }
        internal bool Reopened { get; set; }  // 这个提示已经自动重开过一次会话
        internal bool Stalled { get; set; }   // 会话开不了，等用户的下一个动作再试
    }

    private Tool? tool;
    private SessionState session = SessionState.Closed;
    private ObjectMaskPhoto? sessionPhoto;
    private int opening;
    private int ask;
    private int? selecting;  // 正在跑的 select 是为哪个提示；它不中断，跑完再问最新的一个
    private bool suspended;

    /// <summary>工具关掉以后也留着，直到下一个动作：不支持、边缘没修细都要在工具关闭后还看得到。</summary>
    internal NoticeKind? Notice { get; private set; }

    // 给界面看

    internal bool IsOpen => tool != null;
    internal ObjectPrompt Prompt => tool is { Steps.Count: > 0 } ? tool.Steps[^1] : ObjectPrompt.Empty;
    internal ObjectSelection? Selection => tool?.Shown?.Selection;
    internal bool CanStepBack => tool is { Steps.Count: > 0 };
    internal bool IsFinishing => tool?.Finishing == true;
    /// <summary>现在的提示正在识别。</summary>
    internal bool IsFinding => tool?.Stage == Stage.Asking && session != SessionState.ModelMissing;
    /// <summary>现在的提示有蒙版，或还在识别。</summary>
    internal bool CanFinish =>
        tool is { Finishing: false } &&
        (IsFinding || (tool.Shown?.Ask == ask && tool.Shown?.Selection != null));

    /// <summary><paramref name="slow"/>：现在的提示已经识别了一会儿还没有结果。</summary>
    internal Hint? GetHint(bool slow)
    {
        if (tool == null) return Notice is { } closedNotice ? Hint.FromNotice(closedNotice) : null;
        if (session == SessionState.ModelMissing) return Hint.ModelMissing;
        if (tool.Finishing) return Hint.Refining;
        if (Notice is { } activeNotice) return Hint.FromNotice(activeNotice);
        if (IsFinding && slow) return Hint.Finding;
        if (tool.Shown?.Selection == null) return session == SessionState.Ready ? Hint.Draw : Hint.Preparing;
        // 从一个点开始时，第一个点不是修改。
        var current = Prompt;
        return current.Points.Count - (current.Box == null ? 1 : 0) >= 3 ? Hint.StillWrong : Hint.Correct;
    }

    // 用户的动作

    /// <summary><paramref name="hasRoom"/>：额度里还放得下一个物体。放不下就不打开，免得做完了才说存不下。</summary>
    internal IReadOnlyList<Effect> Open(ObjectMaskPhoto photo, bool hasRoom = true)
    {
        if (tool != null) return [];
        if (!hasRoom)
        {
            Notice = NoticeKind.StackFull;
            return [];
        }
        // 上一个物体留下的照片特征还能用，就不用重新看一遍。
        if (session != SessionState.Ready || !Equals(sessionPhoto, photo)) session = SessionState.Closed;
        ask += 1;
        Notice = null;
        tool = new Tool(photo);
        return Advance();
    }

    /// <summary>画框也是重新开始。</summary>
    internal IReadOnlyList<Effect> Draw(ObjectBox box)
    {
        if (box.StandardizeAndClamp() is not { } whole) return [];
        return Change(steps => steps.Add(new ObjectPrompt(whole)));
    }

    /// <summary><paramref name="hit"/>：点在屏幕上的哪个已有的点上。</summary>
    internal IReadOnlyList<Effect> Click(double x, double y, int? hit = null)
    {
        if (tool == null) return [];
        var current = Prompt;
        ObjectPrompt next;
        if (hit is { } index && index >= 0 && index < current.Points.Count)
        {
            var points = current.Points.ToList();
            points.RemoveAt(index);
            next = new ObjectPrompt(current.Box, points);
            if (next.IsEmpty) next = ObjectPrompt.Empty;
        }
        else if (current.IsEmpty || (tool.Shown?.Ask == ask && tool.Shown?.Selection == null))
        {
            next = new ObjectPrompt(null, [new ObjectPrompt.Point(x, y, true)]);
        }
        else if (current.Points.Count >= ObjectPrompt.MaxPoints)
        {
            Notice = NoticeKind.TooManyPoints;
            return [];
        }
        else
        {
            var points = current.Points.ToList();
            points.Add(new ObjectPrompt.Point(x, y, Selection?.Contains(x, y) != true));
            next = new ObjectPrompt(current.Box, points);
        }
        return Change(steps => steps.Add(next));
    }

    internal IReadOnlyList<Effect> StepBack()
    {
        if (!CanStepBack) return [];
        return Change(steps => steps.RemoveAt(steps.Count - 1));
    }

    internal IReadOnlyList<Effect> Finish()
    {
        if (!CanFinish || tool == null) return [];
        tool.Finishing = true;
        if (tool.Stage == Stage.Idle)  // 上一次修边缘没成
        {
            tool.Stage = Stage.Coarse;
            tool.Reopened = false;
            tool.Stalled = false;
        }
        if (Notice != NoticeKind.EdgesNotRefined) Notice = null;
        return Advance();
    }

    internal IReadOnlyList<Effect> Cancel()
    {
        if (tool == null) return [];
        EndTool();
        Notice = null;
        if (session != SessionState.Ready)
        {
            session = SessionState.Closed;
            return [Effect.Cancel, Effect.Close];
        }
        return [Effect.Cancel, Effect.Idle];
    }

    // 照片、窗口和模型的变化

    /// <summary>换照片、离开蒙版面板、进入 HDR 编辑、删除模型。</summary>
    internal IReadOnlyList<Effect> Leave()
    {
        if (tool == null && session == SessionState.Closed)
        {
            Notice = null;
            return [];
        }
        EndTool();
        Notice = null;
        session = SessionState.Closed;
        return [Effect.Cancel, Effect.Close];
    }

    internal IReadOnlyList<Effect> PhotoChanged(ObjectMaskPhoto photo)
    {
        if (tool == null || Equals(tool.Photo, photo)) return [];
        var lost = tool.Steps.Count > 0;
        EndTool();
        ask += 1;
        session = SessionState.Closed;
        tool = new Tool(photo);
        Notice = lost ? NoticeKind.PhotoChanged : null;
        return [Effect.Cancel, Effect.Close, .. Advance()];
    }

    internal IReadOnlyList<Effect> ModelInstalled()
    {
        if (session != SessionState.ModelMissing) return [];
        session = SessionState.Closed;
        return Advance();
    }

    /// <summary>退到后台、内存不足：步骤和选区留着，Resume 以后接着做。</summary>
    internal IReadOnlyList<Effect> Suspend()
    {
        if (suspended) return [];
        suspended = true;
        if (tool == null && session == SessionState.Closed) return [];
        selecting = null;
        // 换一个编号，中断前发出的请求就都作废。
        var current = tool?.Shown?.Ask == ask;
        ask += 1;
        if (current && tool?.Shown != null) tool.Shown = tool.Shown with { Ask = ask };
        if (tool != null)
        {
            if (tool.Stage is Stage.Settling or Stage.Refining) tool.Stage = Stage.Coarse;
            else if (tool.Stage == Stage.Writing) tool.Stage = Stage.Refined;
        }
        if (session == SessionState.Opening) session = SessionState.Closed;
        return [Effect.Cancel, session == SessionState.Ready ? Effect.Idle : Effect.Close];
    }

    internal IReadOnlyList<Effect> Resume()
    {
        suspended = false;
        return Advance();
    }

    // 结果

    internal IReadOnlyList<Effect> Opened(Ticket ticket, ObjectMaskFailure? failure)
    {
        if (ticket.Opening != opening || session != SessionState.Opening) return [];
        session = SessionState.Closed;
        if (failure == null)
        {
            session = SessionState.Ready;
            sessionPhoto = ticket.Photo;
        }
        else if (failure == ObjectMaskFailure.ModelMissing)
        {
            session = SessionState.ModelMissing;
            if (tool != null) tool.Finishing = false;
        }
        else
        {
            return Fail(failure.Value);
        }
        return Advance();
    }

    /// <summary>Selection 为 null 表示什么都没选中。</summary>
    internal IReadOnlyList<Effect> Selected(Ticket ticket, ObjectSelectResult result)
    {
        if (ticket.Opening != opening || selecting != ticket.Ask) return [];
        selecting = null;
        if (ticket.Ask != ask || tool?.Stage != Stage.Asking) return Advance();
        return Accept(result, Stage.Coarse);
    }

    internal IReadOnlyList<Effect> Settled(Ticket ticket)
    {
        if (!IsCurrent(ticket) || tool?.Stage != Stage.Settling) return [];
        tool.Stage = Stage.Refining;
        return [Effect.Refine(ticket, Prompt)];
    }

    internal IReadOnlyList<Effect> Refined(Ticket ticket, ObjectSelectResult result)
    {
        if (!IsCurrent(ticket) || tool?.Stage != Stage.Refining) return [];
        return Accept(result, Stage.Refined);
    }

    /// <summary><paramref name="photo"/> 是现在的照片。只有正好等着这一次写入时才返回 true。</summary>
    internal bool MayWrite(Ticket ticket, ObjectMaskPhoto photo) =>
        IsCurrent(ticket) && tool?.Stage == Stage.Writing && Equals(ticket.Photo, photo) && !suspended;

    internal IReadOnlyList<Effect> Written(Ticket ticket)
    {
        if (!IsCurrent(ticket) || tool?.Stage != Stage.Writing) return [];
        EndTool();
        return [Effect.Idle];
    }

    /// <summary>蒙版额度满了。选区留着，删掉别的蒙版后可以再按完成。</summary>
    internal IReadOnlyList<Effect> NotWritten(Ticket ticket)
    {
        if (!IsCurrent(ticket) || tool?.Stage != Stage.Writing) return [];
        tool.Stage = Stage.Refined;
        tool.Finishing = false;
        Notice = NoticeKind.StackFull;
        return [];
    }

    // 内部

    private Ticket? CurrentTicket => tool == null ? null : new Ticket(opening, ask, tool.Photo);

    private bool IsCurrent(Ticket ticket) => Nullable.Equals(ticket, CurrentTicket);

    private void EndTool()
    {
        tool = null;
        selecting = null;
    }

    private IReadOnlyList<Effect> Change(Action<List<ObjectPrompt>> edit)
    {
        if (tool == null) return [];
        var refining = tool.Stage == Stage.Refining;
        edit(tool.Steps);
        ask += 1;
        Notice = null;
        tool.Finishing = false;
        tool.Reopened = false;
        tool.Stalled = false;
        var empty = tool.Steps.Count == 0 || tool.Steps[^1].IsEmpty;
        tool.Stage = empty ? Stage.Idle : Stage.Asking;
        if (empty) tool.Shown = null;
        return refining ? [Effect.CancelRefine, .. Advance()] : Advance();
    }

    private IReadOnlyList<Effect> Accept(ObjectSelectResult result, Stage stage)
    {
        if (result.Failure is { } failure) return Fail(failure);
        if (result.Selection is { } selection)
        {
            if (tool != null)
            {
                tool.Shown = new Shown(ask, selection);
                tool.Stage = stage;
            }
            if (stage == Stage.Refined && !selection.HasFineEdge) Notice = NoticeKind.EdgesNotRefined;
        }
        else
        {
            if (tool != null)
            {
                tool.Shown = new Shown(ask, null);
                tool.Stage = Stage.Idle;
                tool.Finishing = false;
            }
            Notice = NoticeKind.NothingFound;
        }
        return Advance();
    }

    private IReadOnlyList<Effect> Fail(ObjectMaskFailure failure)
    {
        if (tool == null) return [];
        List<Effect> effects = [];
        if (failure is ObjectMaskFailure.Failed or ObjectMaskFailure.ModelMissing)
        {
            // 模型是打开以后才不见的，重开时再说。
            if (session == SessionState.Ready) effects.Add(Effect.Close);
            session = SessionState.Closed;
            if (!tool.Reopened)
            {
                tool.Reopened = true;
                tool.Stage = Prompt.IsEmpty ? Stage.Idle : tool.Shown?.Ask == ask ? Stage.Coarse : Stage.Asking;
                effects.AddRange(Advance());
                return effects;
            }
        }
        tool.Finishing = false;
        tool.Stage = Stage.Idle;
        tool.Stalled = session == SessionState.Closed;
        switch (failure)
        {
            case ObjectMaskFailure.Failed or ObjectMaskFailure.ModelMissing: Notice = NoticeKind.Failed; break;
            case ObjectMaskFailure.OutOfMemory: Notice = NoticeKind.OutOfMemory; break;
            case ObjectMaskFailure.DeviceMissing: Notice = NoticeKind.DeviceMissing; break;
            case ObjectMaskFailure.MaskTooLarge: Notice = NoticeKind.MaskTooLarge; break;
            case ObjectMaskFailure.Cancelled: break;
            case ObjectMaskFailure.Unsupported:
                EndTool();
                session = SessionState.Closed;
                Notice = NoticeKind.Unsupported;
                return [Effect.Close];
        }
        return effects;
    }

    /// <summary>决定下一步做什么。每次状态变化后都调用，所以不会有哪条路走到一半停下。</summary>
    private IReadOnlyList<Effect> Advance()
    {
        if (tool == null || suspended) return [];
        if (session == SessionState.Closed)
        {
            if (tool.Stalled) return [];
            opening += 1;
            session = SessionState.Opening;
            selecting = null;
            return CurrentTicket is { } openTicket ? [Effect.Open(openTicket)] : [];
        }
        if (session != SessionState.Ready || CurrentTicket is not { } ticket) return [];
        switch (tool.Stage, tool.Finishing)
        {
            case (Stage.Asking, _):
                if (selecting != null) return [];
                selecting = ask;
                return [Effect.Select(ticket, Prompt)];
            case (Stage.Coarse, false):
                tool.Stage = Stage.Settling;
                return [Effect.Settle(ticket)];
            case (Stage.Coarse, true) or (Stage.Settling, true):
                tool.Stage = Stage.Refining;
                return [Effect.Refine(ticket, Prompt)];
            case (Stage.Refined, true):
                if (tool.Shown?.Selection is not { } selection) return [];
                tool.Stage = Stage.Writing;
                return [Effect.Write(ticket, selection)];
            default:
                return [];
        }
    }
}
