namespace RawLab.Windows;

public sealed record DenoiseSettings(bool Enabled=false,double Luma=0,double Chroma=46,double Coarse=50)
{
    public static DenoiseSettings Detail => new(true);
    public static DenoiseSettings Clean => new(true,10,72,100);
    public static DenoiseSettings LegacyDefault => new();
    public static DenoiseSettings NewRawDefault(bool? waveletAvailable = null)
    {
        var available = waveletAvailable ?? Native.WaveletDenoiseAvailable();
        if (!available) return LegacyDefault;
        return new(
            AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultEnabled,
            AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultLuma,
            AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultChroma,
            AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultCoarse);
    }
    public static DenoiseSettings InitialForNewPhoto(string? path, bool isHdrEditing = false, bool? waveletAvailable = null) =>
        path != null && PhotoInput.IsRaw(path) && !PhotoInput.IsX3f(path) && !isHdrEditing
            ? NewRawDefault(waveletAvailable)
            : LegacyDefault;
    public static DenoiseSettings ResolveOpenBaseline(string? path, bool isHdrEditing, DenoiseSettings? restored, bool? waveletAvailable = null)
    {
        if (path == null || !PhotoInput.IsRaw(path) || PhotoInput.IsX3f(path) || isHdrEditing)
            return LegacyDefault;
        if (restored != null && restored == LegacyDefault)
            return LegacyDefault;
        return NewRawDefault(waveletAvailable);
    }
    public int Preset => (this with {Enabled=true})==Detail ? 0 : (this with {Enabled=true})==Clean ? 1 : 2;
    internal Native.WaveletConfig NativeConfig()
    {
        if(!double.IsFinite(Luma) || Luma < AdjustmentFieldSpec.SubFields.WaveletDenoise.LumaMin || Luma > AdjustmentFieldSpec.SubFields.WaveletDenoise.LumaMax ||
           !double.IsFinite(Chroma) || Chroma < AdjustmentFieldSpec.SubFields.WaveletDenoise.ChromaMin || Chroma > AdjustmentFieldSpec.SubFields.WaveletDenoise.ChromaMax ||
           !double.IsFinite(Coarse) || Coarse < AdjustmentFieldSpec.SubFields.WaveletDenoise.CoarseMin || Coarse > AdjustmentFieldSpec.SubFields.WaveletDenoise.CoarseMax)
            throw new ArgumentOutOfRangeException(nameof(Luma),"Denoise strengths must be finite and between 0 and 100.");
        return new(){Version=1,StructSize=24,Enabled=Enabled ? 1 : 0,Luma=(float)Luma,Chroma=(float)Chroma,Coarse=(float)Coarse};
    }
}
