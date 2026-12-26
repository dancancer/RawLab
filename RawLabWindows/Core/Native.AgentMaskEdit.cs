using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static class AgentMaskEditNative
{
    internal const uint ResultVersion = 1u;

    [StructLayout(LayoutKind.Sequential)]
    internal struct ResultV1
    {
        public uint Version;
        public uint StructSize;
        public Native.AgentMaskEditReason Reason;
        public uint AddedLayers;
        public uint ChangedLayers;
        public uint RemovedLayers;
        public Native.DcpBlob CanonicalMasksJson;
        public Native.DcpBlob DetailUtf8;

        internal static ResultV1 Create() => new()
        {
            Version = ResultVersion,
            StructSize = (uint)Marshal.SizeOf<ResultV1>(),
        };
    }
}

internal static partial class Native
{
    internal enum AgentMaskEditReason : uint
    {
        Ok = 0,
        HdrUnsupported = 1,
        MultipleLists = 2,
        Malformed = 3,
        DuplicateId = 4,
        LimitExceeded = 5,
        UnknownKind = 6,
        MissingData = 7,
        RasterMismatch = 8,
        ChangedSinceRead = 9,
    }

    internal static string WireReason(AgentMaskEditReason reason) => reason switch
    {
        AgentMaskEditReason.Ok => "ok",
        AgentMaskEditReason.HdrUnsupported => "hdr_unsupported",
        AgentMaskEditReason.MultipleLists => "multiple_lists",
        AgentMaskEditReason.Malformed => "malformed",
        AgentMaskEditReason.DuplicateId => "duplicate_id",
        AgentMaskEditReason.LimitExceeded => "limit_exceeded",
        AgentMaskEditReason.UnknownKind => "unknown_kind",
        AgentMaskEditReason.MissingData => "missing_data",
        AgentMaskEditReason.RasterMismatch => "raster_mismatch",
        AgentMaskEditReason.ChangedSinceRead => "changed_since_read",
        _ => "malformed",
    };

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_apply_agent_mask_edit(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? storedMasksJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? knownMasksJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string editJson,
        ref AgentMaskEditNative.ResultV1 outResult);
}
