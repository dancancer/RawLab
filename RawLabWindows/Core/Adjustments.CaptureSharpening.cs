using System.IO;

namespace RawLab.Windows;

public sealed partial class Adjustments
{
    private void SetCaptureSharpeningCore(CaptureSharpeningSettings? value)
    {
        var next = value ?? CaptureSharpeningSettings.Default;
        next.Validate();
        captureSharpening = next;
    }

    private CaptureSharpeningSettings? CaptureSharpeningForSnapshot() =>
        Processing.SupportsRawFrontEndV4 && captureSharpening.RequiresSchemaV27
            ? captureSharpening
            : null;

    private static CaptureSharpeningSettings ResolveSnapshotCaptureSharpening(
        ProcessingIdentity processing,
        AdjustmentSnapshot snapshot)
    {
        if (snapshot.CaptureSharpening is { } cs)
        {
            cs.Validate();
            if (snapshot.RawDetailStored is { } rd && rd != cs.Enabled)
                throw new InvalidDataException("RawDetail conflicts with CaptureSharpening.Enabled.");
        }
        return processing.SupportsRawFrontEndV4
            ? CaptureSharpeningSettings.ResolveEffective(snapshot.RawDetail ?? true, snapshot.CaptureSharpening)
            : CaptureSharpeningSettings.Default;
    }
}
