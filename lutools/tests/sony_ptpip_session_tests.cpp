#include "sony2fuji/ffi/sony2fuji_c.h"
#include "pipeline/tether/sony_ptpip.h"
#include "pipeline/tether/sony_ptpip_session.h"
#include "nlohmann/json.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using Json = nlohmann::json;

void appendU16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
}

void appendU32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
}

void appendU64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
}

void appendPtpString(std::vector<uint8_t>& out, const std::string& s) {
    if (s.empty()) {
        out.push_back(0);
        return;
    }
    out.push_back(static_cast<uint8_t>(s.size() + 1));
    for (char c : s) {
        out.push_back(static_cast<uint8_t>(c));
        out.push_back(0);
    }
    out.push_back(0);
    out.push_back(0);
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

std::vector<uint8_t> makePtpipPacket(uint32_t type, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> pkt;
    appendU32(pkt, static_cast<uint32_t>(8u + payload.size()));
    appendU32(pkt, type);
    pkt.insert(pkt.end(), payload.begin(), payload.end());
    return pkt;
}

std::vector<uint8_t> makeDataResponse(uint32_t tid, const std::vector<uint8_t>& data, uint16_t respCode = 0x2001u) {
    std::vector<uint8_t> out;
    if (!data.empty()) {
        std::vector<uint8_t> start;
        appendU32(start, tid);
        appendU64(start, data.size());
        auto p1 = makePtpipPacket(9u, start);
        out.insert(out.end(), p1.begin(), p1.end());

        size_t mid = data.size() / 2;
        if (mid > 0) {
            std::vector<uint8_t> d1;
            appendU32(d1, tid);
            d1.insert(d1.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(mid));
            auto p2 = makePtpipPacket(10u, d1);
            out.insert(out.end(), p2.begin(), p2.end());
        }
        std::vector<uint8_t> d2;
        appendU32(d2, tid);
        d2.insert(d2.end(), data.begin() + static_cast<std::ptrdiff_t>(mid), data.end());
        auto p3 = makePtpipPacket(12u, d2);
        out.insert(out.end(), p3.begin(), p3.end());
    }
    std::vector<uint8_t> resp;
    appendU16(resp, respCode);
    appendU32(resp, tid);
    auto pr = makePtpipPacket(7u, resp);
    out.insert(out.end(), pr.begin(), pr.end());
    return out;
}

std::vector<uint8_t> buildMobileDeviceInfo() {
    std::vector<uint8_t> d;
    appendU16(d, 100);
    appendU32(d, 17); // Sony
    appendU16(d, 100);
    appendPtpString(d, "Sony");
    appendU16(d, 0);
    const std::vector<uint16_t> ops = {
        0x1001u, 0x1002u, 0x1003u,
        0x9201u, 0x9202u, 0x9209u,
        0x923bu, 0x923cu, 0x923du, 0x923eu
    };
    appendU32(d, static_cast<uint32_t>(ops.size()));
    for (uint16_t op : ops) appendU16(d, op);
    for (int i = 0; i < 4; ++i) appendU32(d, 0);
    appendPtpString(d, "Sony Corporation");
    appendPtpString(d, "ILCE-7M5");
    appendPtpString(d, "1.00");
    appendPtpString(d, "0001");
    return d;
}

std::vector<uint8_t> buildRemoteDescriptorPayload() {
    std::vector<uint8_t> d;
    appendU16(d, 0x12cu);
    appendU32(d, 1u);
    appendU16(d, 0x500au);
    appendU32(d, 1u);
    appendU16(d, 0xd2e4u);
    return d;
}

std::vector<uint8_t> buildMobilePagePayload(uint32_t contentId, const std::string& filename, uint64_t fileSize, uint64_t createdMs) {
    std::vector<uint8_t> d(144, 0);
    appendU32(d, 1u); // entry_count = 1 (<100 => single page)
    appendU32(d, 0u); // ignored
    appendU32(d, contentId);
    for (int i = 0; i < 20; ++i) d.push_back(0);
    appendU64(d, createdMs);
    for (int i = 0; i < 36; ++i) d.push_back(0);
    appendU32(d, 0u); // marks
    appendU32(d, 1u); // files = 1
    appendU32(d, 1u); // file id
    std::string fullPath = "100MSDCF/" + filename;
    appendU32(d, static_cast<uint32_t>(fullPath.size() + 1u));
    d.insert(d.end(), fullPath.begin(), fullPath.end());
    d.push_back(0);
    appendU32(d, 0u); // ignored
    appendU64(d, fileSize);
    for (int i = 0; i < 32; ++i) d.push_back(0);
    appendU32(d, 0u); // extra = 0
    appendU32(d, 0u); // video = 0
    appendU32(d, 0u); // audio = 0
    return d;
}

// In-memory mock camera PTP/IP channel pair (cmd + evt)
struct MockCameraState {
    uint32_t connectionNumber = 77;
    bool slot1FirstProbeFails = true;
    int slot1ProbeCount = 0;
    std::vector<uint8_t> sampleFileBytes;

    MockCameraState() {
        sampleFileBytes.resize(256, 0xAB);
        // Valid JPEG SOI header
        sampleFileBytes[0] = 0xFF;
        sampleFileBytes[1] = 0xD8;
        sampleFileBytes[2] = 0xFF;
    }

    std::vector<uint8_t> respondCmdPacket(const std::vector<uint8_t>& pkt) {
        assert(pkt.size() >= 8);
        uint32_t type = readU32(pkt.data() + 4);
        if (type == 1u) { // InitCmd -> InitCmdAck
            std::vector<uint8_t> ack;
            appendU32(ack, connectionNumber);
            for (int i = 0; i < 16; ++i) ack.push_back(static_cast<uint8_t>(i));
            appendU16(ack, 0); // empty name NUL
            appendU32(ack, 0x10000u);
            return makePtpipPacket(2u, ack);
        }
        if (type == 13u) { // ProbeReq -> ProbeResp
            return makePtpipPacket(14u, {});
        }
        assert(type == 6u); // OperationRequest
        uint16_t opCode = readU16(pkt.data() + 12);
        uint32_t tid = readU32(pkt.data() + 14);
        uint32_t param0 = pkt.size() >= 22 ? readU32(pkt.data() + 18) : 0;

        if (opCode == 0x1001u) {
            return makeDataResponse(tid, buildMobileDeviceInfo());
        }
        if (opCode == 0x1002u) {
            return makeDataResponse(tid, {});
        }
        if (opCode == 0x1003u) {
            return makeDataResponse(tid, {});
        }
        if (opCode == 0x9201u || opCode == 0x9209u) {
            return makeDataResponse(tid, {});
        }
        if (opCode == 0x9202u) {
            return makeDataResponse(tid, buildRemoteDescriptorPayload());
        }
        if (opCode == 0x923bu) {
            if (param0 == 1u) {
                ++slot1ProbeCount;
                if (slot1FirstProbeFails && slot1ProbeCount == 1) {
                    // Force remote-init retry on 0x2005
                    return makeDataResponse(tid, {}, 0x2005u);
                }
                std::vector<uint8_t> cnt;
                appendU32(cnt, 1u);
                return makeDataResponse(tid, cnt);
            }
            // Slot 2 empty
            return makeDataResponse(tid, {}, 0x201du);
        }
        if (opCode == 0x923cu) {
            return makeDataResponse(tid, buildMobilePagePayload(1001u, "DSC00001.JPG", sampleFileBytes.size(), 1700000123000ULL));
        }
        if (opCode == 0x923eu) {
            return makeDataResponse(tid, sampleFileBytes);
        }
        if (opCode == 0x923du) {
            return makeDataResponse(tid, sampleFileBytes);
        }
        return makeDataResponse(tid, {}, 0x2005u);
    }
};

class MockCmdChannel final : public sony2fuji::sony::IByteChannel {
public:
    explicit MockCmdChannel(MockCameraState& state) : state_(state) {}

    bool writeAll(const uint8_t* data, size_t size, std::string& error) override {
        if (closed_) { error = "closed"; return false; }
        inBuf_.insert(inBuf_.end(), data, data + size);
        while (inBuf_.size() >= 8) {
            uint32_t totalLen = readU32(inBuf_.data());
            if (inBuf_.size() < totalLen) break;
            std::vector<uint8_t> pkt(inBuf_.begin(), inBuf_.begin() + totalLen);
            inBuf_.erase(inBuf_.begin(), inBuf_.begin() + totalLen);
            auto reply = state_.respondCmdPacket(pkt);
            for (uint8_t b : reply) outQueue_.push_back(b);
        }
        return true;
    }

    bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) override {
        if (closed_ || outQueue_.size() < count) {
            std::cerr << "MockCmdChannel::readExact eof need=" << count << " have=" << outQueue_.size() << "\n";
            error = "eof";
            return false;
        }
        out.resize(count);
        for (size_t i = 0; i < count; ++i) {
            out[i] = outQueue_.front();
            outQueue_.pop_front();
        }
        return true;
    }

    void close() noexcept override { closed_ = true; }

private:
    MockCameraState& state_;
    bool closed_ = false;
    std::vector<uint8_t> inBuf_;
    std::deque<uint8_t> outQueue_;
};

class MockEvtChannel final : public sony2fuji::sony::IByteChannel {
public:
    bool writeAll(const uint8_t* data, size_t size, std::string& error) override {
        if (closed_) { error = "closed"; return false; }
        inBuf_.insert(inBuf_.end(), data, data + size);
        if (inBuf_.size() >= 8) {
            uint32_t totalLen = readU32(inBuf_.data());
            if (inBuf_.size() >= totalLen) {
                inBuf_.erase(inBuf_.begin(), inBuf_.begin() + totalLen);
                auto ack = makePtpipPacket(4u, {}); // InitEvtAck
                for (uint8_t b : ack) outQueue_.push_back(b);
            }
        }
        return true;
    }

    bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) override {
        if (closed_ || outQueue_.size() < count) {
            std::cerr << "MockCmdChannel::readExact eof need=" << count << " have=" << outQueue_.size() << "\n";
            error = "eof";
            return false;
        }
        out.resize(count);
        for (size_t i = 0; i < count; ++i) {
            out[i] = outQueue_.front();
            outQueue_.pop_front();
        }
        return true;
    }

    void close() noexcept override { closed_ = true; }

private:
    bool closed_ = false;
    std::vector<uint8_t> inBuf_;
    std::deque<uint8_t> outQueue_;
};

std::string blobToString(const sony2fuji_blob& b) {
    if (!b.data || b.size_bytes == 0) return {};
    return std::string(static_cast<const char*>(b.data), b.size_bytes);
}

void runCAbiWorkflow(sony2fuji_sony_session* sess, MockCmdChannel& cmdCh, MockEvtChannel& evtCh) {
    uint64_t nowMs = 1000;
    for (int iter = 0; iter < 5000; ++iter) {
        sony2fuji_sony_session_action act = SONY2FUJI_SONY_SESSION_ACTION_DONE;
        size_t need = 0;
        uint32_t sleepMs = 0;
        assert(sony2fuji_sony_session_step(sess, nowMs, &act, &need, &sleepMs) == SONY2FUJI_STATUS_OK);
        if (act == SONY2FUJI_SONY_SESSION_ACTION_DONE) return;
        assert(act != SONY2FUJI_SONY_SESSION_ACTION_ERROR);
        if (act == SONY2FUJI_SONY_SESSION_ACTION_SEND_CMD) {
            sony2fuji_blob out{};
            assert(sony2fuji_sony_session_take_cmd_outgoing(sess, &out) == SONY2FUJI_STATUS_OK);
            std::string err;
            assert(cmdCh.writeAll(static_cast<const uint8_t*>(out.data), out.size_bytes, err));
            sony2fuji_release_blob(&out);
        } else if (act == SONY2FUJI_SONY_SESSION_ACTION_RECV_CMD) {
            std::vector<uint8_t> buf;
            std::string err;
            assert(cmdCh.readExact(need, buf, err));
            assert(sony2fuji_sony_session_feed_cmd(sess, buf.data(), buf.size()) == SONY2FUJI_STATUS_OK);
        } else if (act == SONY2FUJI_SONY_SESSION_ACTION_OPEN_EVT) {
            assert(sony2fuji_sony_session_notify_evt_opened(sess) == SONY2FUJI_STATUS_OK);
        } else if (act == SONY2FUJI_SONY_SESSION_ACTION_SEND_EVT) {
            sony2fuji_blob out{};
            assert(sony2fuji_sony_session_take_evt_outgoing(sess, &out) == SONY2FUJI_STATUS_OK);
            std::string err;
            assert(evtCh.writeAll(static_cast<const uint8_t*>(out.data), out.size_bytes, err));
            sony2fuji_release_blob(&out);
        } else if (act == SONY2FUJI_SONY_SESSION_ACTION_RECV_EVT) {
            std::vector<uint8_t> buf;
            std::string err;
            assert(evtCh.readExact(need, buf, err));
            uint16_t evtCode = 0;
            int32_t hasEvt = 0;
            assert(sony2fuji_sony_session_feed_evt(sess, buf.data(), buf.size(), &evtCode, &hasEvt) == SONY2FUJI_STATUS_OK);
        } else if (act == SONY2FUJI_SONY_SESSION_ACTION_SLEEP_MS) {
            nowMs += sleepMs;
        }
    }
    assert(false && "C ABI session loop exceeded max iterations");
}

void testCppSessionAndMockChannel() {
    using namespace sony2fuji::sony;
    MockCameraState state;
    MockCmdChannel cmdCh(state);
    MockEvtChannel evtCh;

    std::array<uint8_t, 16> guid{};
    guid[0] = 0x42;
    PtpipSessionMachine machine(SessionPurpose::Importing, guid, "RawLabTest", "cam-1");

    uint64_t nowMs = 5000;
    auto openEvt = [&](IByteChannel** out, std::string&) -> bool { *out = &evtCh; return true; };
    auto clockFn = [&]() { return nowMs; };
    auto sleepFn = [&](uint32_t ms) { nowMs += ms; };

    assert(machine.beginHandshake(nowMs));
    assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
    assert(machine.contentsFamily() == ContentsFamily::Mobile);
    assert(machine.deviceInfo().model == "ILCE-7M5");
    assert(machine.transactionId() == 0); // reset on 0x1002

    // List assets triggers 0x2005 remote-init retry on first 0x923b probe, then succeeds
    assert(machine.beginListAssets());
    if (!runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn)) {
        std::cerr << "beginListAssets failed: " << machine.lastError()
                  << " resp=0x" << std::hex << machine.lastResponseCode() << std::dec << "\n";
        assert(false);
    }
    assert(state.slot1ProbeCount == 2);
    assert(machine.remoteReady());
    assert(machine.listedAssets().size() == 1);
    assert(machine.listedAssets()[0].snapshot.name == "DSC00001.JPG");

    // Download original
    const auto& asset = machine.listedAssets()[0].snapshot;
    assert(machine.beginDownload(asset.content, asset.file, asset.slot, asset.size));
    assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
    assert(machine.resultData() == state.sampleFileBytes);

    // KeepAlive + Finish
    assert(machine.beginKeepAlive());
    assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
    assert(machine.beginFinish());
    assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
    std::cout << "  [OK] C++ PtpipSessionMachine + IByteChannel handshake/retry/list/download/keepalive/finish\n";
}

void testSansIoCAbiWorkflow() {
    MockCameraState state;
    state.slot1FirstProbeFails = false;
    MockCmdChannel cmdCh(state);
    MockEvtChannel evtCh;
    const uint8_t guid[16] = {1, 2, 3, 4};

    sony2fuji_sony_session* sess = nullptr;
    assert(sony2fuji_sony_session_create(SONY2FUJI_SONY_SESSION_IMPORTING, guid, "RawLabC", &sess) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_sony_session_begin_handshake(sess, 1000) == SONY2FUJI_STATUS_OK);
    runCAbiWorkflow(sess, cmdCh, evtCh);

    assert(sony2fuji_sony_session_begin_list_assets(sess) == SONY2FUJI_STATUS_OK);
    runCAbiWorkflow(sess, cmdCh, evtCh);

    sony2fuji_blob assetsBlob{};
    assert(sony2fuji_sony_session_get_assets_json(sess, &assetsBlob) == SONY2FUJI_STATUS_OK);
    Json assets = Json::parse(blobToString(assetsBlob));
    assert(assets.size() == 1);
    const auto& snap = assets[0].at("snapshot");
    uint32_t content = snap.at("content").get<uint32_t>();
    uint32_t file = snap.at("file").get<uint32_t>();
    uint32_t slot = snap.at("slot").get<uint32_t>();
    uint64_t size = snap.at("size").get<uint64_t>();

    assert(sony2fuji_sony_session_begin_preview(sess, content, file, slot, 1) == SONY2FUJI_STATUS_OK);
    runCAbiWorkflow(sess, cmdCh, evtCh);

    sony2fuji_blob dataBlob{};
    assert(sony2fuji_sony_session_get_result_blob(sess, &dataBlob) == SONY2FUJI_STATUS_OK);
    assert(dataBlob.size_bytes == state.sampleFileBytes.size());

    assert(sony2fuji_sony_session_begin_download(sess, content, file, slot, size) == SONY2FUJI_STATUS_OK);
    runCAbiWorkflow(sess, cmdCh, evtCh);
    assert(sony2fuji_sony_session_get_result_blob(sess, &dataBlob) == SONY2FUJI_STATUS_OK);
    assert(dataBlob.size_bytes == state.sampleFileBytes.size());

    sony2fuji_release_blob(&assetsBlob);
    sony2fuji_release_blob(&dataBlob);
    sony2fuji_sony_session_destroy(sess);
    std::cout << "  [OK] Sans-I/O C ABI sony2fuji_sony_session_* full workflow\n";
}

void testSshAndIncrementalImport() {
    using namespace sony2fuji::sony;

    // 1. OpenSSH public key SHA-256 fingerprint + normalize + constant-time verify
    const char* pubKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl camera@sony";
    sony2fuji_blob fpJson{};
    assert(sony2fuji_sony_ssh_parse_public_key_fingerprint(pubKey, &fpJson) == SONY2FUJI_STATUS_OK);
    Json fpObj = Json::parse(blobToString(fpJson));
    assert(fpObj.at("key_type") == "ssh-ed25519");
    std::string fp = fpObj.at("fingerprint").get<std::string>();
    assert(fp.rfind("SHA256:", 0) == 0);
    assert(fp.find('=') == std::string::npos);

    sony2fuji_blob normBlob{};
    std::string padded = "  " + fp + "=  ";
    assert(sony2fuji_sony_ssh_normalize_fingerprint(padded.c_str(), &normBlob) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_sony_ssh_constant_time_equals(fp.c_str(), blobToString(normBlob).c_str()) == 1);
    assert(sony2fuji_sony_ssh_normalize_fingerprint(fp.substr(7).c_str(), &normBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_sony_ssh_constant_time_equals(fp.c_str(), "SHA256:bad") == 0);
    sony2fuji_release_blob(&fpJson);
    sony2fuji_release_blob(&normBlob);

    // 2. IPv4 allowlist
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("10.0.0.5", 0) == 1);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("172.16.4.1", 0) == 1);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("172.32.0.1", 0) == 0);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("192.168.122.1", 0) == 1);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("169.254.10.20", 0) == 1);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("127.0.0.1", 0) == 0);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("127.0.0.1", 1) == 1);
    assert(sony2fuji_sony_ssh_is_permitted_host_ipv4("8.8.8.8", 1) == 0);

    // 3. Capture date parsing (mobile ms vs PTP legacy UTC) + 3x64KiB sample offsets
    int64_t ms = 0;
    int32_t valid = 0;
    assert(sony2fuji_sony_import_parse_capture_date_ms(0, 0, "1700000000000", &ms, &valid) == SONY2FUJI_STATUS_OK);
    assert(valid == 1 && ms == 1700000000000LL);
    assert(sony2fuji_sony_import_parse_capture_date_ms(0x3801, 1, "20231114T221320", &ms, &valid) == SONY2FUJI_STATUS_OK);
    assert(valid == 1 && ms == 1700000000000LL);

    uint64_t offsets[3]{};
    int32_t eligible = 0;
    assert(sony2fuji_sony_import_sample_offsets(3 * kSampleSegmentBytes - 1, offsets, &eligible) == SONY2FUJI_STATUS_OK);
    assert(eligible == 0);
    assert(sony2fuji_sony_import_sample_offsets(1000000ULL, offsets, &eligible) == SONY2FUJI_STATUS_OK);
    assert(eligible == 1 && offsets[0] == 0 && offsets[1] == (1000000ULL - kSampleSegmentBytes) / 2 && offsets[2] == 1000000ULL - kSampleSegmentBytes);

    // 4. Incremental scan + cross-session bindTransferJobToListing via C ABI
    Json scanReq = {
        {"assets", {
            {{"owner", "cam-1"}, {"snapshot", {
                {"content", 1}, {"file", 1}, {"storage", 0}, {"format", 0},
                {"name", "DSC00001.ARW"}, {"size", 50000000}, {"created", "1700000000000"}, {"modified", "1700000000000"}, {"slot", 1}, {"kind", "RAW"}
            }}},
            {{"owner", "cam-1"}, {"snapshot", {
                {"content", 2}, {"file", 1}, {"storage", 0}, {"format", 0},
                {"name", "DSC00002.ARW"}, {"size", 50000000}, {"created", "1700005000000"}, {"modified", "1700005000000"}, {"slot", 1}, {"kind", "RAW"}
            }}}
        }},
        {"boundaries", Json::object()},
        {"cutoff_ms", 1700001000000LL},
        {"allowed_kinds", {"RAW", "JPEG"}},
        {"include_undated", false}
    };
    sony2fuji_blob scanResBlob{};
    assert(sony2fuji_sony_import_scan_json(scanReq.dump().c_str(), &scanResBlob) == SONY2FUJI_STATUS_OK);
    Json scanRes = Json::parse(blobToString(scanResBlob));
    assert(scanRes.at("assets").size() == 1);
    assert(scanRes.at("assets")[0].at("snapshot").at("name") == "DSC00002.ARW");

    // Cross-owner rebind with sourceDigest succeeds via withoutLocator()
    Json bindReq = {
        {"original_listing_owner", "cam-old"},
        {"items", {{
            {"item_id", "item-1"},
            {"source_digest", std::string(64, 'f')},
            {"asset", {
                {"content", 999}, {"file", 9}, {"storage", 0}, {"format", 0},
                {"name", "DSC00002.ARW"}, {"size", 50000000}, {"created", "1700005000000"}, {"modified", "1700005000000"}, {"slot", 1}, {"kind", "RAW"}
            }}
        }}},
        {"assets", scanRes.at("assets")}
    };
    sony2fuji_blob bindResBlob{};
    assert(sony2fuji_sony_import_bind_listing_json(bindReq.dump().c_str(), &bindResBlob) == SONY2FUJI_STATUS_OK);
    Json bindRes = Json::parse(blobToString(bindResBlob));
    assert(bindRes.contains("item-1"));
    assert(bindRes.at("item-1").at("snapshot").at("content") == 2);

    sony2fuji_release_blob(&scanResBlob);
    sony2fuji_release_blob(&bindResBlob);
    std::cout << "  [OK] SSH fingerprint/allowlist + incremental import/bind/sampling\n";
}

std::vector<uint8_t> makeZeroByteDataResponse(uint32_t tid, uint16_t respCode = 0x2001u) {
    std::vector<uint8_t> out;
    std::vector<uint8_t> start;
    appendU32(start, tid);
    appendU64(start, 0ULL);
    auto p1 = makePtpipPacket(9u, start);
    out.insert(out.end(), p1.begin(), p1.end());

    std::vector<uint8_t> endPkt;
    appendU32(endPkt, tid);
    auto p2 = makePtpipPacket(12u, endPkt);
    out.insert(out.end(), p2.begin(), p2.end());

    std::vector<uint8_t> resp;
    appendU16(resp, respCode);
    appendU32(resp, tid);
    auto pr = makePtpipPacket(7u, resp);
    out.insert(out.end(), pr.begin(), pr.end());
    return out;
}

std::vector<uint8_t> buildLegacyDeviceInfo() {
    std::vector<uint8_t> d;
    appendU16(d, 100);
    appendU32(d, 17); // Sony
    appendU16(d, 100);
    appendPtpString(d, "Sony");
    appendU16(d, 0);
    const std::vector<uint16_t> ops = {
        0x1001u, 0x1002u, 0x1004u, 0x1007u, 0x1008u, 0x1009u,
        0x9201u, 0x9202u, 0x9209u, 0x9212u
    };
    appendU32(d, static_cast<uint32_t>(ops.size()));
    for (uint16_t op : ops) appendU16(d, op);
    for (int i = 0; i < 4; ++i) appendU32(d, 0);
    appendPtpString(d, "Sony Corporation");
    appendPtpString(d, "ILCE-7M3");
    appendPtpString(d, "1.00");
    appendPtpString(d, "0001");
    return d;
}

std::vector<uint8_t> buildFullMobilePageWithRepeatedAsset(
    uint32_t contentId,
    const std::string& filename,
    uint64_t fileSize,
    uint64_t createdMs) {
    std::vector<uint8_t> d(144, 0);
    appendU32(d, 100u); // entry_count == 100 => triggers pagination
    std::string fullPath = "100MSDCF/" + filename;
    for (uint32_t i = 0; i < 100u; ++i) {
        appendU32(d, 0u); // ignored
        appendU32(d, contentId);
        for (int k = 0; k < 20; ++k) d.push_back(0);
        appendU64(d, createdMs);
        for (int k = 0; k < 36; ++k) d.push_back(0);
        appendU32(d, 0u); // marks
        appendU32(d, 1u); // files = 1 (all identical => deduplicated to 1 unique asset)
        appendU32(d, 1u); // file id
        appendU32(d, static_cast<uint32_t>(fullPath.size() + 1u));
        d.insert(d.end(), fullPath.begin(), fullPath.end());
        d.push_back(0);
        appendU32(d, 0u); // ignored
        appendU64(d, fileSize);
        for (int k = 0; k < 32; ++k) d.push_back(0);
        appendU32(d, 0u); // extra = 0
        appendU32(d, 0u); // video = 0
        appendU32(d, 0u); // audio = 0
    }
    return d;
}

void testDownloadSizeValidationAndPageLimit() {
    using namespace sony2fuji::sony;

    // 1. Mobile 0x923d: 0-byte chunk response -> immediate Phase::Error (no infinite loop)
    {
        struct ZeroChunkMock final : public IByteChannel {
            MockCameraState base;
            int chunkRequests = 0;
            bool closed = false;
            std::vector<uint8_t> inBuf;
            std::deque<uint8_t> outQueue;

            ZeroChunkMock() { base.slot1FirstProbeFails = false; }

            bool writeAll(const uint8_t* data, size_t size, std::string& error) override {
                if (closed) { error = "closed"; return false; }
                inBuf.insert(inBuf.end(), data, data + size);
                while (inBuf.size() >= 8) {
                    uint32_t totalLen = readU32(inBuf.data());
                    if (inBuf.size() < totalLen) break;
                    std::vector<uint8_t> pkt(inBuf.begin(), inBuf.begin() + totalLen);
                    inBuf.erase(inBuf.begin(), inBuf.begin() + totalLen);
                    uint32_t type = readU32(pkt.data() + 4);
                    std::vector<uint8_t> reply;
                    if (type == 6u && readU16(pkt.data() + 12) == 0x923du) {
                        ++chunkRequests;
                        uint32_t tid = readU32(pkt.data() + 14);
                        reply = makeZeroByteDataResponse(tid);
                    } else {
                        reply = base.respondCmdPacket(pkt);
                    }
                    for (uint8_t b : reply) outQueue.push_back(b);
                }
                return true;
            }
            bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) override {
                if (closed || outQueue.size() < count) { error = "eof"; return false; }
                out.resize(count);
                for (size_t i = 0; i < count; ++i) { out[i] = outQueue.front(); outQueue.pop_front(); }
                return true;
            }
            void close() noexcept override { closed = true; }
        };

        ZeroChunkMock cmdCh;
        MockEvtChannel evtCh;
        std::array<uint8_t, 16> guid{0x11};
        PtpipSessionMachine machine(SessionPurpose::Importing, guid, "RawLabTest", "cam-z");
        uint64_t nowMs = 1000;
        auto openEvt = [&](IByteChannel** out, std::string&) -> bool { *out = &evtCh; return true; };
        auto clockFn = [&]() { return nowMs; };
        auto sleepFn = [&](uint32_t ms) { nowMs += ms; };

        assert(machine.beginHandshake(nowMs));
        assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(machine.beginDownload(1001u, 1u, 1u, 256u));
        assert(!runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(cmdCh.chunkRequests == 1);
        assert(!machine.lastError().empty());
    }

    // 2. Mobile 0x923d: short chunk response (100 of 256 bytes) -> immediate Phase::Error (no loop)
    {
        struct ShortChunkMock final : public IByteChannel {
            MockCameraState base;
            int chunkRequests = 0;
            bool closed = false;
            std::vector<uint8_t> inBuf;
            std::deque<uint8_t> outQueue;

            ShortChunkMock() { base.slot1FirstProbeFails = false; }

            bool writeAll(const uint8_t* data, size_t size, std::string& error) override {
                if (closed) { error = "closed"; return false; }
                inBuf.insert(inBuf.end(), data, data + size);
                while (inBuf.size() >= 8) {
                    uint32_t totalLen = readU32(inBuf.data());
                    if (inBuf.size() < totalLen) break;
                    std::vector<uint8_t> pkt(inBuf.begin(), inBuf.begin() + totalLen);
                    inBuf.erase(inBuf.begin(), inBuf.begin() + totalLen);
                    uint32_t type = readU32(pkt.data() + 4);
                    std::vector<uint8_t> reply;
                    if (type == 6u && readU16(pkt.data() + 12) == 0x923du) {
                        ++chunkRequests;
                        uint32_t tid = readU32(pkt.data() + 14);
                        reply = makeDataResponse(tid, std::vector<uint8_t>(100, 0x55));
                    } else {
                        reply = base.respondCmdPacket(pkt);
                    }
                    for (uint8_t b : reply) outQueue.push_back(b);
                }
                return true;
            }
            bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) override {
                if (closed || outQueue.size() < count) { error = "eof"; return false; }
                out.resize(count);
                for (size_t i = 0; i < count; ++i) { out[i] = outQueue.front(); outQueue.pop_front(); }
                return true;
            }
            void close() noexcept override { closed = true; }
        };

        ShortChunkMock cmdCh;
        MockEvtChannel evtCh;
        std::array<uint8_t, 16> guid{0x22};
        PtpipSessionMachine machine(SessionPurpose::Importing, guid, "RawLabTest", "cam-s");
        uint64_t nowMs = 1000;
        auto openEvt = [&](IByteChannel** out, std::string&) -> bool { *out = &evtCh; return true; };
        auto clockFn = [&]() { return nowMs; };
        auto sleepFn = [&](uint32_t ms) { nowMs += ms; };

        assert(machine.beginHandshake(nowMs));
        assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(machine.beginDownload(1001u, 1u, 1u, 256u));
        assert(!runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(cmdCh.chunkRequests == 1);
        assert(!machine.lastError().empty());
    }

    // 3. Legacy 0x1009: truncated response (128 of 256 bytes) & 0-byte response -> immediate Phase::Error
    for (size_t legacyRespLen : {size_t(128), size_t(0)}) {
        struct LegacyTruncMock final : public IByteChannel {
            size_t respLen;
            bool closed = false;
            std::vector<uint8_t> inBuf;
            std::deque<uint8_t> outQueue;

            explicit LegacyTruncMock(size_t len) : respLen(len) {}

            bool writeAll(const uint8_t* data, size_t size, std::string& error) override {
                if (closed) { error = "closed"; return false; }
                inBuf.insert(inBuf.end(), data, data + size);
                while (inBuf.size() >= 8) {
                    uint32_t totalLen = readU32(inBuf.data());
                    if (inBuf.size() < totalLen) break;
                    std::vector<uint8_t> pkt(inBuf.begin(), inBuf.begin() + totalLen);
                    inBuf.erase(inBuf.begin(), inBuf.begin() + totalLen);
                    uint32_t type = readU32(pkt.data() + 4);
                    std::vector<uint8_t> reply;
                    if (type == 1u) {
                        std::vector<uint8_t> ack;
                        appendU32(ack, 88u);
                        for (int i = 0; i < 16; ++i) ack.push_back(static_cast<uint8_t>(i));
                        appendU16(ack, 0);
                        appendU32(ack, 0x10000u);
                        reply = makePtpipPacket(2u, ack);
                    } else if (type == 6u) {
                        uint16_t op = readU16(pkt.data() + 12);
                        uint32_t tid = readU32(pkt.data() + 14);
                        if (op == 0x1001u) reply = makeDataResponse(tid, buildLegacyDeviceInfo());
                        else if (op == 0x1002u || op == 0x9201u || op == 0x9209u || op == 0x9212u) reply = makeDataResponse(tid, {});
                        else if (op == 0x9202u) reply = makeDataResponse(tid, buildRemoteDescriptorPayload());
                        else if (op == 0x1004u) {
                            std::vector<uint8_t> st;
                            appendU32(st, 1u);
                            appendU32(st, 0x00010001u);
                            reply = makeDataResponse(tid, st);
                        } else if (op == 0x1009u) {
                            reply = respLen == 0
                                ? makeZeroByteDataResponse(tid)
                                : makeDataResponse(tid, std::vector<uint8_t>(respLen, 0x77));
                        } else {
                            reply = makeDataResponse(tid, {}, 0x2005u);
                        }
                    }
                    for (uint8_t b : reply) outQueue.push_back(b);
                }
                return true;
            }
            bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) override {
                if (closed || outQueue.size() < count) { error = "eof"; return false; }
                out.resize(count);
                for (size_t i = 0; i < count; ++i) { out[i] = outQueue.front(); outQueue.pop_front(); }
                return true;
            }
            void close() noexcept override { closed = true; }
        };

        LegacyTruncMock cmdCh(legacyRespLen);
        MockEvtChannel evtCh;
        std::array<uint8_t, 16> guid{0x33};
        PtpipSessionMachine machine(SessionPurpose::Importing, guid, "RawLabTest", "cam-l");
        uint64_t nowMs = 1000;
        auto openEvt = [&](IByteChannel** out, std::string&) -> bool { *out = &evtCh; return true; };
        auto clockFn = [&]() { return nowMs; };
        auto sleepFn = [&](uint32_t ms) { nowMs += ms; };

        assert(machine.beginHandshake(nowMs));
        assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(machine.contentsFamily() == ContentsFamily::Legacy);
        assert(machine.contentsEntered());
        assert(machine.beginDownload(0x00000001u, 0u, 1u, 256u));
        assert(!runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(machine.lastError() == "Original size mismatch");
    }

    // 4. kMaximumMobilePages (>1000 pages) isolated from kMaximumListedAssets (10000)
    {
        struct PagingCapMock final : public IByteChannel {
            MockCameraState base;
            size_t pageCalls = 0;
            bool closed = false;
            std::vector<uint8_t> inBuf;
            std::deque<uint8_t> outQueue;

            PagingCapMock() { base.slot1FirstProbeFails = false; }

            bool writeAll(const uint8_t* data, size_t size, std::string& error) override {
                if (closed) { error = "closed"; return false; }
                inBuf.insert(inBuf.end(), data, data + size);
                while (inBuf.size() >= 8) {
                    uint32_t totalLen = readU32(inBuf.data());
                    if (inBuf.size() < totalLen) break;
                    std::vector<uint8_t> pkt(inBuf.begin(), inBuf.begin() + totalLen);
                    inBuf.erase(inBuf.begin(), inBuf.begin() + totalLen);
                    uint32_t type = readU32(pkt.data() + 4);
                    std::vector<uint8_t> reply;
                    if (type == 6u && readU16(pkt.data() + 12) == 0x923cu) {
                        ++pageCalls;
                        uint32_t tid = readU32(pkt.data() + 14);
                        reply = makeDataResponse(
                            tid,
                            buildFullMobilePageWithRepeatedAsset(1001u, "DSC00001.JPG", 256u, 1700000000000ULL + pageCalls));
                    } else {
                        reply = base.respondCmdPacket(pkt);
                    }
                    for (uint8_t b : reply) outQueue.push_back(b);
                }
                return true;
            }
            bool readExact(size_t count, std::vector<uint8_t>& out, std::string& error) override {
                if (closed || outQueue.size() < count) { error = "eof"; return false; }
                out.resize(count);
                for (size_t i = 0; i < count; ++i) { out[i] = outQueue.front(); outQueue.pop_front(); }
                return true;
            }
            void close() noexcept override { closed = true; }
        };

        PagingCapMock cmdCh;
        MockEvtChannel evtCh;
        std::array<uint8_t, 16> guid{0x44};
        PtpipSessionMachine machine(SessionPurpose::Importing, guid, "RawLabTest", "cam-p");
        uint64_t nowMs = 1000;
        auto openEvt = [&](IByteChannel** out, std::string&) -> bool { *out = &evtCh; return true; };
        auto clockFn = [&]() { return nowMs; };
        auto sleepFn = [&](uint32_t ms) { nowMs += ms; };

        assert(machine.beginHandshake(nowMs));
        assert(runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(machine.beginListAssets());
        assert(!runPtpipWorkflow(machine, cmdCh, &evtCh, openEvt, clockFn, sleepFn));
        assert(cmdCh.pageCalls == kMaximumMobilePages);
        assert(machine.listedAssets().size() == 1);
        assert(machine.lastError() == "Photo limit exceeded");
    }

    std::cout << "  [OK] 0x923d / 0x1009 download size validation & kMaximumMobilePages cap\n";
}

} // namespace

int main() {
    std::cout << "[Sony PTP/IP Session & Import Tests]\n";
    testCppSessionAndMockChannel();
    testSansIoCAbiWorkflow();
    testSshAndIncrementalImport();
    testDownloadSizeValidationAndPageLimit();
    std::cout << "All Sony PTP/IP Session tests passed.\n";
    return 0;
}
