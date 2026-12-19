#pragma once

#include "pipeline/tether/sony_ptpip.h"
#include "nlohmann/json.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace sony2fuji::sony {

using Json = nlohmann::json;

inline constexpr size_t kMaximumListedAssets = 10000;
inline constexpr size_t kMaximumMobilePages = 1000;
inline constexpr uint64_t kSampleSegmentBytes = 64ULL << 10;

// ============================================================================
// SSH Fingerprint & Local IPv4 Allowlist
// ============================================================================

struct SshFingerprintResult {
    std::string keyType;
    std::string fingerprint;
};

std::optional<SshFingerprintResult> parseOpenSshPublicKeyFingerprint(const std::string& openSshPublicKey);
std::optional<std::string> normalizeSshSha256Fingerprint(const std::string& value);
bool constantTimeEquals(const std::string& lhs, const std::string& rhs) noexcept;
bool isPermittedCameraHostIpv4(const std::string& host, bool allowLoopback) noexcept;

// ============================================================================
// Incremental Import Boundary, Anchor Key, Capture Date & 3x64KiB Sampling
// ============================================================================

struct CameraAssetSnapshot {
    uint32_t content = 0;
    uint32_t file = 0;
    uint32_t storage = 0;
    uint16_t format = 0;
    std::string name;
    uint64_t size = 0;
    std::string created;
    std::string modified;
    uint32_t slot = 1;
    std::string kind = "RAW";

    uint32_t effectiveSlot() const noexcept { return slot == 0 ? 1u : slot; }
    std::optional<int64_t> captureDateEpochMs() const noexcept;
    std::string anchorKey() const;
    std::string snapshotKey() const;
    CameraAssetSnapshot withoutLocator() const;
    bool transferable() const noexcept { return size > 0 && size <= (1ULL << 30); }

    bool operator==(const CameraAssetSnapshot& o) const noexcept {
        return content == o.content && file == o.file && storage == o.storage &&
               format == o.format && name == o.name && size == o.size &&
               created == o.created && modified == o.modified && slot == o.slot;
    }
    Json toJson() const;
    static CameraAssetSnapshot fromJson(const Json& j);
};

struct CameraRemoteAsset {
    std::string owner;
    CameraAssetSnapshot snapshot;

    Json toJson() const;
    static CameraRemoteAsset fromJson(const Json& j);
};

struct CameraImportBoundary {
    int64_t dateMs = 0;
    std::set<uint32_t> storage;
    std::set<std::string> keys;
    std::set<std::string> anchors;
    std::string owner;

    static std::optional<CameraImportBoundary> latestFrom(
        const std::vector<CameraAssetSnapshot>& assets,
        const std::set<uint32_t>& storage,
        const std::string& owner);

    Json toJson() const;
    static CameraImportBoundary fromJson(const Json& j);
};

struct IncrementalScanResult {
    std::vector<CameraRemoteAsset> assets;
    size_t undatedCount = 0;
    int64_t startMs = 0;
    bool needsCutoffConfirmation = false;
    std::map<std::string, CameraImportBoundary> nextBoundaries;

    Json toJson() const;
};

std::optional<int64_t> parseCaptureDateEpochMs(
    uint16_t format,
    uint32_t storage,
    const std::string& created) noexcept;

std::optional<std::array<uint64_t, 3>> sampleOffsets(uint64_t sizeBytes) noexcept;

IncrementalScanResult computeIncrementalScan(
    const std::vector<CameraRemoteAsset>& listedAssets,
    const std::map<std::string, CameraImportBoundary>& boundaries,
    int64_t cutoffMs,
    std::optional<int64_t> customCutoffMs,
    const std::vector<std::string>& allowedKinds,
    bool includeUndated,
    const std::set<std::string>& savedKeys = {},
    const std::set<std::string>& skippedKeys = {});

struct BindListingItem {
    std::string itemId;
    CameraAssetSnapshot asset;
    std::optional<std::string> sourceDigest;
};

// Maps itemId -> matched CameraRemoteAsset
std::map<std::string, CameraRemoteAsset> bindTransferJobToListing(
    const std::string& originalListingOwner,
    const std::vector<BindListingItem>& items,
    const std::vector<CameraRemoteAsset>& assets);

// ============================================================================
// C++ Byte Channel & Sans-I/O PTP/IP Session State Machine
// ============================================================================

class IByteChannel {
public:
    virtual ~IByteChannel() = default;
    virtual bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) = 0;
    virtual bool writeAll(const uint8_t* data, size_t size, std::string& error) = 0;
    virtual void close() noexcept = 0;
};

enum class SessionPurpose {
    Importing = 0,
    Tethering = 1,
};

enum class ContentsFamily {
    Unknown = 0,
    Mobile = 1,
    Legacy = 2,
};

enum class SessionStepAction {
    Done = 0,
    SendCmd = 1,
    RecvCmd = 2,
    OpenEvt = 3,
    SendEvt = 4,
    RecvEvt = 5,
    SleepMs = 6,
    Error = 7,
};

class PtpipSessionMachine {
public:
    PtpipSessionMachine(
        SessionPurpose purpose,
        const std::array<uint8_t, 16>& clientGuid,
        std::string clientName = "RawLab",
        std::string ownerId = "session");

    // Workflow entrypoints
    bool beginHandshake(uint64_t nowMs);
    bool beginKeepAlive();
    bool beginListAssets();
    bool beginPreview(uint32_t content, uint32_t file, uint32_t slot, bool large);
    bool beginDownload(uint32_t content, uint32_t file, uint32_t slot, uint64_t sizeBytes);
    bool beginFinish();

    // Sans-I/O stepping
    SessionStepAction step(uint64_t nowMs);
    size_t neededCmdBytes() const noexcept;
    size_t neededEvtBytes() const noexcept;
    uint32_t sleepMs() const noexcept { return pendingSleepMs_; }

    bool feedCmdBytes(const uint8_t* data, size_t len);
    std::vector<uint8_t> takeCmdOutgoing();

    bool notifyEvtOpened();
    bool feedEvtBytes(const uint8_t* data, size_t len, std::optional<uint16_t>& outEventCode);
    std::vector<uint8_t> takeEvtOutgoing();

    // State & result accessors
    SessionPurpose purpose() const noexcept { return purpose_; }
    ContentsFamily contentsFamily() const noexcept { return family_; }
    bool remoteReady() const noexcept { return remoteReady_; }
    bool contentsEntered() const noexcept { return contentsEntered_; }
    uint32_t connectionNumber() const noexcept { return connectionNumber_; }
    uint32_t transactionId() const noexcept { return transactionId_; }
    const DeviceInfo& deviceInfo() const noexcept { return deviceInfo_; }
    const RemoteDescriptor& remoteDescriptor() const noexcept { return remoteDesc_; }
    const std::vector<CameraRemoteAsset>& listedAssets() const noexcept { return listedAssets_; }
    const std::vector<uint8_t>& resultData() const noexcept { return lastData_; }
    const std::string& lastError() const noexcept { return lastError_; }
    uint16_t lastResponseCode() const noexcept { return lastResponseCode_; }

private:
    enum class Workflow {
        Idle,
        Handshake,
        KeepAlive,
        ListAssets,
        Preview,
        Download,
        Finish,
    };

    enum class Phase {
        Idle,
        Done,
        Error,
        // Handshake phases
        WaitInitCmdAck,
        WaitOpenEvt,
        WaitInitEvtAck,
        WaitDeviceInfo,
        WaitOpenSession,
        // Remote init phases
        WaitRemoteMode1,
        WaitRemoteMode2,
        WaitRemoteDescriptor,
        SleepRemoteRetry,
        WaitRemoteMode3,
        SleepTetherLegacySettle,
        // Legacy enter contents
        SleepEnterContentsSettle,
        WaitEnterContents,
        WaitStoragePoll,
        SleepStoragePollRetry,
        // KeepAlive
        WaitKeepAliveDeviceInfo,
        // List mobile
        WaitSlot1Probe,
        WaitSlot1Page,
        WaitSlot2Probe,
        WaitSlot2Page,
        // List legacy
        WaitLegacyStorages,
        WaitLegacyHandles,
        WaitLegacyObject,
        // Preview / Download / Finish
        WaitPreviewData,
        WaitDownloadChunk,
        WaitDownloadConfirm,
        WaitFinishExit,
    };

    enum class OpState {
        Inactive,
        SendPending,
        ReadPacketHeader,
        ReadPacketPayload,
    };

    SessionPurpose purpose_;
    std::array<uint8_t, 16> clientGuid_;
    std::string clientName_;
    std::string ownerId_;

    Workflow workflow_ = Workflow::Idle;
    Phase phase_ = Phase::Idle;
    Phase returnAfterRemoteInit_ = Phase::Idle;
    bool retryListOnRemoteInit_ = false;

    uint32_t connectionNumber_ = 0;
    uint32_t transactionId_ = 0;
    bool evtOpened_ = false;
    bool remoteReady_ = false;
    uint64_t remoteReadyAtMs_ = 0;
    bool contentsEntered_ = false;

    DeviceInfo deviceInfo_{};
    ContentsFamily family_ = ContentsFamily::Unknown;
    RemoteDescriptor remoteDesc_{};
    int remoteRetryCount_ = 0;
    int storagePollCount_ = 0;
    uint64_t sleepUntilMs_ = 0;
    uint32_t pendingSleepMs_ = 0;

    // Asset listing state
    std::vector<CameraRemoteAsset> listedAssets_;
    std::set<std::string> seenAssetKeys_;
    uint32_t currentSlot_ = 1;
    uint64_t mobileCursor_ = 0;
    size_t mobilePages_ = 0;
    bool slot1MaybeNonEmpty_ = false;

    std::vector<uint32_t> legacyStorages_;
    size_t legacyStorageIndex_ = 0;
    std::vector<uint32_t> legacyHandles_;
    std::set<uint32_t> seenLegacyHandles_;
    size_t legacyHandleIndex_ = 0;

    // Preview / Download state
    uint32_t targetContent_ = 0;
    uint32_t targetFile_ = 0;
    uint32_t targetSlot_ = 1;
    bool previewLarge_ = false;
    uint64_t downloadTotalSize_ = 0;
    uint64_t downloadReceived_ = 0;
    uint32_t expectedChunkBytes_ = 0;
    std::vector<uint8_t> downloadBuffer_;

    // Active PTP/IP operation framing state
    OpState cmdOpState_ = OpState::Inactive;
    uint16_t currentOpCode_ = 0;
    uint32_t currentOpTid_ = 0;
    bool currentOpRequiresData_ = false;
    uint64_t currentOpLimit_ = 0;
    std::optional<uint64_t> opExpectedBytes_;
    uint64_t opReceivedBytes_ = 0;
    bool opDataEnded_ = false;
    std::vector<uint8_t> opData_;
    uint32_t currentHeaderType_ = 0;
    uint32_t currentHeaderSize_ = 0;
    uint64_t currentHeaderBudget_ = 4096;

    std::vector<uint8_t> cmdInBuf_;
    std::vector<uint8_t> cmdOutBuf_;
    std::vector<uint8_t> evtInBuf_;
    std::vector<uint8_t> evtOutBuf_;

    std::vector<uint8_t> lastData_;
    std::string lastError_;
    uint16_t lastResponseCode_ = 0;

    void setError(const std::string& msg, uint16_t respCode = 0);
    bool startOp(uint16_t opCode, const std::vector<uint32_t>& params, bool requiresData, uint64_t limit);
    bool startRawCmdPacket(const std::vector<uint8_t>& pkt, uint64_t replyBudget);
    bool startRawEvtPacket(const std::vector<uint8_t>& pkt);
    bool pumpCmdPacket(bool& outCompleted, bool& outPtpError, uint16_t& outRespCode);
    void advanceAfterOpSuccess(uint64_t nowMs);
    void advanceAfterOpPtpError(uint16_t respCode, uint64_t nowMs);
    bool startRemoteInit(uint64_t nowMs, Phase returnPhase);
    bool startNextMobilePage();
    bool startNextLegacyHandles();
    bool startNextLegacyObject();
    bool startNextDownloadChunk();
};

// Synchronous driver executing a PtpipSessionMachine workflow over IByteChannel.
bool runPtpipWorkflow(
    PtpipSessionMachine& machine,
    IByteChannel& cmdChannel,
    IByteChannel* evtChannel,
    const std::function<bool(IByteChannel** outEvt, std::string& err)>& openEvtFn = nullptr,
    const std::function<uint64_t()>& clockMsFn = nullptr,
    const std::function<void(uint32_t)>& sleepMsFn = nullptr);

} // namespace sony2fuji::sony
