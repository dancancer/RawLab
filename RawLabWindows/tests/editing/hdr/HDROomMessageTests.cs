using System.Runtime.InteropServices;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class HDROomMessageTests
{
    private static readonly string[] Locales = ["en", "zh-Hans", "de", "fr", "ja", "es"];

    private static Native.HDRDiagnostic OomDiagnostic(uint field = 1) => new()
    {
        Version = 1,
        StructSize = (uint)Marshal.SizeOf<Native.HDRDiagnostic>(),
        Reason = HDRNative.ReasonOutOfMemory,
        Field = field,
    };

    [Fact]
    [Trait("Category", "Model")]
    public void ShortfallPresentOomIncludesExactNeededAvailableAndActionsAcrossLocales()
    {
        const ulong neededBytes = 6871947674UL;
        const ulong availableBytes = 4187593114UL;
        var previous = Loc.Preference;
        try
        {
            foreach (var locale in Locales)
            {
                Loc.Initialize(locale);
                var error = HDRNative.CreateException(
                    Native.StatusOutOfMemory,
                    OomDiagnostic(),
                    readShortfall: static (out ulong needed, out ulong available) =>
                    {
                        needed = neededBytes;
                        available = availableBytes;
                        return true;
                    },
                    formatPair: static (ulong needed, ulong available, out string neededLabel, out string availableLabel) =>
                    {
                        Assert.Equal(neededBytes, needed);
                        Assert.Equal(availableBytes, available);
                        neededLabel = "6.4 GiB";
                        availableLabel = "3.9 GiB";
                        return true;
                    });

                Assert.Equal(Native.StatusOutOfMemory, error.Status);
                Assert.Equal(HDRNative.ReasonOutOfMemory, error.Reason);
                Assert.Equal(neededBytes, error.NeededBytes);
                Assert.Equal(availableBytes, error.AvailableBytes);
                Assert.Equal("6.4 GiB", error.NeededLabel);
                Assert.Equal("3.9 GiB", error.AvailableLabel);
                Assert.Contains("6.4 GiB", error.Message);
                Assert.Contains("3.9 GiB", error.Message);
                Assert.Contains("SDR", error.Message);
                Assert.DoesNotContain("{0}", error.Message);
                Assert.DoesNotContain("{1}", error.Message);

                if (locale == "en")
                {
                    Assert.Contains("needs 6.4 GiB", error.Message);
                    Assert.Contains("3.9 GiB available", error.Message);
                    Assert.Contains("smaller size", error.Message);
                }
                else if (locale == "zh-Hans")
                {
                    Assert.Contains("需要 6.4 GiB", error.Message);
                    Assert.Contains("当前可用 3.9 GiB", error.Message);
                    Assert.Contains("缩小导出尺寸", error.Message);
                }
            }
        }
        finally
        {
            Loc.Initialize(previous);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void FallbackOomWithoutShortfallOffersSdrAndSmallerSizeWithoutPlaceholders()
    {
        var previous = Loc.Preference;
        try
        {
            foreach (var locale in Locales)
            {
                Loc.Initialize(locale);

                var direct = new HDRSourceException(Native.StatusOutOfMemory, HDRNative.ReasonOutOfMemory, 2);
                var noShortfall = HDRNative.CreateException(
                    Native.StatusOutOfMemory,
                    OomDiagnostic(2),
                    readShortfall: static (out ulong needed, out ulong available) =>
                    {
                        needed = 0;
                        available = 0;
                        return false;
                    });
                var formatFailed = HDRNative.CreateException(
                    Native.StatusOutOfMemory,
                    OomDiagnostic(2),
                    readShortfall: static (out ulong needed, out ulong available) =>
                    {
                        needed = 6554UL * 1024UL * 1024UL;
                        available = 3994UL * 1024UL * 1024UL;
                        return true;
                    },
                    formatPair: static (ulong _needed, ulong _available, out string neededLabel, out string availableLabel) =>
                    {
                        neededLabel = "";
                        availableLabel = "";
                        return false;
                    });

                Assert.Null(noShortfall.NeededBytes);
                Assert.Null(noShortfall.AvailableBytes);
                Assert.Null(noShortfall.NeededLabel);
                Assert.Null(noShortfall.AvailableLabel);
                Assert.Equal(6554UL * 1024UL * 1024UL, formatFailed.NeededBytes);
                Assert.Equal(3994UL * 1024UL * 1024UL, formatFailed.AvailableBytes);
                Assert.Null(formatFailed.NeededLabel);
                Assert.Null(formatFailed.AvailableLabel);
                Assert.Equal(direct.Message, noShortfall.Message);
                Assert.Equal(direct.Message, formatFailed.Message);

                Assert.Contains("SDR", direct.Message);
                Assert.DoesNotContain("{0}", direct.Message);
                Assert.DoesNotContain("{1}", direct.Message);

                if (locale == "en")
                {
                    Assert.Contains("smaller size", direct.Message);
                    Assert.DoesNotContain("needs ", direct.Message);
                }
                else if (locale == "zh-Hans")
                {
                    Assert.Contains("缩小导出尺寸", direct.Message);
                    Assert.DoesNotContain("需要 ", direct.Message);
                }
            }
        }
        finally
        {
            Loc.Initialize(previous);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void NonOomDiagnosticDoesNotReadShortfall()
    {
        var previous = Loc.Preference;
        try
        {
            Loc.Initialize("zh-Hans");
            var readerCalled = false;
            var diagnostic = new Native.HDRDiagnostic
            {
                Version = 1,
                StructSize = (uint)Marshal.SizeOf<Native.HDRDiagnostic>(),
                Reason = 19,
                Field = 11,
            };
            var error = HDRNative.CreateException(
                HDRNative.StatusUnsupported,
                diagnostic,
                readShortfall: (out ulong needed, out ulong available) =>
                {
                    readerCalled = true;
                    needed = 1;
                    available = 0;
                    return true;
                });

            Assert.False(readerCalled);
            Assert.Null(error.NeededBytes);
            Assert.Null(error.AvailableBytes);
            Assert.Null(error.NeededLabel);
            Assert.Null(error.AvailableLabel);
            Assert.Equal(Loc.Text("无效或不可用的相机显影设置（白平衡或镜头校正）。"), error.Message);
        }
        finally
        {
            Loc.Initialize(previous);
        }
    }

    [Fact]
    [Trait("Category", "Native")]
    [Trait("Suite", "default")]
    public void NativeMemoryPairFormattingUsesCanonicalLutoolsUnitsAndShortfallGetter()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loaded in Native tests.");
        const ulong kMiB = 1024UL * 1024UL;
        const ulong kGiB = 1024UL * kMiB;

        var previous = Loc.Preference;
        try
        {
            Loc.Initialize("en");
            var error = HDRNative.CreateException(
                Native.StatusOutOfMemory,
                OomDiagnostic(),
                readShortfall: static (out ulong needed, out ulong available) =>
                {
                    needed = 6554UL * kMiB;
                    available = 3994UL * kMiB;
                    return true;
                });

            Assert.Equal("6.4 GiB", error.NeededLabel);
            Assert.Equal("3.9 GiB", error.AvailableLabel);
            Assert.Contains("needs 6.4 GiB", error.Message);
            Assert.Contains("3.9 GiB available", error.Message);
            Assert.Contains("SDR", error.Message);
            Assert.Contains("smaller size", error.Message);

            Assert.True(HDRNative.TryFormatNativeMemoryPair(
                4UL * kGiB + 1UL, 4UL * kGiB, out var closeNeeded, out var closeAvailable));
            Assert.Equal("4097 MiB", closeNeeded);
            Assert.Equal("4096 MiB", closeAvailable);

            var info = new Native.HDRSourceInfo
            {
                Version = 1,
                StructSize = (uint)Marshal.SizeOf<Native.HDRSourceInfo>(),
                SourceSha256 = new byte[32],
            };
            var diagnostic = HDRNative.Diagnostic();
            _ = Native.sony2fuji_hdr_probe("", ref info, ref diagnostic);
            var hasShortfall = Native.sony2fuji_hdr_get_last_memory_shortfall(out var lastNeeded, out var lastAvailable);
            Assert.Equal(0, hasShortfall);
            Assert.Equal(0UL, lastNeeded);
            Assert.Equal(0UL, lastAvailable);
        }
        finally
        {
            Loc.Initialize(previous);
        }
    }
}
