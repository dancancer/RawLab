namespace RawLab.Windows;

internal sealed record AIDenoiseIdentity(OriginalIdentity Source,ProcessingIdentity Processing,int WhiteBalance,float Temperature,float Tint,int Backend,LensSettings Lens,string DeviceID="",bool HDRCamera=false,string Mode="fast",float RecipeStrength=1f,float RecipeTint=0f)
{
    internal static AIDenoiseIdentity Read(
        string path,
        Adjustments settings,
        int backend,
        string deviceID = "",
        OriginalIdentity? sourceIdentity = null)
    {
        var source = sourceIdentity ?? OriginalIdentity.Read(path);
        if (settings.IsHDREditing) return new(source,ProcessingIdentity.Legacy,0,0,0,backend,new(),deviceID,HDRCamera:true,Mode:settings.AIDenoiseMode);
        if (settings.IsOverlayRecipeActive)
        {
            var custom = !settings.CameraWhiteBalance;
            var overlayTint = (float)settings.RecipeOverlay!.Tint;
            var recipeStrength = overlayTint == 0f ? 1f : (float)Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
            return new(
                source,
                settings.Processing,
                custom ? 3 : 0,
                custom ? (float)settings[Parameter.Temperature] : 0f,
                custom ? (float)settings[Parameter.Tint] : 0f,
                backend,
                settings.Lens,
                deviceID,
                Mode: settings.AIDenoiseMode,
                RecipeStrength: recipeStrength,
                RecipeTint: overlayTint);
        }
        if (settings.IsLegacyMasterRecipeActive)
        {
            var custom = !settings.CameraWhiteBalance;
            var legacyTint = (float)settings[Parameter.Tint];
            var recipeStrength = legacyTint == 0f ? 1f : (float)Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
            return new(
                source,
                settings.Processing,
                custom || (legacyTint != 0f && recipeStrength != 0f) ? 3 : 0,
                custom ? (float)settings[Parameter.Temperature] : 0f,
                0f,
                backend,
                settings.Lens,
                deviceID,
                Mode: settings.AIDenoiseMode,
                RecipeStrength: recipeStrength,
                RecipeTint: legacyTint);
        }
        var request=settings.Request(path,null,0,null);
        var temperature=settings.CameraWhiteBalance ? 0 : request.Temperature;
        return new(source,settings.Processing,request.WbMode,temperature,request.Tint,backend,settings.Lens,deviceID,Mode:settings.AIDenoiseMode);
    }
}
internal enum AIDenoiseStatus { Idle,Running,Ready,Failed,Cancelled }
internal sealed record AIDenoiseState(AIDenoiseStatus Status,int Phase=0,ulong Done=0,ulong Total=0,string? Error=null,
    string? DiagnosticPath=null,bool DiagnosticSaveFailed=false)
{
    internal bool IsRunning=>Status==AIDenoiseStatus.Running;
}
internal sealed class AIPreparation : IDisposable
{
    private readonly CancellationTokenSource cancellation=new();
    private readonly Action<int,ulong,ulong> progress;
    internal AIPreparation(Action<int,ulong,ulong> progress)=>this.progress=progress;
    internal CancellationToken Token=>cancellation.Token;
    internal bool IsCancelled=>cancellation.IsCancellationRequested;
    internal void Cancel()=>cancellation.Cancel();
    internal bool Report(int phase,ulong done,ulong total)
    {
        if(IsCancelled)return false;
        progress(phase,done,total);return !IsCancelled;
    }
    public void Dispose()=>cancellation.Dispose();
}

internal sealed class AIDenoiseJob
{
    private static readonly SemaphoreSlim queue=new(1,1);
    private readonly object gate=new();
    private readonly Action<AIDenoiseIdentity,Adjustments,AIPreparation> prepare;
    private readonly Func<Exception,AIDenoiseIdentity,string?>? captureFailure;
    private AIPreparation? preparation;
    private long generation;
    private AIDenoiseState state=new(AIDenoiseStatus.Idle);
    private AIDenoiseIdentity? identity;
    private Task completion=Task.CompletedTask;
    internal AIDenoiseState State { get { lock(gate)return state; } }
    internal AIDenoiseIdentity? Identity { get { lock(gate)return identity; } }
    internal Task Completion { get { lock(gate)return completion; } }
    internal event Action? Changed;
    internal AIDenoiseJob(Action<AIDenoiseIdentity,Adjustments,AIPreparation> prepare,
        Func<Exception,AIDenoiseIdentity,string?>? captureFailure=null)
    {this.prepare=prepare;this.captureFailure=captureFailure;}
    internal Task<bool> StartAsync(AIDenoiseIdentity next,Adjustments settings)
    {
        long revision;AIPreparation progress;
        lock(gate) {
            preparation?.Cancel();revision=++generation;identity=next;state=new(AIDenoiseStatus.Running,1,0,1);
            preparation=progress=new((phase,done,total)=>{
                lock(gate) {
                    if(revision!=generation || !state.IsRunning)return;
                    state=new(AIDenoiseStatus.Running,phase,done,total);
                }
                Changed?.Invoke();
            });
        }
        var work=RunAsync(revision,next,settings.Clone(),progress);
        Task tracked;
        lock(gate) {
            tracked=completion.IsCompleted ? work : Task.WhenAll(completion,work);
            completion=tracked;
        }
        Changed?.Invoke();
        _ = tracked.ContinueWith(_=>Changed?.Invoke(),TaskScheduler.Default);
        return work;
    }
    private async Task<bool> RunAsync(long revision,AIDenoiseIdentity current,Adjustments settings,AIPreparation progress)
    {
        var entered=false;Exception? failure=null;
        try {
            await queue.WaitAsync(progress.Token);entered=true;
            await Task.Run(()=>prepare(current,settings,progress),progress.Token);
        } catch(Exception error) { failure=error; }
        finally { if(entered)queue.Release(); }
        string? diagnostic=null;
        if(failure!=null && failure is not OperationCanceledException && !progress.IsCancelled) {
            try {diagnostic=captureFailure?.Invoke(failure,current) ?? AIDiagnosticStore.ReportPath(failure);}
            catch { }
        }
        bool success;
        lock(gate) {
            if(revision!=generation) { progress.Dispose();return false; }
            success=failure==null && !progress.IsCancelled;
            state=success ? new(AIDenoiseStatus.Ready) :
                progress.IsCancelled || failure is OperationCanceledException ? new(AIDenoiseStatus.Cancelled) :
                new(AIDenoiseStatus.Failed,Error:failure!.Message,DiagnosticPath:diagnostic,
                    DiagnosticSaveFailed:AIDiagnosticStore.SaveFailed(failure));
            preparation=null;progress.Dispose();
        }
        Changed?.Invoke();return success;
    }
    internal void Cancel()
    {
        lock(gate) {
            if(!state.IsRunning)return;
            ++generation;preparation?.Cancel();preparation=null;state=new(AIDenoiseStatus.Cancelled);
        }
        Changed?.Invoke();
    }
    internal void Reset()
    {
        lock(gate) {
            ++generation;preparation?.Cancel();preparation=null;identity=null;state=new(AIDenoiseStatus.Idle);
        }
        Changed?.Invoke();
    }
    internal void Fail(string message,string? diagnosticPath=null,bool diagnosticSaveFailed=false)
    {
        lock(gate) {
            ++generation;preparation?.Cancel();preparation=null;
            state=new(AIDenoiseStatus.Failed,Error:message,DiagnosticPath:diagnosticPath,DiagnosticSaveFailed:diagnosticSaveFailed);
        }
        Changed?.Invoke();
    }
}
