namespace RawLab.Windows;

internal static partial class ParamsBinaryTlv
{
    internal static void AppendHdrCamDevCaptureSharpening(
        FrameBuilder fb,
        bool rawDetail,
        CaptureSharpeningSettings? configured)
    {
        var effective = CaptureSharpeningSettings.ResolveEffective(rawDetail, configured);
        effective.Validate();
        if (effective.IsLegacyV4Default) return;
        if (effective.IsLegacyV4SimpleOff)
        {
            fb.AddU32(Tag.HdrCamDevRawDetail, 0u);
            return;
        }
        fb.AddU32(Tag.HdrCamDevCaptureSharpeningFlags, effective.EncodeFlags());
        fb.AddF32(Tag.HdrCamDevCaptureSharpeningRadius, NormalizeZero((float)effective.Radius));
        fb.AddF32(Tag.HdrCamDevCaptureSharpeningThreshold, NormalizeZero((float)effective.Threshold));
        fb.AddU32(Tag.HdrCamDevCaptureSharpeningIterations, checked((uint)effective.Iterations));
        fb.AddF32(Tag.HdrCamDevCaptureSharpeningCornerBoost, NormalizeZero((float)effective.CornerBoost));
    }

    private static float NormalizeZero(float value) => value == 0.0f ? 0.0f : value;

    internal sealed partial record SdrSnapshot
    {
        internal CaptureSharpeningSettings EffectiveCaptureSharpening =>
            !RasterInput && ProcessingIdentity.HasRawFrontEndV4((int)ProcessingVersion)
                ? CaptureSharpeningSettings.ResolveEffective(RawDetail != 0u, CaptureSharpening)
                : CaptureSharpeningSettings.Default;

        internal bool UsesCaptureSharpeningV2 =>
            !RasterInput && ProcessingIdentity.HasRawFrontEndV4((int)ProcessingVersion) && EffectiveCaptureSharpening.RequiresSchemaV27;

        private static CaptureSharpeningSettings ResolveSdrCaptureSharpening(
            Adjustments settings,
            bool isRaster,
            uint processingVersion)
        {
            if (isRaster || !ProcessingIdentity.HasRawFrontEndV4((int)processingVersion))
                return CaptureSharpeningSettings.Default;
            var effective = CaptureSharpeningSettings.ResolveEffective(settings.RawDetail, settings.CaptureSharpening);
            effective.Validate();
            return effective;
        }

        private bool CanPatchCaptureSharpeningFrom(SdrSnapshot prev) =>
            !(prev.UsesCaptureSharpeningV2 && !UsesCaptureSharpeningV2);

        private void AppendFullCaptureSharpening(FrameBuilder fb)
        {
            var effective = EffectiveCaptureSharpening;
            if (effective.IsLegacyV4Default) return;
            if (effective.IsLegacyV4SimpleOff)
            {
                fb.AddU32(Tag.RawDetail, 0u);
                return;
            }
            fb.AddU32(Tag.CaptureSharpeningFlags, effective.EncodeFlags());
            fb.AddF32(Tag.CaptureSharpeningRadius, NormalizeZero((float)effective.Radius));
            fb.AddF32(Tag.CaptureSharpeningThreshold, NormalizeZero((float)effective.Threshold));
            fb.AddU32(Tag.CaptureSharpeningIterations, checked((uint)effective.Iterations));
            fb.AddF32(Tag.CaptureSharpeningCornerBoost, NormalizeZero((float)effective.CornerBoost));
        }

        private void AppendCaptureSharpeningPatch(FrameBuilder fb, SdrSnapshot prev)
        {
            var cur = EffectiveCaptureSharpening;
            var old = prev.EffectiveCaptureSharpening;
            if (!UsesCaptureSharpeningV2 && !prev.UsesCaptureSharpeningV2)
            {
                if (RawDetail != prev.RawDetail)
                    fb.AddU32(Tag.RawDetail, RawDetail);
                return;
            }
            if (!prev.UsesCaptureSharpeningV2)
            {
                fb.AddU32(Tag.CaptureSharpeningFlags, cur.EncodeFlags());
                fb.AddF32(Tag.CaptureSharpeningRadius, NormalizeZero((float)cur.Radius));
                fb.AddF32(Tag.CaptureSharpeningThreshold, NormalizeZero((float)cur.Threshold));
                fb.AddU32(Tag.CaptureSharpeningIterations, checked((uint)cur.Iterations));
                fb.AddF32(Tag.CaptureSharpeningCornerBoost, NormalizeZero((float)cur.CornerBoost));
                return;
            }
            var curFlags = cur.EncodeFlags();
            if (curFlags != old.EncodeFlags())
                fb.AddU32(Tag.CaptureSharpeningFlags, curFlags);
            var curRadius = NormalizeZero((float)cur.Radius);
            if (curRadius != NormalizeZero((float)old.Radius))
                fb.AddF32(Tag.CaptureSharpeningRadius, curRadius);
            var curThreshold = NormalizeZero((float)cur.Threshold);
            if (curThreshold != NormalizeZero((float)old.Threshold))
                fb.AddF32(Tag.CaptureSharpeningThreshold, curThreshold);
            if (cur.Iterations != old.Iterations)
                fb.AddU32(Tag.CaptureSharpeningIterations, checked((uint)cur.Iterations));
            var curBoost = NormalizeZero((float)cur.CornerBoost);
            if (curBoost != NormalizeZero((float)old.CornerBoost))
                fb.AddF32(Tag.CaptureSharpeningCornerBoost, curBoost);
        }
    }
}
