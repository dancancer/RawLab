package com.rawlab.android.camera.protocol;

import java.io.*;
import java.net.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.security.*;
import java.util.*;
import javax.net.SocketFactory;
import com.rawlab.android.camera.SonyCameraNative;

/** 手机直连模式的有界 PTP/IP 实验客户端；与 PC Remote SSH profile 分开验证。 */
public final class SonyMobileSession implements CameraMediaSession {
    public interface Reporter { void report(String message); }
    public interface Progress { void transferred(long bytes, long total); }
    /** 相机完整结束了本次事务，预览不可用等响应不会破坏后续报文边界。 */
    public static final class ResponseException extends CameraMediaSession.PhotoTransferException {
        public final int operation, code;
        public ResponseException(int operation, int code) {
            super(String.format(Locale.ROOT, "PTP op 0x%04x response 0x%04x", operation, code));
            this.operation = operation;
            this.code = code;
        }
        @Override public CameraMediaSession.FailureKind getKind() { return CameraMediaSession.responseFailureKind(operation, code); }
    }
    private final Socket command, event;
    private final DataInputStream commandIn, eventIn;
    private final OutputStream commandOut, eventOut;
    private final Reporter report;
    private int transaction;
    private volatile boolean closed;
    public static final int DOWNLOAD_CHUNK_BYTES = 16 << 20;
    public static final int FALLBACK_DOWNLOAD_CHUNK_BYTES = 4 << 20;
    private static final int LIMIT = 8 << 20;
    private static final int STREAM_LIMIT = 16 << 20;
    private static final int CONTROL_PACKET_MAX_PAYLOAD = 4096;
    private static final int PROGRESS_REPORT_INTERVAL_BYTES = 512 << 10;
    private int activeDownloadChunkBytes = DOWNLOAD_CHUNK_BYTES;

    private static boolean isChunkSizeRejection(int responseCode) {
        return responseCode == 0x201d || responseCode == 0x2006 || responseCode == 0x2002;
    }
    private static final int MAX_SCAN_PAGES = 1000;
    private static final int SLOT_DATES_LIMIT = 256 << 10;
    private static final int THUMBNAIL_LIMIT = 2 << 20;
    private static final int LARGE_PREVIEW_LIMIT = 8 << 20;
    private static final int SOCKET_RECEIVE_BUFFER_BYTES = 512 << 10;
    private static final int COMMAND_STREAM_BUFFER_BYTES = 128 << 10;
    private static final int EVENT_STREAM_BUFFER_BYTES = 16 << 10;
    private static final int STREAM_READ_SLICE_BYTES = 64 << 10;
    private static final Set<Integer> ALLOWED = new HashSet<>(Arrays.asList(0x1001, 0x1002, 0x1003, 0x1004, 0x1007, 0x1008, 0x1009, 0x9201, 0x9202, 0x923b, 0x923c, 0x923d, 0x923e));

    private interface DataSink {
        void accept(byte[] buffer, int offset, int length) throws IOException;
    }

    public SonyMobileSession(SocketFactory factory, InetAddress address, UUID guid, Reporter reporter) throws IOException {
        report = reporter;
        command = factory.createSocket();
        event = factory.createSocket();
        try {
            // 连接前调大 TCP 接收窗口，避免 5 GHz 高速传图在分块停等间退化。
            try { command.setReceiveBufferSize(SOCKET_RECEIVE_BUFFER_BYTES); } catch (SocketException ignored) {}
            command.connect(new InetSocketAddress(address, 15740), 10000); command.setSoTimeout(15000); command.setTcpNoDelay(true);
            commandIn = new DataInputStream(new BufferedInputStream(command.getInputStream(), COMMAND_STREAM_BUFFER_BYTES));
            commandOut = command.getOutputStream();
            byte[] initCmd = SonyCameraNative.initCmdPacket(guid, "RawLab Android", 0x10000);
            commandOut.write(initCmd); commandOut.flush();
            Packet ack = readPacket(commandIn, 4096);
            if (ack.type != 2) throw new IOException("PTP/IP command rejected type=" + ack.type);
            int number = SonyCameraNative.nativeParseInitCmdAck(ack.bytes);
            report.report("ptpip_command_acknowledged");
            event.connect(new InetSocketAddress(address, 15740), 10000); event.setSoTimeout(15000);
            eventIn = new DataInputStream(new BufferedInputStream(event.getInputStream(), EVENT_STREAM_BUFFER_BYTES));
            eventOut = event.getOutputStream();
            byte[] initEvt = SonyCameraNative.nativeInitEvtPacket(number);
            eventOut.write(initEvt); eventOut.flush();
            Packet ea = readPacket(eventIn, 4096);
            if (ea.type != 4 || ea.bytes.length != 0) throw new IOException("Invalid PTP/IP event acknowledgement");
            event.setSoTimeout(0); event.setTcpNoDelay(true);
            report.report("ptpip_event_acknowledged");
            final byte[] probeResp = SonyCameraNative.nativeProbeRespPacket();
            new Thread(() -> {
                try {
                    while (!closed) {
                        Packet packet = readPacket(eventIn, 4096);
                        if (packet.type == 13 && packet.bytes.length == 0) {
                            eventOut.write(probeResp); eventOut.flush();
                        } else if (packet.type == 8) {
                            SonyCameraNative.nativeParseEvent(packet.bytes);
                        } else {
                            throw new IOException("Invalid PTP/IP event");
                        }
                    }
                } catch (IOException error) { if (!closed) { report.report("ptpip_event_closed " + error.getClass().getSimpleName()); close(); } }
            }, "camera-ptpip-events").start();
        } catch (IOException error) { close(); throw error; }
    }

    public Device deviceInfo() throws IOException {
        SonyCameraNative.DecodedDeviceInfo decoded = SonyCameraNative.parseDeviceInfo(
            operation(0x1001, new int[0], true, 1 << 20));
        if (decoded.getStatus() != SonyCameraNative.STATUS_OK)
            throw new CameraMediaSession.UnsupportedCameraException("Not a Sony PTP camera");
        return new Device(decoded.getManufacturer(), decoded.getModel(), decoded.getFirmware(),
            decoded.getSerial(), decoded.getOperations());
    }

    public void openSession() throws IOException { operation(0x1002, new int[]{1}, false, 0); }

    public void openSession(Device device, boolean initializeRemote) throws IOException {
        openSession();
        if (initializeRemote && device != null && device.operations.contains(0x9201) && device.operations.contains(0x9202)) {
            initializeRemoteContents();
        }
    }

    public void initializeRemoteContents() throws IOException {
        operation(0x9201, new int[]{1, 0, 0}, false, 65536);
        operation(0x9201, new int[]{2, 0, 0}, false, 65536);
        boolean initialized = false;
        for (int attempt = 0; attempt < 20; attempt++) {
            if (closed) throw new IOException("Camera session is closed");
            byte[] info = operation(0x9202, new int[]{0x12c, 1}, false, 65536);
            if (info.length > 0) {
                initialized = true;
                break;
            }
            try {
                Thread.sleep(100L);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                close();
                throw new IOException("Remote initialization interrupted", interrupted);
            }
        }
        if (!initialized) throw new IOException("Sony remote descriptor timed out");
        operation(0x9201, new int[]{3, 0, 0}, false, 65536);
    }

    public byte[] preview(Asset asset, boolean large) throws IOException {
        if (asset == null || asset.owner != this) throw new IOException("Preview asset outside this session");
        return operation(0x923e, new int[]{asset.content, (asset.slot << 24) | asset.file, large ? 2 : 1}, true,
                large ? LARGE_PREVIEW_LIMIT : THUMBNAIL_LIMIT);
    }

    public List<Asset> listPhotos(Device device) throws IOException {
        if (!device.operations.contains(0x923c)) throw new IOException("Mobile contents operation 0x923C not advertised");
        ArrayList<Asset> result = new ArrayList<>();
        HashSet<String> seen = new HashSet<>();
        boolean exceeded = false;
        if (device.operations.contains(0x923b)) {
            if (probeSlot(1) != SlotState.EMPTY && listSlot(1, result, seen)) exceeded = true;
            if (probeSlot(2) == SlotState.HAS_PHOTOS && listSlot(2, result, seen)) exceeded = true;
        } else {
            exceeded = listSlot(1, result, seen);
        }
        if (exceeded) {
            trimRecentAssets(result);
            throw new CameraMediaSession.PhotoLimitExceededException("Photo list exceeds limit", result);
        }
        return result;
    }

    private enum SlotState { HAS_PHOTOS, EMPTY, UNKNOWN }

    private SlotState probeSlot(int slot) throws IOException {
        try {
            byte[] info = operation(0x923b, new int[]{slot}, true, SLOT_DATES_LIMIT);
            long count = SonyCameraNative.nativeParseSlotPhotoCount(info);
            return count > 0 ? SlotState.HAS_PHOTOS : SlotState.EMPTY;
        } catch (ResponseException error) {
            if (error.code == 0x201d || error.code == 0x2013) return SlotState.EMPTY;
            if (slot == 1 && (error.code == 0x2002 || error.code == 0x2005 || error.code == 0x201e)) {
                throw error;
            }
            return slot == 1 ? SlotState.UNKNOWN : SlotState.EMPTY;
        }
    }

    private boolean listSlot(int slot, ArrayList<Asset> result, HashSet<String> seen) throws IOException {
        long after = 0;
        boolean exceeded = false;
        for (int page = 0; page < MAX_SCAN_PAGES; page++) {
            byte[] data = operation(0x923c, new int[]{(int)after, (int)(after >>> 32), 100, slot, 0}, true, LIMIT);
            Page parsed = parseContents(data, this, slot);
            for (Asset asset : parsed.assets) {
                if (seen.add(slot + ":" + asset.content + ":" + asset.file)) result.add(asset);
                if (result.size() > CameraMediaSession.MAX_LISTED_PHOTOS) {
                    exceeded = true;
                    if (result.size() >= CameraMediaSession.MAX_LISTED_PHOTOS * 2) trimRecentAssets(result);
                }
            }
            if (parsed.count < 100) return exceeded;
            if (parsed.cursor <= after) throw new IOException("Photo list cursor did not advance");
            after = parsed.cursor;
        }
        trimRecentAssets(result);
        throw new CameraMediaSession.PhotoLimitExceededException("Photo page limit exceeded", result);
    }

    static void trimRecentAssets(List<Asset> assets) {
        if (assets.size() <= CameraMediaSession.MAX_LISTED_PHOTOS) return;
        assets.sort((left, right) -> {
            int byCreated = Long.compare(right.created, left.created);
            return byCreated != 0 ? byCreated : right.name.compareTo(left.name);
        });
        assets.subList(CameraMediaSession.MAX_LISTED_PHOTOS, assets.size()).clear();
    }

    private boolean hasAsset(Device device, Asset target) throws IOException {
        if (!device.operations.contains(0x923c)) throw new IOException("Mobile contents operation 0x923C not advertised");
        long after = target.created > 0 ? target.created - 1 : 0;
        for (int page = 0; page < MAX_SCAN_PAGES; page++) {
            byte[] data = operation(0x923c, new int[]{(int)after, (int)(after >>> 32), 100, target.slot, 0}, true, LIMIT);
            Page parsed = parseContents(data, this, target.slot);
            for (Asset candidate : parsed.assets) if (target.same(candidate)) return true;
            if (parsed.count < 100 || parsed.cursor > target.created) return false;
            if (parsed.cursor <= after) throw new IOException("Photo list cursor did not advance");
            after = parsed.cursor;
        }
        return false;
    }

    @Override public byte[] readRange(Device device, Asset asset, long offset, int length) throws IOException {
        if (asset == null || asset.owner != this || !device.operations.contains(0x923d)
            || length <= 0 || length > (64 << 10) || offset < 0 || offset > asset.size - length)
            throw new CameraMediaSession.PhotoTransferException("Invalid camera sample range");
        byte[] bytes = operation(0x923d, new int[]{asset.content, (asset.slot << 24) | asset.file,
            (int)offset, (int)(offset >>> 32), length}, true, length);
        if (bytes.length != length) throw new CameraMediaSession.PhotoTransferException("Camera sample length mismatch");
        if (offset == 0) validateHeader(asset.name, bytes);
        if (offset + length == asset.size && !hasAsset(device, asset))
            throw new CameraMediaSession.PhotoTransferException(CameraMediaSession.FailureKind.SOURCE_CHANGED, "Camera photo metadata changed during sampling");
        return bytes;
    }

    public String download(Device device, Asset asset, OutputStream destination) throws IOException {
        return download(device, asset, destination, null);
    }

    public String download(Device device, Asset asset, OutputStream destination, Progress progress) throws IOException {
        if (asset == null || asset.owner != this || !device.operations.contains(0x923d))
            throw new IOException("Photo outside this session or download budget");
        if (asset.size <= 0 || asset.size > (1L << 30))
            throw new CameraMediaSession.PhotoTransferException("Photo size outside download budget");
        Progress listener = progress == null ? (bytes, total) -> {} : progress;
        MessageDigest digest;
        try { digest = MessageDigest.getInstance("SHA-256"); } catch (NoSuchAlgorithmException error) { throw new IOException(error); }
        long offset = 0;
        final byte[] headerPrefix = new byte[4];
        final int[] headerLen = {0};
        boolean headerValidated = false;
        while (offset < asset.size) {
            int attemptChunkLimit = activeDownloadChunkBytes;
            boolean retryingWithFallback = false;
            while (true) {
                int size = (int)Math.min(attemptChunkLimit, asset.size - offset);
                final long chunkStart = offset;
                final long[] chunkReceived = {0L};
                final long[] lastReported = {0L};
                long received;
                try {
                    received = operationStream(
                        0x923d,
                        new int[]{asset.content, (asset.slot << 24) | asset.file, (int)offset, (int)(offset >>> 32), size},
                        true,
                        size,
                        (buf, off, len) -> {
                            if (chunkStart == 0 && headerLen[0] < headerPrefix.length) {
                                int copy = Math.min(len, headerPrefix.length - headerLen[0]);
                                System.arraycopy(buf, off, headerPrefix, headerLen[0], copy);
                                headerLen[0] += copy;
                            }
                            destination.write(buf, off, len);
                            digest.update(buf, off, len);
                            chunkReceived[0] += len;
                            if (chunkReceived[0] - lastReported[0] >= PROGRESS_REPORT_INTERVAL_BYTES) {
                                lastReported[0] = chunkReceived[0];
                                listener.transferred(chunkStart + chunkReceived[0], asset.size);
                            }
                        }
                    );
                } catch (ResponseException rejected) {
                    // 仅对参数/尺寸类拒绝（0x201D/0x2006/0x2002）尝试 4 MiB 回退；且只在 4 MiB 重试真正成功后才持久降级。
                    if (!retryingWithFallback
                        && chunkReceived[0] == 0
                        && size > FALLBACK_DOWNLOAD_CHUNK_BYTES
                        && isChunkSizeRejection(rejected.code)
                        && !closed) {
                        attemptChunkLimit = FALLBACK_DOWNLOAD_CHUNK_BYTES;
                        retryingWithFallback = true;
                        continue;
                    }
                    throw rejected;
                }
                if (received != size) throw new CameraMediaSession.PhotoTransferException("Original photo chunk length mismatch");
                if (retryingWithFallback) {
                    activeDownloadChunkBytes = FALLBACK_DOWNLOAD_CHUNK_BYTES;
                }
                if (!headerValidated) {
                    validateHeader(asset.name, headerLen[0] == headerPrefix.length ? headerPrefix : Arrays.copyOf(headerPrefix, headerLen[0]));
                    headerValidated = true;
                }
                offset += received;
                listener.transferred(offset, asset.size);
                report.report("photo_bytes " + offset + "/" + asset.size);
                break;
            }
        }
        destination.flush();
        if (!hasAsset(device, asset)) throw new CameraMediaSession.PhotoTransferException(CameraMediaSession.FailureKind.SOURCE_CHANGED, "Camera photo metadata changed during transfer");
        StringBuilder hash = new StringBuilder(); for (byte b : digest.digest()) hash.append(String.format(Locale.ROOT, "%02x", b & 255));
        return hash.toString();
    }

    private static void validateHeader(String name, byte[] data) throws IOException {
        if (!SonyCameraNative.nativeValidatePhotoHeader(name, data))
            throw new CameraMediaSession.PhotoTransferException("Downloaded bytes do not have the expected RAW/JPEG header");
    }

    static Page parseContents(byte[] data, Object owner) throws IOException {
        return parseContents(data, owner, 1);
    }

    static Page parseContents(byte[] data, Object owner, int slot) throws IOException {
        SonyCameraNative.DecodedMobilePage decoded = SonyCameraNative.parseMobilePage(data);
        ArrayList<Asset> assets = new ArrayList<>(decoded.getAssets().size());
        for (SonyCameraNative.DecodedMobileAsset item : decoded.getAssets()) {
            assets.add(new Asset(owner, slot, item.getContent(), item.getFile(),
                item.getName(), item.getSize(), item.getCreated()));
        }
        return new Page(decoded.getEntryCount(), decoded.getCursor(), assets);
    }

    public static final class Asset {
        final Object owner; public final int slot; final int content, file; public final String name; public final long size, created;
        public final String storageToken;
        public final long captureTimestamp;
        private final String legacyObjectKey;
        public Asset(Object owner, int content, int file, String name, long size, long created) {
            this(owner, 1, content, file, name, size, created);
        }
        Asset(Object owner, int slot, int content, int file, String name, long size, long created) {
            this(owner, slot, content, file, name, size, created, slot == 1 ? "mobile" : "mobile-slot" + slot, created, null);
        }
        Asset(Object owner, int content, int file, String name, long size, long created,
              String storageToken, long captureTimestamp, String legacyObjectKey) {
            this(owner, 1, content, file, name, size, created, storageToken, captureTimestamp, legacyObjectKey);
        }
        Asset(Object owner, int slot, int content, int file, String name, long size, long created,
              String storageToken, long captureTimestamp, String legacyObjectKey) {
            this.owner = owner; this.slot = slot; this.content = content; this.file = file; this.name = name; this.size = size; this.created = created;
            this.storageToken = storageToken; this.captureTimestamp = captureTimestamp;
            this.legacyObjectKey = legacyObjectKey;
        }
        public String key() {
            String base = content + ":" + file + ":" + name + ":" + size + ":" + created;
            return slot == 1 ? base : "s" + slot + ":" + base;
        }
        /**
         * 网格缩略图共享键：手机协议（0x923c）下同一次拍摄的 RAW+JPEG 共享 (slot, content, created)，
         * 复用同一张相机内嵌缩略图可减少一半 0x923e 往返；旧机型按对象键独立缓存。
         */
        public String previewGroupKey() {
            return legacyObjectKey == null
                ? "mobile:s" + slot + ":c" + content + ":t" + created
                : "legacy:" + key();
        }
        public String resumeIdentity() { return legacyObjectKey == null ? "mobile:" + key() : "legacy:" + legacyObjectKey; }
        boolean same(Asset other) { return slot == other.slot && content == other.content && file == other.file && name.equals(other.name) && size == other.size && created == other.created; }
    }
    static final class Page {
        final int count; final long cursor; final List<Asset> assets;
        Page(int count, long cursor, List<Asset> assets) { this.count = count; this.cursor = cursor; this.assets = assets; }
    }

    synchronized byte[] operation(int op, int[] parameters, boolean requireData, int limit) throws IOException {
        if (!ALLOWED.contains(op) || parameters.length > 5 || limit < 0 || limit > LIMIT) throw new IOException("Operation outside mobile experiment allowlist");
        if (closed) throw new IOException("Camera session is closed");
        for (int attempt = 0; ; attempt++) {
            try {
                return exchange(op, parameters, requireData, limit);
            } catch (ResponseException response) {
                if (response.getKind() != CameraMediaSession.FailureKind.TRANSIENT_READ || attempt >= 2 || closed) throw response;
                try { Thread.sleep(100L * (attempt + 1)); }
                catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    close();
                    throw new IOException("Camera read interrupted", interrupted);
                }
            } catch (IOException failure) {
                // 读取中断或报文错误后，流中可能仍有旧事务数据，不能再复用任一通道。
                close();
                throw failure;
            }
        }
    }

    private synchronized long operationStream(int op, int[] parameters, boolean requireData, int limit, DataSink sink) throws IOException {
        if (!ALLOWED.contains(op) || parameters.length > 5 || limit < 0 || limit > STREAM_LIMIT) throw new IOException("Operation outside mobile experiment allowlist");
        if (closed) throw new IOException("Camera session is closed");
        for (int attempt = 0; ; attempt++) {
            final boolean[] emitted = {false};
            try {
                return exchangeStream(op, parameters, requireData, limit, (buf, off, len) -> {
                    emitted[0] = true;
                    sink.accept(buf, off, len);
                });
            } catch (ResponseException response) {
                if (emitted[0] || response.getKind() != CameraMediaSession.FailureKind.TRANSIENT_READ || attempt >= 2 || closed) throw response;
                try { Thread.sleep(100L * (attempt + 1)); }
                catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    close();
                    throw new IOException("Camera read interrupted", interrupted);
                }
            } catch (IOException failure) {
                close();
                throw failure;
            }
        }
    }

    private long exchangeStream(int op, int[] parameters, boolean requireData, int limit, DataSink sink) throws IOException {
        int tid = op == 0x1002 ? (transaction = 0) : ++transaction;
        byte[] opReq = SonyCameraNative.nativeOpReqPacket(1, op, tid, parameters);
        commandOut.write(opReq); commandOut.flush();
        boolean started = false, ended = false;
        long expected = -1;
        long received = 0;
        byte[] probeResp = null;
        byte[] header = new byte[8];
        byte[] tidBytes = new byte[4];
        byte[] slice = null;
        int maxPacket = Math.max(4096, limit + 4);
        for (int packets = 0; packets < 10000; packets++) {
            commandIn.readFully(header);
            long[] parsed = SonyCameraNative.nativeParseHeader(header, maxPacket);
            int type = (int)parsed[0];
            int payloadSize = (int)parsed[1];
            if (type == 9) {
                if (payloadSize > CONTROL_PACKET_MAX_PAYLOAD) throw new IOException("Invalid PTP start data");
                byte[] payload = new byte[payloadSize];
                commandIn.readFully(payload);
                long[] start = SonyCameraNative.nativeParseStartData(payload);
                if (started || (int)start[0] != tid) throw new IOException("Invalid PTP start data");
                expected = start[1];
                if (expected < 0 || expected > limit) throw new IOException("PTP data exceeds budget");
                started = true;
            } else if (type == 10 || type == 12) {
                if (!started || ended || payloadSize < 4) throw new IOException("PTP data transaction mismatch");
                commandIn.readFully(tidBytes);
                int dataTid = (tidBytes[0] & 0xFF) | ((tidBytes[1] & 0xFF) << 8)
                    | ((tidBytes[2] & 0xFF) << 16) | ((tidBytes[3] & 0xFF) << 24);
                if (dataTid != tid) throw new IOException("PTP data transaction mismatch");
                int remaining = payloadSize - 4;
                if (remaining > limit - received || received + remaining > expected) throw new IOException("PTP data exceeds declared length");
                if (remaining > 0) {
                    if (slice == null) slice = new byte[Math.min(STREAM_READ_SLICE_BYTES, Math.max(4096, (int)Math.min(expected, STREAM_READ_SLICE_BYTES)))];
                    while (remaining > 0) {
                        int want = Math.min(slice.length, remaining);
                        commandIn.readFully(slice, 0, want);
                        sink.accept(slice, 0, want);
                        received += want;
                        remaining -= want;
                    }
                }
                if (type == 12) {
                    if (received != expected) throw new IOException("Incomplete PTP data");
                    ended = true;
                }
            } else if (type == 7) {
                if (payloadSize > CONTROL_PACKET_MAX_PAYLOAD) throw new IOException("Invalid PTP response");
                byte[] payload = new byte[payloadSize];
                commandIn.readFully(payload);
                int[] resp = SonyCameraNative.nativeParseResponse(payload);
                int code = resp[0];
                if (resp[1] != tid) throw new IOException("PTP response transaction mismatch");
                if (started && !ended) throw new IOException("PTP response before complete data");
                if (code != 0x2001) throw new ResponseException(op, code);
                if (requireData && !started) throw new IOException("PTP response before complete data");
                report.report(String.format(Locale.ROOT, "ptp_complete op=0x%04x bytes=%d", op, received));
                return received;
            } else if (type == 13 && payloadSize == 0) {
                if (probeResp == null) probeResp = SonyCameraNative.nativeProbeRespPacket();
                commandOut.write(probeResp); commandOut.flush();
            } else {
                throw new IOException("Unexpected PTP/IP packet " + type);
            }
        }
        throw new IOException("PTP packet budget exceeded");
    }

    private byte[] exchange(int op, int[] parameters, boolean requireData, int limit) throws IOException {
        int tid = op == 0x1002 ? (transaction = 0) : ++transaction;
        byte[] opReq = SonyCameraNative.nativeOpReqPacket(1, op, tid, parameters);
        commandOut.write(opReq); commandOut.flush();
        boolean started = false, ended = false;
        long expected = -1;
        ByteArrayOutputStream data = null;
        byte[] probeResp = null;
        for (int packets = 0; packets < 10000; packets++) {
            Packet packet = readPacket(commandIn, Math.max(4096, limit + 4));
            if (packet.type == 9) {
                long[] start = SonyCameraNative.nativeParseStartData(packet.bytes);
                if (started || (int)start[0] != tid) throw new IOException("Invalid PTP start data");
                expected = start[1];
                if (expected < 0 || expected > limit) throw new IOException("PTP data exceeds budget");
                data = new ByteArrayOutputStream((int)expected);
                started = true;
            } else if (packet.type == 10 || packet.type == 12) {
                if (!started || ended || packet.bytes.length < 4) throw new IOException("PTP data transaction mismatch");
                int dataTid = (packet.bytes[0] & 0xFF) | ((packet.bytes[1] & 0xFF) << 8)
                    | ((packet.bytes[2] & 0xFF) << 16) | ((packet.bytes[3] & 0xFF) << 24);
                if (dataTid != tid) throw new IOException("PTP data transaction mismatch");
                int size = packet.bytes.length - 4;
                if (size > limit - data.size() || data.size() + size > expected) throw new IOException("PTP data exceeds declared length");
                data.write(packet.bytes, 4, size);
                if (packet.type == 12) {
                    if (data.size() != expected) throw new IOException("Incomplete PTP data");
                    ended = true;
                }
            } else if (packet.type == 7) {
                int[] resp = SonyCameraNative.nativeParseResponse(packet.bytes);
                int code = resp[0];
                if (resp[1] != tid) throw new IOException("PTP response transaction mismatch");
                if (started && !ended) throw new IOException("PTP response before complete data");
                if (code != 0x2001) throw new ResponseException(op, code);
                if (requireData && !started) throw new IOException("PTP response before complete data");
                byte[] out = data == null ? new byte[0] : data.toByteArray();
                report.report(String.format(Locale.ROOT, "ptp_complete op=0x%04x bytes=%d", op, out.length));
                return out;
            } else if (packet.type == 13 && packet.bytes.length == 0) {
                if (probeResp == null) probeResp = SonyCameraNative.nativeProbeRespPacket();
                commandOut.write(probeResp); commandOut.flush();
            }
            else throw new IOException("Unexpected PTP/IP packet " + packet.type);
        }
        throw new IOException("PTP packet budget exceeded");
    }

    @Override public boolean isOpen() { return !closed; }

    @Override public void close() {
        closed = true;
        try { command.close(); } catch (IOException ignored) {}
        try { event.close(); } catch (IOException ignored) {}
    }

    static byte[] u16(int value) { return ByteBuffer.allocate(2).order(ByteOrder.LITTLE_ENDIAN).putShort((short)value).array(); }
    static byte[] u32(int value) { return ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(value).array(); }
    static void writePacket(Socket socket, int type, byte[] payload) throws IOException {
        // 小报文拆成头/体多次 write 会与相机延迟 ACK 叠加，逐对象查询出现累积等待。
        byte[] packet = ByteBuffer.allocate(payload.length + 8).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(payload.length + 8).putInt(type).put(payload).array();
        OutputStream out = socket.getOutputStream(); out.write(packet); out.flush();
    }
    static Packet readPacket(Socket socket, int max) throws IOException {
        return readPacket(new DataInputStream(socket.getInputStream()), max);
    }
    static Packet readPacket(DataInputStream in, int max) throws IOException {
        byte[] header = new byte[8];
        in.readFully(header);
        long[] parsed = SonyCameraNative.nativeParseHeader(header, max);
        int type = (int)parsed[0];
        int payloadSize = (int)parsed[1];
        byte[] bytes = new byte[payloadSize]; in.readFully(bytes); return new Packet(type, bytes);
    }
    static final class Packet { final int type; final byte[] bytes; Packet(int type, byte[] bytes) { this.type = type; this.bytes = bytes; } }
    public static final class Device {
        public final String manufacturer, model, firmware, serial;
        public final Set<Integer> operations;
        public Device(String manufacturer, String model, String firmware, Set<Integer> operations) {
            this(manufacturer, model, firmware, "", operations);
        }
        public Device(String manufacturer, String model, String firmware, String serial, Set<Integer> operations) {
            this.manufacturer = manufacturer; this.model = model; this.firmware = firmware; this.serial = serial;
            this.operations = Collections.unmodifiableSet(new HashSet<>(operations));
        }
    }
    static final class Reader {
        private final ByteBuffer buffer;
        Reader(byte[] bytes) { buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN); }
        int remaining() { return buffer.remaining(); }
        byte[] take(int size) throws IOException {
            if (size < 0 || size > buffer.remaining()) throw new EOFException("Truncated PTP data");
            byte[] out = new byte[size]; buffer.get(out); return out;
        }
        void skip(int size) throws IOException { if (size < 0 || size > buffer.remaining()) throw new EOFException("Truncated PTP data"); buffer.position(buffer.position() + size); }
        int u8() throws IOException { if (remaining() < 1) throw new EOFException(); return buffer.get() & 255; }
        int u16() throws IOException { if (remaining() < 2) throw new EOFException(); return buffer.getShort() & 65535; }
        int i32() throws IOException { if (remaining() < 4) throw new EOFException(); return buffer.getInt(); }
        long u32() throws IOException { return Integer.toUnsignedLong(i32()); }
        long i64() throws IOException { if (remaining() < 8) throw new EOFException(); return buffer.getLong(); }
        String ptpString() throws IOException {
            int count = u8(); if (count == 0) return "";
            byte[] text = take(count * 2);
            if (text[text.length - 1] != 0 || text[text.length - 2] != 0) throw new IOException("Unterminated PTP string");
            String value = new String(text, 0, text.length - 2, StandardCharsets.UTF_16LE);
            if (value.indexOf('\0') >= 0) throw new IOException("Embedded NUL in PTP string");
            return value;
        }
        Set<Integer> u16Array() throws IOException {
            long size = u32(); if (size > 4096 || size * 2 > remaining()) throw new IOException("Invalid PTP array size");
            Set<Integer> out = new HashSet<>(); for (int i = 0; i < size; i++) out.add(u16()); return out;
        }
    }
}
