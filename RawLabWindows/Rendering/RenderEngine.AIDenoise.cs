using System.IO;
using System.Runtime.InteropServices;

namespace RawLab.Windows;
internal sealed class AINotReadyException(string message) : InvalidOperationException(message);
internal sealed class AIDenoiseException(string message) : InvalidOperationException(message);
internal sealed partial class RenderEngine
{
    private readonly string? aiModelDirectory;
    private readonly string aiCacheDirectory;
    internal string? CurrentAIModelDirectory => aiModelDirectory;
    internal string CurrentAIDeviceID => aiDeviceID;
    private readonly int? aiBackendOverride;
    private string aiDeviceID,aiOperation="unknown";
    private string? aiInputPath,aiNativeDetails;
    private int? aiNativeStatus;
    private bool aiNativeOperationStarted;
    private readonly AIDiagnosticStore aiDiagnosticStore;
    private static readonly object aiDevicesGate=new();
    private static AIDeviceInventory? aiDevices;
    internal static Func<bool> AIAvailableProvider { get; set; } = () => Native.sony2fuji_ai_available()!=0;
    internal static Func<string, bool> AIDeviceAvailableProvider { get; set; } = id => GetAIDevices().IsAvailable(id);
    internal static bool AIAvailable=>AIAvailableProvider();
    internal static bool AIHardwareAvailable=>AIDeviceAvailableProvider("");
    internal static AIDeviceInventory GetAIDevices(bool refresh=false)
    {
        lock(aiDevicesGate) {
            if(!refresh && aiDevices!=null)return aiDevices;
            try{return aiDevices=AIDeviceInventory.Parse(Marshal.PtrToStringUTF8(Native.sony2fuji_ai_get_devices()) ?? "{}");}
            catch(Exception error) when(error is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException)
            {return aiDevices=AIDeviceInventory.Unavailable(error.Message);}
        }
    }
    internal void SetAIDevice(string deviceID)=>aiDeviceID=deviceID;
    private void BeginAIOperation(string operation,string path)
    {aiOperation=operation;aiInputPath=path;aiNativeDetails=null;aiNativeStatus=null;aiNativeOperationStarted=false;}
    private void CaptureAIFailure(Exception error)
    {
        string? diagnostics=null;
        try{if(aiNativeOperationStarted)diagnostics=Marshal.PtrToStringUTF8(Native.sony2fuji_session_get_ai_diagnostics(session));}catch(Exception){ }
        aiDiagnosticStore.Capture(error,new(aiOperation,aiDeviceID,aiBackendOverride ?? AIBackendForGpuMode(gpuMode),
            aiInputPath,aiNativeStatus,aiNativeDetails,diagnostics,GetAIDevices(true).JSON,aiModelDirectory,aiCacheDirectory));
    }
    internal static string BundledAIModel=>AIModelPackageStore.BundledModelDirectory;
    internal static bool AIModelDownloadSupported=>AIAvailable && AIHardwareAvailable && AIModelPackageStore.BundledDescriptor!=null;
    internal static AIModelDirectorySource? ResolveAIModelSource(AppPaths? appPaths=null,AIModelPackageStore? store=null)=>
        (store ?? AIModelPackageStore.CreateForAppPaths(appPaths)).ResolveModelDirectory(AIModelPackageStore.ResolvedOverrideDirectory,BundledAIModel);
    internal static string? ResolveAIModelDirectory(AppPaths? appPaths=null,AIModelPackageStore? store=null)=>
        ResolveAIModelSource(appPaths,store)?.DirectoryPath;
    internal static bool HasAIModel(AppPaths? appPaths=null,AIModelPackageStore? store=null)=>
        ResolveAIModelDirectory(appPaths,store)!=null;
    internal static int AIBackendForGpuMode(int mode)=>mode==2 ? 3 : 2;
    internal string LastAIBackend=>Marshal.PtrToStringUTF8(Native.sony2fuji_session_get_ai_backend(session)) ?? "";
    internal static void ValidateAIInput(string path)=>ValidateAIInput(path,"");
    internal static void ValidateAIInput(string path,string deviceID,X3fMode x3fMode=X3fMode.Legacy,AppPaths? appPaths=null,AIModelPackageStore? modelStore=null)
    {
        if(PhotoInput.IsX3f(path) && x3fMode==X3fMode.Normal)
            throw new AIDenoiseException(Loc.Text("此 X3F 显影模式不支持 AI 降噪。"));
        if(!PhotoInput.IsRaw(path))throw new AIDenoiseException(Loc.Text("AI 降噪仅支持 RAW 照片。"));
        if(!AIAvailable)throw new AIDenoiseException(Loc.Text("此构建未安装 AI 降噪模型。"));
        if(!AIHardwareAvailable)throw new AIDenoiseException(Loc.Text("AI 降噪需要支持 DirectML 的 D3D12 硬件显卡。"));
        if(ResolveAIModelDirectory(appPaths,modelStore)==null)
            throw new AIDenoiseException(Loc.Text(AIModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"));
        if(!GetAIDevices().IsAvailable(deviceID))throw new AIDenoiseException(Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。"));
    }
    private void ConfigureAI(bool enabled)
    {
        if(enabled) {
            if(!AIAvailable)
                throw new AIDenoiseException(Loc.Text("此构建未安装 AI 降噪模型。"));
            if(!AIHardwareAvailable)
                throw new AIDenoiseException(Loc.Text("AI 降噪需要支持 DirectML 的 D3D12 硬件显卡。"));
            if(string.IsNullOrEmpty(aiModelDirectory) || !File.Exists(Path.Combine(aiModelDirectory,"manifest.json")))
                throw new AIDenoiseException(Loc.Text(AIModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"));
        }
        var config=new Native.AIConfig {Version=1,StructSize=(uint)Marshal.SizeOf<Native.AIConfig>(),
            Enabled=enabled ? 1 : 0,Backend=aiBackendOverride ?? AIBackendForGpuMode(gpuMode),
            ModelDirectory=aiModelDirectory ?? "",CacheDirectory=aiCacheDirectory};
        CheckAI(Native.sony2fuji_session_set_ai_denoise(session,ref config));
        if(enabled)CheckAI(Native.sony2fuji_session_set_ai_device(session,aiDeviceID));
    }
    private void CheckAI(int status)
    {
        if(status==0)return;
        if(status==7)throw new OperationCanceledException(Loc.Text("AI 降噪已取消。"));
        var detail=Marshal.PtrToStringUTF8(Native.sony2fuji_session_get_ai_error(session)) ?? "";
        aiNativeStatus=status;aiNativeDetails=detail;
        if(detail.StartsWith("DirectML requires a hardware D3D12 adapter",StringComparison.Ordinal) ||
            detail.StartsWith("This build has no DirectML backend",StringComparison.Ordinal))
            throw new AIDenoiseException(Loc.Text("AI 降噪需要支持 DirectML 的 D3D12 硬件显卡。"));
        if(status==8)throw new AINotReadyException(Loc.Text("请先完成此照片的 AI 降噪，再预览或导出。")+"\n"+detail);
        if(detail.StartsWith("The selected AI GPU",StringComparison.Ordinal))
            throw new AIDenoiseException(Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。"));
        if(detail.Contains("887A0001",StringComparison.OrdinalIgnoreCase))
            throw new AIDenoiseException(Loc.Text("AI 显卡执行失败，请更换 AI 显卡或导出诊断包。")+" (0x887A0001)");
        if(detail.Length==0){aiNativeDetails=Native.GetProcessingError(session) ?? "";Native.Check(status, session);}
        throw new AIDenoiseException(Loc.Format("AI 降噪失败：{0}",detail));
    }
    internal void PrepareAI(string path,Adjustments settings,AIPreparation progress)
    {
        BeginAIOperation("prepare",path);
        try{PrepareAICore(path,settings,progress);}
        catch(Exception error) when(error is not OperationCanceledException && error is not AINotReadyException)
        {CaptureAIFailure(error);throw;}
    }
    private void PrepareAICore(string path,Adjustments settings,AIPreparation progress)
    {
        progress.Token.ThrowIfCancellationRequested();
        Native.RenderOptions options = default;
        string? editStateJson = null;
        if (!settings.IsHDREditing)
        {
            if(Native.sony2fuji_is_normal_x3f(path,settings.X3fMode)!=0)throw new AIDenoiseException(Loc.Text("此 X3F 显影模式不支持 AI 降噪。"));
            if(!PhotoInput.IsRaw(path))throw new InvalidOperationException(Loc.Text("AI 降噪仅支持 RAW 照片。"));
            var prepared = PrepareRecipe(path, settings);
            settings = prepared.Settings;
            EnsureInput(path);
            options = BuildRenderOptions(path, 0, null, null, false, false);
            SetInput(ref options, path);
            var (aiInputProfilePath, aiIncludeInputProfile) = ResolveInputProfile(path, settings, isExport: false, outputPath: null, out _);
            editStateJson = CanonicalEditRecipe.EncodeState(settings, PhotoInput.IsRaster(path), includeDenoise: false, inputProfilePath: aiInputProfilePath, includeInputProfile: aiIncludeInputProfile);
        }
        ConfigureAI(true);
        Exception? callbackError=null;
        Native.AIProgress callback=(_,phase,done,total)=>{
            try { return progress.Report(phase,done,total) ? 1 : 0; }
            catch(Exception error) { callbackError=error;return 0; }
        };
        int status;
        HDRSourceException? hdrOomFailure = null;
        try
        {
            aiNativeOperationStarted=true;
            if (settings.IsHDREditing)
            {
                ApplyProcessingOnly(settings.Processing, settings.AIDenoiseMode);
                var diagnostic=HDRNative.Diagnostic();
                status=Native.sony2fuji_hdr_prepare_camera_raw_ai(session,path,callback,IntPtr.Zero,ref diagnostic);
                if (status==Native.StatusOutOfMemory && diagnostic.Reason==HDRNative.ReasonOutOfMemory)
                    hdrOomFailure=HDRNative.CreateException(status,diagnostic);
            }
            else
            {
                commitTracker.Invalidate();
                status = Native.sony2fuji_session_prepare_ai_json(session, ref options, editStateJson, callback, IntPtr.Zero);
            }
        }
        finally { GC.KeepAlive(callback); }
        if(callbackError!=null)throw callbackError;
        if(hdrOomFailure!=null)throw hdrOomFailure;
        CheckAI(status);progress.Token.ThrowIfCancellationRequested();
    }

    private HDRSourceLease AcquireHDRSource(string path,HDRSourceInfo info,bool final,uint edge,Adjustments settings,bool deferSdr=false)
    {
        var camera = settings.IsHDREditing ? settings.HDR!.CameraDevelopment : null;
        var effectiveCs = info.IsCameraRaw && !info.IsProRAW && ProcessingIdentity.HasRawFrontEndV4(info.CameraProcessingVersion)
            ? settings.CaptureSharpening
            : CaptureSharpeningSettings.Default;
        if (!settings.IsHDREditing || !settings.HDRCameraAIEnabled)
            return HDRSourceCache.Acquire(path,info,final,edge,session,camera,lensDatabase,
                temporaryRoot:appPaths.HdrCacheDirectory,cameraProfileDirectory:appPaths.HdrCameraProfilesDirectory,
                commitTracker:commitTracker,rawDetail:effectiveCs.Enabled,deferSdr:deferSdr,captureSharpening:effectiveCs);
        if (!PhotoInput.IsHDRCameraAICandidate(info))
            throw new AIDenoiseException(Loc.Text("此照片或构建尚不能使用 AI 降噪。"));
        if (info.IsCameraRaw && !info.IsProRAW) ApplyProcessingOnly(settings.Processing, settings.AIDenoiseMode);
        ConfigureAI(true);
        aiNativeOperationStarted=true;
        var diagnostic=HDRNative.Diagnostic();
        var key=new byte[65];
        var keyStatus=Native.sony2fuji_hdr_camera_ai_key(session,path,key,(uint)key.Length,ref diagnostic);
        if (keyStatus==Native.StatusOutOfMemory && diagnostic.Reason==HDRNative.ReasonOutOfMemory)
            throw HDRNative.CreateException(keyStatus,diagnostic);
        CheckAI(keyStatus);
        try
        {
            return HDRSourceCache.Acquire(path,info,final,edge,session,camera,lensDatabase,
                System.Text.Encoding.ASCII.GetString(key,0,64),appPaths.HdrCacheDirectory,appPaths.HdrCameraProfilesDirectory,
                commitTracker:commitTracker,rawDetail:effectiveCs.Enabled,deferSdr:deferSdr,captureSharpening:effectiveCs);
        }
        catch (HDRSourceException error) when (error.Status==8 || error.Reason==HDRNative.ReasonCameraAI)
        {
            CheckAI(error.Status);
            throw;
        }
    }
}
