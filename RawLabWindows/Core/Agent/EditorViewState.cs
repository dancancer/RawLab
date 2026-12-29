namespace RawLab.Windows;

internal static class NeutralReference
{
    internal static bool Matches(NeutralReferenceKey? reference,OriginalIdentity? source,ProcessingIdentity processing,GeometrySettings geometry,LensSettings lens,int edge=640,bool hdr=false,X3fMode x3fMode=X3fMode.Normal,HDRCameraDevelopmentSettings? hdrCamera=null,bool rawDetail=true,CameraInputProfileSettings? inputProfile=null,CaptureSharpeningSettings? captureSharpening=null,int exposureMode=3,DenoiseSettings? waveletDenoise=null)=>
        reference!=null && source!=null && reference.Source.SameFile(source) && reference.Processing==processing &&
        CaptureSharpeningSettings.ResolveEffective(reference.RawDetail, reference.CaptureSharpening) == CaptureSharpeningSettings.ResolveEffective(rawDetail, captureSharpening) &&
        (reference.WaveletDenoise ?? DenoiseSettings.LegacyDefault) == (waveletDenoise ?? DenoiseSettings.LegacyDefault) &&
        reference.InputProfile==inputProfile && reference.ExposureMode==exposureMode && reference.Geometry==geometry && reference.Lens==lens && reference.Edge==edge && reference.HDR==hdr && reference.X3fMode==x3fMode && reference.HDRCamera==hdrCamera;
    internal static int ResolveNeutralExposureMode(string? path, Adjustments committed) =>
        path != null && PhotoInput.IsRaster(path) ? 2 : committed.ExposureMode == 1 ? 1 : 3;
    internal static HDRCameraDevelopmentSettings? HDRCameraSettings(HDRSettings? settings)
    {
        var camera = settings?.CameraSettings;
        return camera == null ? null : new(LensDistortion:camera.LensDistortion,LensTca:camera.LensTca,LensVignetting:camera.LensVignetting,
            LensAutoCrop:camera.LensAutoCrop,LensProfile:camera.LensProfile);
    }
    internal static CaptureSharpeningSettings ResolveNeutralCaptureSharpening(
        string? path,
        Adjustments committed,
        CaptureSharpeningSettings? baselineCaptureSharpening = null)
    {
        if (path == null || PhotoInput.IsRaster(path) || PhotoInput.IsX3f(path) || !committed.Processing.SupportsRawFrontEndV4)
            return CaptureSharpeningSettings.Default;
        if (baselineCaptureSharpening is { } baseline)
            return baseline;
        return EditorAdjustmentRules.IsCaptureSharpeningBaseline(committed.CaptureSharpening)
            ? committed.CaptureSharpening
            : CaptureSharpeningSettings.AutoDefault;
    }

    internal static DenoiseSettings ResolveNeutralWaveletDenoise(
        string? path,
        Adjustments committed,
        DenoiseSettings? baselineWaveletDenoise = null)
    {
        if (path == null || !PhotoInput.IsRaw(path) || PhotoInput.IsX3f(path) || committed.IsHDREditing)
            return DenoiseSettings.LegacyDefault;
        if (baselineWaveletDenoise is { } baseline)
            return baseline;
        return DenoiseSettings.ResolveOpenBaseline(path, isHdrEditing: false, committed.Denoise);
    }

    internal static Adjustments Settings(string path,Adjustments committed,CaptureSharpeningSettings? baselineCaptureSharpening=null,DenoiseSettings? baselineWaveletDenoise=null)
    {
        var neutralCs = ResolveNeutralCaptureSharpening(path, committed, baselineCaptureSharpening);
        var neutralWavelet = ResolveNeutralWaveletDenoise(path, committed, baselineWaveletDenoise);
        var result = PhotoInput.PrepareInputSettings(path, new Adjustments { ExposureMode = ResolveNeutralExposureMode(path, committed), Denoise = neutralWavelet, Lens = committed.Lens, Processing = committed.Processing, CaptureSharpening = neutralCs, InputProfile = committed.InputProfile, X3fMode = committed.X3fMode });
        if (committed.HDR is { } hdr)
        {
            result.HDR = hdr.Reset() with { Mode = hdr.Mode,
                CameraDevelopment = hdr.CameraDevelopment == null ? null : HDRCameraSettings(hdr) };
            result.ProRAWDecodeVersion = committed.ProRAWDecodeVersion;
        }
        result.Geometry = committed.Geometry;
        return result;
    }
}

internal enum ComparisonMode { SideBySide,Wipe }

internal enum ReferenceSourceKindType { FolderPhoto, ExternalImage, Snapshot }

internal sealed record ReferenceSourceKind(
    ReferenceSourceKindType Kind,
    string? Path = null,
    string? SnapshotId = null,
    string? SnapshotName = null)
{
    internal static ReferenceSourceKind FolderPhoto(string path) => new(ReferenceSourceKindType.FolderPhoto, Path: path);
    internal static ReferenceSourceKind ExternalImage(string path) => new(ReferenceSourceKindType.ExternalImage, Path: path);
    internal static ReferenceSourceKind Snapshot(string id, string name) => new(ReferenceSourceKindType.Snapshot, SnapshotId: id, SnapshotName: name);
}

internal sealed class EditorViewState
{
    internal bool Enabled { get; private set; }
    internal ComparisonMode PreferredMode { get; private set; }=ComparisonMode.SideBySide;
    internal bool HoldingBefore { get; private set; }
    internal bool PhotoMargin { get; set; }
    internal ReferenceSourceKind? ReferenceSource { get; private set; }
    internal bool IsReferenceActive => Enabled && ReferenceSource != null;
    internal bool NeedsReference=>Enabled && ReferenceSource == null || HoldingBefore;
    internal void Toggle(){Enabled=!Enabled;HoldingBefore=false;if(!Enabled)ReferenceSource=null;}
    internal void Select(ComparisonMode mode){PreferredMode=mode;Enabled=true;HoldingBefore=false;}
    internal void SelectBeforeAfter(ComparisonMode? mode = null){ReferenceSource=null;if(mode is { } m)PreferredMode=m;Enabled=true;HoldingBefore=false;}
    internal void SelectReference(ReferenceSourceKind source,ComparisonMode? mode = null){ReferenceSource=source ?? throw new ArgumentNullException(nameof(source));if(mode is { } m)PreferredMode=m;Enabled=true;HoldingBefore=false;}
    internal void ClearReference(){ReferenceSource=null;}
    internal void SetEnabled(bool value){Enabled=value;HoldingBefore=false;if(!value)ReferenceSource=null;}
    internal bool BeginHold(bool draft){if(Enabled || draft)return false;HoldingBefore=true;return true;}
    internal void EndHold()=>HoldingBefore=false;
    internal void SourceChanged(){Enabled=false;HoldingBefore=false;ReferenceSource=null;}
}

internal readonly record struct ViewRectangle(double X,double Y,double Width,double Height);
internal static class PhotoViewProjection
{
    internal static ViewRectangle Project(double areaWidth,double areaHeight,double sourceWidth,double sourceHeight,
        double zoom,double focusX,double focusY,double margin=0,double pixelScaleX=0,double pixelScaleY=0)
    {
        if(sourceWidth<=0 || sourceHeight<=0 || areaWidth<=0 || areaHeight<=0)return default;
        margin=Math.Min(margin,Math.Max(0,Math.Min(areaWidth,areaHeight)/2-1));
        var fit=Math.Min((areaWidth-2*margin)/sourceWidth,(areaHeight-2*margin)/sourceHeight);
        var width=sourceWidth*(pixelScaleX>0 ? pixelScaleX : fit)*zoom;
        var height=sourceHeight*(pixelScaleY>0 ? pixelScaleY : fit)*zoom;
        return new(areaWidth/2-focusX*width,areaHeight/2-focusY*height,width,height);
    }
    internal static double ZoomFocus(double focus,double anchorNormalized,double oldZoom,double newZoom)
    {
        if(!double.IsFinite(focus) || !double.IsFinite(anchorNormalized) || !double.IsFinite(oldZoom) || !double.IsFinite(newZoom) || oldZoom<=0 || newZoom<=0)
            return focus;
        var clamped=Math.Clamp(anchorNormalized,0,1);
        var ratio=oldZoom/newZoom;
        return Math.Clamp(clamped-(clamped-focus)*ratio,0,1);
    }
    internal static double ZoomOutFocus(double focus,double oldEffectiveZoom,double newEffectiveZoom)
    {
        if(!double.IsFinite(focus) || !double.IsFinite(oldEffectiveZoom) || !double.IsFinite(newEffectiveZoom) ||
            oldEffectiveZoom<=0 || newEffectiveZoom<=0 || newEffectiveZoom>=oldEffectiveZoom)
            return focus;
        if(newEffectiveZoom<=1)return .5;
        var keep=(1-1/newEffectiveZoom)/(1-1/oldEffectiveZoom);
        return .5+(focus-.5)*keep;
    }
    internal static double ClampFocus(double focus,double areaLength,double projectedLength)
    {
        if(!double.IsFinite(focus))return .5;
        if(!double.IsFinite(areaLength) || !double.IsFinite(projectedLength) || areaLength<=0 || projectedLength<=0)
            return Math.Clamp(focus,0,1);
        if(projectedLength<=areaLength)return .5;
        var minFocus=areaLength/(2*projectedLength);
        return Math.Clamp(focus,minFocus,1-minFocus);
    }
}

internal sealed record NeutralReferenceKey(OriginalIdentity Source,bool Raster,ProcessingIdentity Processing,
    GeometrySettings Geometry,LensSettings Lens,int Edge,bool HDR=false,X3fMode X3fMode=X3fMode.Normal,HDRCameraDevelopmentSettings? HDRCamera=null,bool RawDetail=true,CameraInputProfileSettings? InputProfile=null,CaptureSharpeningSettings? CaptureSharpening=null,int ExposureMode=3,DenoiseSettings? WaveletDenoise=null);
